#include "pch.h"
#include "FeatureSync.h"
#include "ModuleHook.h"
#include "MultilevelPointer.h"
#include "CoopCheckpoint.h"

// Protocol: HCM|v1|s<tag8>|q<seq>|t<tick>|<CMD>|<args..>
//   HI[|<tag>:<seq>:<ms>..]           presence beacon, sent during a mission. Answers the last beacon of each peer:
//                                     its seq and how long ago it arrived, so that peer can work out the round trip
//   HI|menu                           reply to a beacon while at the main menu: the sender left the mission
//   BYE                               sent during a mission when HCM closes or its co-op sync is turned off
//   EXEC|cmd|<eventName>              fires an ActionEvent at the target tick
//   EXEC|set|<name>|<value>[|<name>|<value>..]  writes settings at the target tick
//   EXEC|<SyncedCommandType>|<args..> runs a cheat on the target the sender worked out
//   ASK|<command>                     asks every player to prepare for a command, which is sent once all of them are ready
//   READY|<tag>:<seq>|<0/1>           answers the ASK with that sender and seq

static constexpr uint64_t kBeaconIntervalMs    = 5000;
static constexpr uint64_t kStaleAfterMs        = 2 * kBeaconIntervalMs;
static constexpr uint64_t kMenuSettleMs        = 3000; // the state can flicker while a mission loads
static constexpr uint64_t kMenuReplyIntervalMs = 5000;
static constexpr uint64_t kStatusIntervalMs    = 250;
static constexpr uint32_t kByeWaitMs           = 500; // MCC checks the text before it sends, and the hooks hide the message until then
static constexpr size_t   kRoundTripSamples    = 3;
static constexpr double   kDefaultLeadSeconds  = 2;   // until the round trip to a peer is known
static constexpr double   kRoundTripMultiplier = 1.25;
static constexpr double   kMinExecLeadSeconds  = 0.5; // in game time
static constexpr uint32_t kDeliveryFraction    = 4; // the last quarter of the lead is kept for delivery to the peers
static constexpr double   kMaxLeadSpeed        = 10; // the game cannot reach much higher speeds, and the delay would only grow
static constexpr uint64_t kPauseSettleMs       = 100; // without a new tick, before the game counts as paused
static constexpr uint64_t kMaxPrepareMs        = 5000; // for a peer to prepare for a command, without the delivery of the messages

// Reach's host kicks a client that made it halt too often or for too long. The allowed lag is counted in ticks and the
// time on the sped-up clock, so at high game speed ordinary latency is enough to get a healthy client kicked.
static constexpr int   kDefaultHaltMaxBudgetMs = 60000;
static constexpr float kDefaultHaltCountDecay  = 1.0f / 6.0f; // per second
static constexpr float kSpedUpHaltCountDecay   = 1000.0f;     // clears the count between two halts

static constexpr uint32_t kSeqWindow           = 256;
static constexpr size_t   kMaxChatUsers        = 64;
static constexpr size_t   kMaxGamertagLength   = 64;

class FeatureSync::FeatureSyncImpl
{
private:
	static inline std::atomic<FeatureSyncImpl*> instance = nullptr;

	struct PendingExec
	{
		uint32_t targetTick;
		uint32_t senderTag;
		uint32_t seq;
		std::string command;
		uint32_t lastSendTick = 0; // own commands only
		bool wasSent = true;
		uint64_t sendDeadlineMs = 0;   // both only for own commands sent while paused, where no tick passes to measure the time
		uint64_t holdPauseUntilMs = 0;
	};

	struct PendingAsk
	{
		std::string command;
		uint32_t seq;
		std::set<uint32_t> unansweredTags;
		uint64_t deadlineMs;
	};

	struct SeenSequences
	{
		uint32_t highest = 0;
		std::set<uint32_t> recent;
	};

	struct Peer
	{
		uint64_t lastSeenMs = 0;
		uint32_t lastBeaconSeq = 0;
		uint64_t lastBeaconMs = 0;
		std::deque<uint64_t> roundTripsMs; // from queueing a message to its arrival and back, MCC's text checks included

		std::optional<uint64_t> getRoundTripMs() const
		{
			if (roundTripsMs.empty()) { return std::nullopt; }
			return *std::max_element(roundTripsMs.begin(), roundTripsMs.end());
		}
	};

	struct SessionPlayer
	{
		uint32_t tag;
		std::string gamertag;
		bool operator==(const SessionPlayer&) const = default;
	};

	struct SyncedSetting
	{
		std::function<std::string(const std::string&)> getDisplayText;
		std::function<std::string()> getWireValue;
		std::function<bool(const std::string&)> isValidWireValue;
		std::function<void(const std::string&)> apply;
		std::function<void(bool)> setIntercepted;
		std::function<void(bool)> setLocked;
		std::function<bool()> turnOff; // returns whether it was on
		bool isOptionOfToggle = false; // has no effect on its own
	};

	struct SyncedAction
	{
		std::string displayName;
		std::shared_ptr<ActionEvent> event;
		std::shared_ptr<std::atomic<bool>> isLocked;
	};

	struct SyncedCommandInfo
	{
		std::string displayName;
		size_t argCount;
		std::string lockName;
		bool hasTarget; // the first argument is the target, and different targets can be pending together
		bool needsPreparation = false; // every player has to say that it can run the command before it is scheduled
	};

	struct SyncedGame
	{
		std::shared_ptr<GameTickEventHook> gameTickEventHook;
		std::shared_ptr<MultilevelPointer> tickCounter;
		std::shared_ptr<MultilevelPointer> firstPlayerDatum; // null without a known player record layout
		int64_t firstPlayerNetIdOffset = 0;                  // from firstPlayerDatum
	};

	static inline const std::map<SyncedCommandType, SyncedCommandInfo> syncedCommands =
	{
		{ SyncedCommandType::teleport        , { "Force Teleport"   , 4, "teleport", true        } },
		{ SyncedCommandType::teleportBy      , { "Force Teleport"   , 5, "teleport", true        } },
		{ SyncedCommandType::launch          , { "Force Launch"     , 4, "launch"  , true        } },
		{ SyncedCommandType::launchBy        , { "Force Launch"     , 4, "launch"  , true        } },
		{ SyncedCommandType::health          , { "Set Player Health", 3, "health"  , true        } },
		{ SyncedCommandType::skull           , { "Skull"            , 2, "skull"   , true        } },
		{ SyncedCommandType::bsp             , { "Switch BSP"       , 1, "bsp"     , false       } },
		{ SyncedCommandType::bspSet          , { "Switch BSP Set"   , 1, "bsp"     , false       } },
		{ SyncedCommandType::bspLoad         , { "Load BSP"         , 1, "bsp"     , false       } },
		{ SyncedCommandType::bspUnload       , { "Unload BSP"       , 1, "bsp"     , false       } },
		{ SyncedCommandType::dumpCheckpoint  , { "Dump Checkpoint"  , 3, "dump"    , false       } },
		{ SyncedCommandType::injectCheckpoint, { "Inject Checkpoint", 2, "inject"  , false, true } },
	};

	std::weak_ptr<IMessagesGUI> messagesGUIWeak;
	std::shared_ptr<SettingsStateAndEvents> settings;
	std::shared_ptr<IMCCStateHook> mccStateHook;
	std::map<GameState::Value, SyncedGame> syncedGames;

	const std::map<std::string, SyncedAction> syncedActions;
	const std::map<std::string, std::shared_ptr<std::atomic<bool>>> commandLocks; // by SyncedCommandInfo::lockName, skulls by lockName|<skull>
	std::map<std::string, SyncedSetting> syncedSettings;

	std::shared_ptr<MultilevelPointer> chatManagerGlobal;
	std::shared_ptr<MultilevelPointer> chatPumpFunction;
	std::shared_ptr<MultilevelPointer> chatExtractReturn;
	std::shared_ptr<MultilevelPointer> chatExtractReturn2;
	std::shared_ptr<MultilevelPointer> chatEchoCallbackCheck;
	std::shared_ptr<MultilevelPointer> chatSubmitFunction;
	std::shared_ptr<MultilevelPointer> chatSendCheckedFunction;
	std::shared_ptr<MultilevelPointer> chatFilterCheck;
	std::shared_ptr<MultilevelPointer> haltMaxBudget;
	std::shared_ptr<MultilevelPointer> haltCountDecay;

	std::unique_ptr<ModuleMidHook> pumpHook;
	std::unique_ptr<ModuleMidHook> extractHook;
	std::unique_ptr<ModuleMidHook> extractHook2;
	std::unique_ptr<ModuleMidHook> echoHook;
	std::unique_ptr<ScopedCallback<GameTickEvent>> gameTickCallback;
	std::shared_ptr<GameTickEventHook> subscribedTickHook;
	std::unique_ptr<ScopedCallback<eventpp::CallbackList<void(const MCCState&)>>> mccStateCallback;
	std::unique_ptr<ModuleMidHook> sendCheckedHook;
	std::unique_ptr<ModuleMidHook> chatFilterHook;

	std::mutex sendMutex;
	std::deque<std::string> sendQueue;
	std::shared_ptr<std::atomic<bool>> workerStop = std::make_shared<std::atomic<bool>>(false);
	std::atomic<uint64_t>& ownNetId = *settings->localPlayerNetId;

	// Seeded from the clock so sequences keep increasing when HCM restarts mid-session;
	// peers would otherwise reject the new instance's messages as duplicates.
	std::atomic<uint32_t> nextSeq = (uint32_t)std::time(nullptr);

	std::atomic<bool> isClosing = false;

	std::mutex stateMutex; // guards the thirteen members below
	uint32_t lastTick = 0;
	uint64_t lastTickChangeMs = 0;
	bool isEntryCheckPending = true;
	bool isPlayerListKnown = false;
	std::set<uint32_t> playersAtMenu; // left the mission, but MCC still lists them
	std::map<uint32_t, uint32_t> byeSequences; // by sender tag, so a late older message does not bring the peer back
	std::string ownGamertag;
	std::vector<SessionPlayer> otherPlayers; // everyone else in the session, with or without HCM
	std::map<uint32_t, Peer> peers; // by sender tag
	std::map<uint32_t, uint64_t> sentBeacons; // seq -> time queued, recent ones only
	std::map<uint32_t, SeenSequences> seenSequences;
	std::vector<PendingExec> pendingExec;
	std::optional<PendingAsk> pendingAsk; // own one only

	uint64_t lastHelloMs = 0;
	uint64_t lastStatusMs = 0;
	uint64_t atMenuSinceMs = 0;
	uint64_t lastMenuReplyMs = 0;
	bool haltLimitsRaised = false;

	using ChatSubmitFn = void(*)(void* mgr, uint64_t senderKey, uint32_t channel, const char* text, uint8_t flag);
	ChatSubmitFn submitFn = nullptr;

	std::jthread prepareThread; // destroyed first because it uses the members above

	// IsBadReadPtr is unsafe here: its internal probe faults and MCC's vectored
	// handler returns continue-execution, wedging the caller on the same
	// instruction forever. These checks never dereference the probe target.
	static bool plausiblePtr(const void* p)
	{
		return (uintptr_t)p > 0x10000 && (uintptr_t)p < 0x0000800000000000;
	}

	static bool pageReadable(const void* p, size_t len)
	{
		MEMORY_BASIC_INFORMATION mbi;
		return plausiblePtr(p) &&
			VirtualQuery(p, &mbi, sizeof(mbi)) != 0 &&
			mbi.State == MEM_COMMIT &&
			(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0 &&
			(uintptr_t)mbi.BaseAddress + mbi.RegionSize - (uintptr_t)p >= len;
	}

	// Runs every frame because Reach resets the limits whenever its module is reloaded.
	void updateHaltLimits(double speed)
	{
		if (getCurrentGame() != GameState(GameState::Value::HaloReach)) { return; }

		uintptr_t maxBudgetAddress, countDecayAddress;
		if (!haltMaxBudget ->resolve(&maxBudgetAddress))  { return; }
		if (!haltCountDecay->resolve(&countDecayAddress)) { return; }

		int*   maxBudgetMs = (int*)maxBudgetAddress;
		float* countDecay  = (float*)countDecayAddress;

		bool  isSpedUp          = speed > 1.0;
		int   wantedMaxBudgetMs = isSpedUp ? (int)(kDefaultHaltMaxBudgetMs * std::min(speed, 1000.0)) : kDefaultHaltMaxBudgetMs;
		float wantedCountDecay  = isSpedUp ? kSpedUpHaltCountDecay : kDefaultHaltCountDecay;
		if (*maxBudgetMs == wantedMaxBudgetMs && *countDecay == wantedCountDecay) { return; }

		bool hasDefaults = *maxBudgetMs == kDefaultHaltMaxBudgetMs && *countDecay == kDefaultHaltCountDecay;
		if (!hasDefaults && !haltLimitsRaised) { return; }

		*maxBudgetMs     = wantedMaxBudgetMs;
		*countDecay      = wantedCountDecay;
		haltLimitsRaised = isSpedUp;
	}

	// MCC's handler for a finished online text check before a send. Silently drops the message when the
	// check failed. +0x10 = check task: +0x28 state (4 = failed), +0x2C HRESULT, +0xC8 the unchecked text.
	static void onTextChecked(uintptr_t handler)
	{
		FeatureSyncImpl* self = instance;
		if (!self || !pageReadable((void*)handler, 0x18)) { return; }
		uintptr_t task = *(uintptr_t*)(handler + 0x10);
		if (!pageReadable((void*)task, 0xE8)) { return; }
		char* text = hcmTextOrNull(task + 0xC8);
		if (!text) { return; }

		int state = *(int*)(task + 0x28);
		int& result = *(int*)(task + 0x2C);
		bool isDropped = result < 0 || state == 4;
		if (isDropped) { return; }

		auto parts = splitPipes(text);
		if (parts.size() < 6 || parts[5] != "EXEC") { return; }
		if (self->confirmSend((uint32_t)std::stoul(parts[3].substr(1)))) { return; }

		PLOG_WARNING << "[Co-op sync] text check finished too late, message blocked: " << text;
		result = E_FAIL;
	}
	static void sendCheckedFn(SafetyHookContext& ctx) { try { onTextChecked(ctx.rcx); } catch (...) {} }

	// False when peers might get the command too late, or it was already cancelled.
	bool confirmSend(uint32_t seq)
	{
		uint32_t tick = readMissionTick();
		std::lock_guard<std::mutex> lock(stateMutex);
		for (auto& exec : pendingExec)
		{
			if (exec.senderTag != ownTag() || exec.seq != seq) { continue; }
			bool isPastDeadline = exec.sendDeadlineMs != 0 && realTimeMs() > exec.sendDeadlineMs;
			exec.wasSent = tick != 0 && tick <= exec.lastSendTick && !isPastDeadline;
			return exec.wasSent;
		}
		return false;
	}

	uint64_t resolveOwnNetId(void* mgr)
	{
		// mgr+0x28: intrusive unordered_map netId->senderRecord. MSVC layout:
		// mapObj+0x08 = sentinel node ptr; node+0x00 next, +0x10 key (netId).
		void* sentinel = *(void**)((uintptr_t)mgr + 0x30);
		void* first = *(void**)sentinel;
		if (first == sentinel || !plausiblePtr(first)) { return 0; }
		return *(uint64_t*)((uintptr_t)first + 0x10);
	}

	uint32_t ownTag() const { return (uint32_t)(ownNetId.load() & 0xFFFFFFFF); }

	static std::string readGamertag(uintptr_t wideString, uint32_t tag)
	{
		size_t size = *(size_t*)(wideString + 0x10);
		size_t cap  = *(size_t*)(wideString + 0x18);
		const wchar_t* text = cap >= 8 ? *(const wchar_t**)wideString : (const wchar_t*)wideString;
		if (size == 0 || size > kMaxGamertagLength || !pageReadable(text, size * sizeof(wchar_t))) { return std::format("{:08x}", tag); }

		// wstr_to_str leaks its buffer, and this runs every frame
		std::string gamertag(size * 3, '\0');
		gamertag.resize(WideCharToMultiByte(CP_UTF8, 0, text, (int)size, gamertag.data(), (int)gamertag.size(), nullptr, nullptr));
		return gamertag;
	}

	// Returns nullopt when the list cannot be read, so callers keep the last known players.
	std::optional<std::vector<SessionPlayer>> readPlayers()
	{
		uintptr_t mgr = (uintptr_t)readChatManager();
		if (!mgr || !ownNetId) { return std::nullopt; }

		// mgr+0x68: map of chat users, self included. MSVC layout: +0x08 sentinel node ptr,
		// +0x10 size; node+0x00 next, +0x38 netId, +0x40 gamertag (std::wstring).
		uintptr_t sentinel = *(uintptr_t*)(mgr + 0x70);
		size_t count = *(size_t*)(mgr + 0x78);
		if (count > kMaxChatUsers || !pageReadable((void*)sentinel, sizeof(uintptr_t))) { return std::nullopt; }

		std::vector<SessionPlayer> players;
		uintptr_t node = *(uintptr_t*)sentinel;
		for (size_t i = 0; i < count; i++)
		{
			if (node == sentinel || !pageReadable((void*)node, 0x60)) { return std::nullopt; }
			uint32_t tag = (uint32_t)*(uint64_t*)(node + 0x38);
			players.push_back({ tag, readGamertag(node + 0x40, tag) });
			node = *(uintptr_t*)node;
		}
		return players;
	}

	void updateOtherPlayers()
	{
		auto players = readPlayers();
		std::lock_guard<std::mutex> lock(stateMutex);
		isPlayerListKnown = isPlayerListKnown || players;
		if (players)
		{
			std::erase_if(*players, [this](const SessionPlayer& player)
				{
					if (player.tag != ownTag()) { return false; }
					ownGamertag = player.gamertag;
					return true;
				});
		}
		if (players && *players != otherPlayers)
		{
			otherPlayers = *players;
			PLOG_INFO << "[Co-op sync] other players in session: " << otherPlayers.size();
			for (const auto& player : otherPlayers) { PLOG_INFO << std::format("[Co-op sync]   {:08x} {}", player.tag, player.gamertag); }
		}

		// Both signals are required: a misread player list alone must never open the gate.
		std::erase_if(peers, [&](const auto& peer)
			{
				if (findPlayer(peer.first) || !isStale(peer.second)) { return false; }
				PLOG_INFO << std::format("[Co-op sync] peer {:08x} left the session", peer.first);
				return true;
			});
	}

	const SessionPlayer* findPlayer(uint32_t tag) const
	{
		auto it = std::find_if(otherPlayers.begin(), otherPlayers.end(), [tag](const SessionPlayer& player) { return player.tag == tag; });
		return it == otherPlayers.end() ? nullptr : &*it;
	}

	std::string playerName(uint32_t tag) const
	{
		const SessionPlayer* player = findPlayer(tag);
		return player ? player->gamertag : std::format("{:08x}", tag);
	}

	// A synced action has to reach every player, or the session desyncs.
	std::optional<std::string> findBlockReason() const
	{
		for (const auto& player : otherPlayers)
		{
			if (playersAtMenu.contains(player.tag)) { continue; }
			if (!peers.contains(player.tag)) { return std::format("no HCM sync detected for {}", player.gamertag); }
		}
		for (const auto& [tag, peer] : peers)
		{
			if (isStale(peer)) { return std::format("HCM of {} stopped responding", playerName(tag)); }
		}
		return std::nullopt;
	}

	bool isAloneInMission() const
	{
		return peers.empty() && std::all_of(otherPlayers.begin(), otherPlayers.end(), [this](const SessionPlayer& player) { return playersAtMenu.contains(player.tag); });
	}

	// The first player record belongs to the host on every PC. Returns nullopt when it cannot be told.
	std::optional<bool> isHosting() const
	{
		auto game = syncedGames.find(getCurrentGame());
		if (game == syncedGames.end() || !game->second.firstPlayerDatum || ownNetId == 0) { return std::nullopt; }

		uintptr_t datumAddress;
		if (!game->second.firstPlayerDatum->resolve(&datumAddress)) { return std::nullopt; }

		uint64_t hostNetId = 0;
		if (!MultilevelPointerSpecialisation::Resolved((void*)(datumAddress + game->second.firstPlayerNetIdOffset)).readData(&hostNetId)) { return std::nullopt; }
		if (hostNetId == 0) { return std::nullopt; }
		return hostNetId == ownNetId;
	}

	// Clients cannot run past the host, so they all still have to run the host's next tick.
	bool isPausedAsHost(uint32_t tick) const
	{
		if (!settings->togglePause->GetValue() || isHosting() != true) { return false; }
		return tick == lastTick && realTimeMs() >= lastTickChangeMs + kPauseSettleMs;
	}

	// The next tick must not run until every player has the command that is scheduled for it.
	bool isHoldingPause() const
	{
		uint64_t now = realTimeMs();
		return std::any_of(pendingExec.begin(), pendingExec.end(), [now](const PendingExec& exec) { return now < exec.holdPauseUntilMs; });
	}

	void cancelUnsentWhilePaused()
	{
		std::vector<PendingExec> cancelled;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			uint64_t now = realTimeMs();
			std::erase_if(pendingExec, [&](const PendingExec& exec)
				{
					if (exec.wasSent || exec.sendDeadlineMs == 0 || now <= exec.sendDeadlineMs) { return false; }
					cancelled.push_back(exec);
					return true;
				});
		}
		for (const auto& exec : cancelled) { showCancelled(exec); }
	}

	void showCancelled(const PendingExec& exec) { showCommandMessage(exec.command, " cancelled, chat message failed to send."); }

	void updateCoopState(uint32_t tick)
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		bool isAlone = isAloneInMission();
		setCoopState(isSyncOn() && !isAlone, tick != 0 && !isAlone && isHosting() == false);
		setPauseLocked(*settings->isCoopClient || isHoldingPause());
	}

	void setPauseLocked(bool isLocked)
	{
		settings->togglePause->SetInputLocked(isLocked);
		settings->advanceTicksLocked->store(isLocked);
	}

	void setCoopState(bool isInCoop, bool isClient)
	{
		if (settings->isCoopClient->exchange(isClient) != isClient) { PLOG_INFO << "[Co-op sync] playing as a co-op client: " << isClient; }
		settings->isInCoop->store(isInCoop);
		settings->GUIShowingPausesGame   ->SetInputLocked(isInCoop || isClient);
		settings->consoleCommandPauseGame->SetInputLocked(isInCoop || isClient);
	}

	// The host does not stop right away when a client pauses, and Reach kicks the client after a while.
	void turnOffPauseAsClient()
	{
		if (!*settings->isCoopClient || !settings->togglePause->GetValue()) { return; }
		settings->togglePause->ApplyValue(false);
		showMessage("Pause turned off, only the host can pause.");
	}

	// Greys out everything trySync would refuse because of a command that is still pending.
	static std::map<std::string, std::shared_ptr<std::atomic<bool>>> getCommandLocks(const SettingsStateAndEvents& settings)
	{
		std::map<std::string, std::shared_ptr<std::atomic<bool>>> locks
		{
			{ "teleport", settings.forceTeleportLocked    },
			{ "launch"  , settings.forceLaunchLocked      },
			{ "health"  , settings.setPlayerHealthLocked  },
			{ "bsp"     , settings.switchBSPLocked        },
			{ "dump"    , settings.dumpCheckpointLocked   },
			{ "inject"  , settings.injectCheckpointLocked },
		};
		for (const auto& [skull, isLocked] : settings.skullLocks) { locks[std::format("skull|{}", magic_enum::enum_name(skull))] = isLocked; }
		return locks;
	}

	void updateInputLocks()
	{
		bool isEverythingLocked = std::any_of(pendingExec.begin(), pendingExec.end(), changesTickTiming);
		std::set<std::string> pendingNames;
		for (const auto& exec : pendingExec)
		{
			auto names = getAffectedNames(exec.command);
			pendingNames.insert(names.begin(), names.end());

			// The menu does not know the target yet, so its button only waits for this player's own command.
			auto command = SyncedCommand::fromText(exec.command);
			if (command && exec.senderTag == ownTag()) { pendingNames.insert(syncedCommands.at(command->type).lockName); }
		}
		if (pendingAsk) { pendingNames.merge(getAffectedNames(pendingAsk->command)); }

		settings->coopSyncToggle->SetInputLocked(!pendingExec.empty()); // the other players will apply it too
		for (const auto& [name, setting] : syncedSettings) { setting.setLocked(isEverythingLocked || pendingNames.contains(name)); }
		for (const auto& [name, action] : syncedActions)   { action.isLocked->store(isEverythingLocked || pendingNames.contains(name)); }
		for (const auto& [name, isLocked] : commandLocks)  { isLocked->store(isEverythingLocked || pendingNames.contains(name)); }
	}

	static std::set<std::string> getAffectedNames(const std::string& command)
	{
		std::set<std::string> names;
		if (auto syncedCommand = SyncedCommand::fromText(command))
		{
			const auto& info = syncedCommands.at(syncedCommand->type);
			return { info.hasTarget ? info.lockName + "|" + syncedCommand->getArg<std::string>(0) : info.lockName };
		}
		auto parts = splitPipes(command);
		for (size_t i = 1; i < parts.size(); i += 2) { names.insert(parts[i]); }
		return names;
	}

	bool isAlreadyPending(const std::string& command) const
	{
		auto names = getAffectedNames(command);
		return std::any_of(pendingExec.begin(), pendingExec.end(), [&](const PendingExec& exec)
			{
				auto pendingNames = getAffectedNames(exec.command);
				return std::any_of(names.begin(), names.end(), [&](const std::string& name) { return pendingNames.contains(name); });
			});
	}

	GameState getCurrentGame() const { return mccStateHook->getCurrentMCCState().currentGameState; }

	uint32_t readMissionTick()
	{
		// isGameCurrentlyPlaying logs a full stack trace per call in debug builds, and this runs every frame
		if (mccStateHook->getCurrentMCCState().currentPlayState != PlayState::Ingame) { return 0; }
		auto game = syncedGames.find(getCurrentGame());
		if (game == syncedGames.end()) { return 0; }
		uint32_t tick = 0;
		if (!game->second.tickCounter->readData(&tick)) { return 0; }
		return tick;
	}

	// HCMSpeedhack hooks QueryPerformanceCounter (and with it std::chrono::steady_clock),
	// GetTickCount and timeGetTime, so those run at game speed.
	static uint64_t realTimeMs()
	{
		ULONGLONG hundredNanoseconds = 0;
		QueryUnbiasedInterruptTime(&hundredNanoseconds);
		return hundredNanoseconds / 10000;
	}

	static bool isStale(const Peer& peer)
	{
		return realTimeMs() > peer.lastSeenMs + kStaleAfterMs;
	}

	bool isSyncOn() const { return settings->coopSyncToggle->GetValue() && !isClosing; }

	double getGameSpeed() const
	{
		return settings->speedhackToggle->GetValue() ? settings->speedhackSetting->GetValue() : 1.0;
	}

	double getTicksPerSecond() const { return getCurrentGame() == GameState(GameState::Value::Halo1) ? 30 : 60; }

	double getDeliverySeconds() const
	{
		double leadSeconds = 0;
		for (const auto& [tag, peer] : peers)
		{
			auto roundTripMs = peer.getRoundTripMs();
			double peerLeadSeconds = roundTripMs ? *roundTripMs / 1000.0 * kRoundTripMultiplier : kDefaultLeadSeconds;
			leadSeconds = std::max(leadSeconds, peerLeadSeconds);
		}
		return leadSeconds;
	}

	// Message delivery takes the same real time at any game speed.
	uint32_t getExecLeadTicks() const
	{
		return (uint32_t)(getTicksPerSecond() * std::max(kMinExecLeadSeconds, getDeliverySeconds() * std::min(getGameSpeed(), kMaxLeadSpeed)));
	}

	std::string makeBeacon(uint64_t now)
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		std::string beacon = "HI";
		for (const auto& [tag, peer] : peers)
		{
			if (peer.lastBeaconMs == 0) { continue; }
			beacon += std::format("|{:08x}:{}:{}", tag, peer.lastBeaconSeq, now - peer.lastBeaconMs);
		}

		uint32_t seq = nextSeq++;
		std::erase_if(sentBeacons, [now](const auto& sent) { return now > sent.second + kBeaconIntervalMs + kStaleAfterMs; });
		sentBeacons[seq] = now;
		return wire(beacon, 0, seq);
	}

	void onBeacon(Peer& peer, uint32_t seq, const std::string& answers)
	{
		uint64_t now = realTimeMs();
		if (seq > peer.lastBeaconSeq)
		{
			peer.lastBeaconSeq = seq;
			peer.lastBeaconMs  = now;
		}

		for (const auto& answer : splitPipes(answers))
		{
			uint32_t answeredTag = 0, answeredSeq = 0, heldMs = 0;
			if (sscanf_s(answer.c_str(), "%x:%u:%u", &answeredTag, &answeredSeq, &heldMs) != 3 || answeredTag != ownTag()) { continue; }
			auto sent = sentBeacons.find(answeredSeq);
			if (sent == sentBeacons.end() || now < sent->second + heldMs) { continue; }

			uint64_t roundTripMs = now - sent->second - heldMs;
			if (roundTripMs > kStaleAfterMs) { continue; } // chat history read again, not a real delivery
			peer.roundTripsMs.push_back(roundTripMs);
			if (peer.roundTripsMs.size() > kRoundTripSamples) { peer.roundTripsMs.pop_front(); }
		}
	}

	std::string getPlayerStatus(uint32_t tag, uint32_t tick) const
	{
		if (!isSyncOn()) { return "-"; }
		if (playersAtMenu.contains(tag)) { return "At the menu"; }
		if (tick == 0) { return "Waiting for mission"; }
		auto peer = peers.find(tag);
		if (peer == peers.end()) { return "No HCM sync"; }
		return isStale(peer->second) ? "Not responding" : "Synced";
	}

	std::string getSyncSummary(uint32_t tick) const
	{
		if (!isSyncOn() || tick == 0 || isAloneInMission()) { return "Ready: no"; }
		if (auto blockReason = findBlockReason()) { return std::format("Ready: no ({})", *blockReason); }
		return "Ready: yes";
	}

	void updateStatus(uint32_t tick)
	{
		uint64_t now = realTimeMs();
		if (now < lastStatusMs + kStatusIntervalMs) { return; }
		lastStatusMs = now;

		CoopSyncStatus status;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			status.summary = getSyncSummary(tick);
			status.delay   = "Command delay: N/A";
			if (!peers.empty())
			{
				uint32_t leadTicks = getExecLeadTicks();
				status.delay = std::format("Command delay: {:.2f} s ({} ticks)", leadTicks / (getTicksPerSecond() * getGameSpeed()), leadTicks);
			}
			if (!ownGamertag.empty()) { status.players.push_back({ ownGamertag, "You", std::nullopt }); }
			for (const auto& player : otherPlayers)
			{
				auto peer = peers.find(player.tag);
				status.players.push_back({ player.gamertag, getPlayerStatus(player.tag, tick), peer == peers.end() ? std::nullopt : peer->second.getRoundTripMs() });
			}
		}
		settings->coopSyncStatus->set(std::move(status));
	}

	// sentTogether: settings the feature reads together with this one, applied first.
	// isSynced: when it returns false the change stays local.
	template<typename T>
	void addSyncedSetting(std::shared_ptr<BinarySetting<T>> setting, const std::string& displayName, std::vector<std::string> sentTogether = {}, std::function<bool()> isSynced = [] { return true; })
	{
		std::string name = setting->getOptionName();
		for (const auto& otherName : sentTogether) { syncedSettings.at(otherName).isOptionOfToggle = true; }
		auto interceptor = [this, name, sentTogether, isSynced](T newValue)
			{
				if (!isSynced()) { return false; }
				std::string command = "set";
				for (const auto& otherName : sentTogether) { command += std::format("|{}|{}", otherName, syncedSettings.at(otherName).getWireValue()); }
				return trySync(std::format("{}|{}|{}", command, name, WireValue::toText(newValue)));
			};

		syncedSettings[name] =
		{
			.getDisplayText   = [displayName](const std::string& text)
				{
					if constexpr (std::is_same_v<T, bool>) { return displayName + toOnOff(text); }
					return displayName + " " + text;
				},
			.getWireValue     = [setting]() { return WireValue::toText(setting->GetValue()); },
			.isValidWireValue = [setting](const std::string& text)
				{
					auto value = WireValue::fromText<T>(text);
					return value && setting->IsValidInput(*value);
				},
			.apply            = [setting](const std::string& text) { setting->ApplyValue(*WireValue::fromText<T>(text)); },
			.setIntercepted   = [setting, interceptor](bool isIntercepted)
				{
					if (!isIntercepted) { setting->SetInputInterceptor(nullptr); return; }
					setting->SetInputInterceptor(interceptor);
				},
			.setLocked        = [setting](bool isLocked) { setting->SetInputLocked(isLocked); },
			.turnOff          = [setting]()
				{
					if constexpr (std::is_same_v<T, bool>)
					{
						if (!setting->GetValue()) { return false; }
						setting->ApplyValue(false);
						return true;
					}
					return false;
				},
		};
	}

	// Every setting that changes the simulation. Anything not listed applies instantly.
	void buildSyncedSettings()
	{
		addSyncedSetting(settings->invulnerabilityNPCToggle, "NPC Invulnerability");
		addSyncedSetting(settings->invulnerabilityToggle   , "Invulnerability", { settings->invulnerabilityNPCToggle->getOptionName() });
		addSyncedSetting(settings->aiFreezeToggle          , "Freeze AI");
		addSyncedSetting(settings->disableBarriersToggle   , "Disable Barriers");
		addSyncedSetting(settings->naturalCheckpointDisable, "Disable Natural Checkpoints");
		addSyncedSetting(settings->infiniteAmmoToggle      , "Infinite Ammo");
		addSyncedSetting(settings->bottomlessClipToggle    , "Bottomless Clip");
		addSyncedSetting(settings->speedhackSetting        , "Speedhack speed", {}, [this]() { return settings->speedhackToggle->GetValue(); });
		addSyncedSetting(settings->speedhackToggle         , "Speedhack", { settings->speedhackSetting->getOptionName() });
	}

	// A toggle that is already on when a mission starts with other players would desync it instantly.
	void turnOffTogglesOnEntry()
	{
		uint32_t tick = readMissionTick();
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (mccStateHook->getCurrentMCCState().currentPlayState == PlayState::MainMenu) { isEntryCheckPending = true; return; }
			if (!isEntryCheckPending) { return; }

			// Once a solo mission runs, someone joining the lobby must not switch off this player's cheats.
			if (otherPlayers.empty())
			{
				if (tick != 0 && isPlayerListKnown) { isEntryCheckPending = false; }
				return;
			}
			isEntryCheckPending = false;
		}
		if (!isSyncOn()) { return; }

		std::string turnedOff;
		for (const auto& [name, setting] : syncedSettings)
		{
			if (setting.isOptionOfToggle || !setting.turnOff()) { continue; }
			turnedOff += (turnedOff.empty() ? "" : ", ") + name;
		}
		if (!turnedOff.empty()) { PLOG_INFO << "[Co-op sync] turned off for the start of the mission: " << turnedOff; }
	}

	static std::string toOnOff(const std::string& wireBool) { return wireBool == "1" ? " on" : " off"; }

	// Only for commands that passed isSupportedCommand or were made by this HCM.
	std::string getDisplayText(const std::string& command) const
	{
		if (auto syncedCommand = SyncedCommand::fromText(command))
		{
			const auto& info = syncedCommands.at(syncedCommand->type);
			const auto& args = syncedCommand->args;
			if (syncedCommand->type == SyncedCommandType::skull) { return info.displayName + " " + args.at(0) + toOnOff(args.at(1)); }
			if (syncedCommand->type == SyncedCommandType::dumpCheckpoint || syncedCommand->type == SyncedCommandType::injectCheckpoint) { return info.displayName; }
			return info.hasTarget ? info.displayName : info.displayName + " " + args.at(0);
		}

		auto parts = splitPipes(command);
		if (parts.at(0) == "cmd") { return syncedActions.at(parts.at(1)).displayName; }

		// The last setting is the one that was changed, the ones before it are only sent along.
		return syncedSettings.at(parts.at(parts.size() - 2)).getDisplayText(parts.back());
	}

	void showMessage(const std::string& text)
	{
		if (auto messagesGUI = messagesGUIWeak.lock()) { messagesGUI->addMessage("[Co-op sync] " + text); }
	}

	void showBlocked(const std::string& reason)
	{
		std::string text = std::format("blocked ({})", reason);
		showMessage(text);
		PLOG_INFO << "[Co-op sync] " << text;
	}

	static std::string toDelayText(uint32_t ticks) { return std::format(" in {} tick{}", ticks, ticks == 1 ? "" : "s"); }

	void showCommandMessage(const std::string& command, const std::string& outcome)
	{
		std::string text = getDisplayText(command) + outcome;
		showMessage(text);
		PLOG_INFO << std::format("[Co-op sync] {} ({})", text, command);
	}

	void queueSend(const std::string& wireText)
	{
		if (wireText.size() > 250) { PLOG_ERROR << "[Co-op sync] message too long, dropped: " << wireText; return; }
		std::lock_guard<std::mutex> lock(sendMutex);
		sendQueue.push_back(wireText);
	}

	// FUN_14025B684 expects a signed verification doc, so raw text is silently
	// dropped; direct PartyChatControlSendText bypasses the verify pipeline and
	// the receiver's record handler derefs the missing context (+0x1f0 null ->
	// std::out_of_range -> terminate). FUN_14025AF70 is MCC's own chat-submit
	// entry: it queues the verification task that produces the doc, so the
	// message arrives as a fully-formed verified text record.
	void submitChat(void* mgr, const std::string& text)
	{
		submitFn(mgr, ownNetId, 0, text.c_str(), 0);
	}

	void* readChatManager()
	{
		uintptr_t slot = 0;
		if (!chatManagerGlobal->resolve(&slot)) { return nullptr; }
		return *(void**)slot;
	}

	void drainSends()
	{
		void* mgr = readChatManager();
		if (!mgr) { return; }
		if (!ownNetId) { ownNetId = resolveOwnNetId(mgr); }
		if (!ownNetId) { return; }

		std::lock_guard<std::mutex> lock(sendMutex);
		while (!sendQueue.empty())
		{
			std::string wireText = sendQueue.front();
			sendQueue.pop_front();
			submitChat(mgr, wireText);
		}
	}

	bool queueIsEmpty()
	{
		std::lock_guard<std::mutex> lock(sendMutex);
		return sendQueue.empty();
	}

	std::string wire(const std::string& cmdAndArgs, uint32_t tick, uint32_t seq)
	{
		return std::format("HCM|v1|s{:08x}|q{}|t{}|{}", ownTag(), seq, tick, cmdAndArgs);
	}

	std::string wire(const std::string& cmdAndArgs, uint32_t tick = 0)
	{
		return wire(cmdAndArgs, tick, nextSeq++);
	}

	static std::vector<std::string> splitPipes(const std::string& text)
	{
		std::vector<std::string> parts;
		std::stringstream stream(text);
		std::string part;
		while (std::getline(stream, part, '|')) { parts.push_back(part); }
		return parts;
	}

	bool isSupportedCommand(const std::string& command) const
	{
		if (auto syncedCommand = SyncedCommand::fromText(command))
		{
			if (syncedCommand->type == SyncedCommandType::dumpCheckpoint)   { return CoopCheckpoint::DumpCommand::fromSyncedCommand(*syncedCommand).has_value(); }
			if (syncedCommand->type == SyncedCommandType::injectCheckpoint) { return CoopCheckpoint::InjectCommand::fromSyncedCommand(*syncedCommand).has_value(); }
			return syncedCommand->args.size() == syncedCommands.at(syncedCommand->type).argCount;
		}

		auto parts = splitPipes(command);
		if (parts.size() == 2 && parts[0] == "cmd") { return syncedActions.contains(parts[1]); }
		if (parts.size() < 3 || parts.size() % 2 == 0 || parts[0] != "set") { return false; }

		for (size_t i = 1; i < parts.size(); i += 2)
		{
			auto setting = syncedSettings.find(parts[i]);
			if (setting == syncedSettings.end()) { return false; }
			if (!setting->second.isValidWireValue(parts[i + 1])) { return false; }
		}
		return true;
	}

	void applyCommand(const PendingExec& exec)
	{
		PLOG_INFO << std::format("[Co-op sync] applying @{} from {:08x} q{}: {}", exec.targetTick, exec.senderTag, exec.seq, exec.command);

		if (auto syncedCommand = SyncedCommand::fromText(exec.command))
		{
			applySyncedCommand(*settings, getCurrentGame(), *syncedCommand);
			return;
		}

		auto parts = splitPipes(exec.command);
		if (parts[0] == "cmd")
		{
			if (parts[1] == nameof(forceMissionRestartEvent))
			{
				// Peers can disagree on whether they see tick 0 during a restart, so nothing may stay queued across it.
				std::lock_guard<std::mutex> lock(stateMutex);
				pendingExec.clear();
			}
			syncedActions.at(parts[1]).event->operator()();
			return;
		}

		for (size_t i = 1; i < parts.size(); i += 2)
		{
			syncedSettings.at(parts[i]).apply(parts[i + 1]);
		}
	}

	// Every message is extracted at least twice (bubble and history), and the history
	// can be re-extracted much later.
	bool markSequenceSeen(uint32_t tag, uint32_t seq)
	{
		auto& seen = seenSequences[tag];
		if (seen.highest >= kSeqWindow && seq <= seen.highest - kSeqWindow) { return false; }
		if (!seen.recent.insert(seq).second) { return false; }

		seen.highest = std::max(seen.highest, seq);
		if (seen.highest >= kSeqWindow)
		{
			seen.recent.erase(seen.recent.begin(), seen.recent.upper_bound(seen.highest - kSeqWindow));
		}
		return true;
	}

	void onHcmMessage(const char* text)
	{
		uint32_t tag = 0, seq = 0, messageTick = 0;
		char cmd[32] = {};
		char arg[200] = {};
		int fieldCount = sscanf_s(text, "HCM|v1|s%x|q%u|t%u|%31[^|]|%199[^\n]", &tag, &seq, &messageTick, cmd, (unsigned)sizeof(cmd), arg, (unsigned)sizeof(arg));
		if (fieldCount < 4) { PLOG_WARNING << "[Co-op sync] malformed: " << text; return; }
		if (tag == ownTag()) { return; }

		uint32_t tick = readMissionTick();
		bool isMenuReply = std::string_view(cmd) == "HI" && std::string_view(arg) == "menu";
		bool isBye = std::string_view(cmd) == "BYE";
		bool hasJustLeft = false;
		std::string senderName;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (!markSequenceSeen(tag, seq) || !isSyncOn()) { return; }
			senderName = playerName(tag);
			auto bye = byeSequences.find(tag);
			bool isOlderThanBye = bye != byeSequences.end() && seq < bye->second; // messages can arrive out of order
			if (tick != 0 && isBye && !isOlderThanBye)
			{
				peers.erase(tag);
				byeSequences[tag] = seq;
			}
			if (tick != 0 && !isMenuReply && !isBye && !isOlderThanBye)
			{
				byeSequences.erase(tag);
				Peer& peer = peers[tag];
				peer.lastSeenMs = realTimeMs();
				if (std::string_view(cmd) == "HI") { onBeacon(peer, seq, arg); }
				playersAtMenu.erase(tag);
			}
			// Only believed from players seen in this mission: anyone else may still be loading into it.
			if (tick != 0 && isMenuReply && peers.erase(tag) > 0)
			{
				playersAtMenu.insert(tag);
				hasJustLeft = true;
			}
		}
		if (hasJustLeft) { PLOG_INFO << std::format("[Co-op sync] {} left the mission", senderName); }

		if (isBye)
		{
			PLOG_INFO << "[Co-op sync] bye from " << senderName;
			return;
		}

		std::string command(cmd);
		if (command == "HI")
		{
			if (!isMenuReply) { replyIfAtMenu(); }
			return;
		}
		if (command == "EXEC")  { onExecMessage({ messageTick, tag, seq, arg }, tick); return; }
		if (command == "ASK")   { onAskMessage(tag, seq, arg, tick); return; }
		if (command == "READY") { onReadyMessage(tag, arg); return; }
		PLOG_WARNING << "[Co-op sync] unknown cmd: " << cmd;
	}

	void replyIfAtMenu()
	{
		uint64_t now = realTimeMs();
		if (atMenuSinceMs == 0 || now < atMenuSinceMs + kMenuSettleMs) { return; }
		if (now < lastMenuReplyMs + kMenuReplyIntervalMs) { return; }
		lastMenuReplyMs = now;
		queueSend(wire("HI|menu"));
	}

	void onExecMessage(const PendingExec& exec, uint32_t tick)
	{
		if (tick == 0) { PLOG_WARNING << "[Co-op sync] EXEC outside a mission ignored: " << exec.command; return; }
		if (!isSupportedCommand(exec.command))
		{
			PLOG_WARNING << std::format("[Co-op sync] {:08x} sent an unsupported command, HCM versions differ? {}", exec.senderTag, exec.command);
			showMessage("Ignored a command that this HCM does not support.");
			return;
		}
		if (exec.targetTick <= tick)
		{
			PLOG_WARNING << std::format("[Co-op sync] {} from {:08x} arrived {} ticks late, dropped. Expect a desync.", exec.command, exec.senderTag, tick - exec.targetTick);
			return;
		}

		std::string senderName;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			pendingExec.push_back(exec);
			updateInputLocks();
			senderName = playerName(exec.senderTag);
		}
		showCommandMessage(exec.command, std::format(" from {}{}", senderName, toDelayText(exec.targetTick - tick)));
	}

	static bool needsPreparation(const std::string& command)
	{
		auto syncedCommand = SyncedCommand::fromText(command);
		return syncedCommand && syncedCommands.at(syncedCommand->type).needsPreparation;
	}

	void onAskMessage(uint32_t tag, uint32_t seq, const std::string& command, uint32_t tick)
	{
		if (tick == 0) { PLOG_WARNING << "[Co-op sync] ASK outside a mission ignored: " << command; return; }
		if (!isSupportedCommand(command) || !needsPreparation(command))
		{
			PLOG_WARNING << std::format("[Co-op sync] {:08x} asked for an unsupported command, HCM versions differ? {}", tag, command);
			return;
		}

		std::string senderName;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			senderName = playerName(tag);
		}
		prepareThread = std::jthread([this, tag, seq, command, senderName, game = getCurrentGame()]()
			{
				bool isReady = false;
				try { settings->prepareSyncedCommandEvent->operator()(game, *SyncedCommand::fromText(command), isReady); }
				catch (HCMRuntimeException& ex) { PLOG_ERROR << "[Co-op sync] prepare: " << ex.what(); }
				catch (std::exception& ex)      { PLOG_ERROR << "[Co-op sync] prepare: " << ex.what(); }

				PLOG_INFO << std::format("[Co-op sync] {} from {:08x} q{}, ready: {}", command, tag, seq, isReady);
				if (!isReady) { showCommandMessage(command, std::format(" from {} is not possible, you don't have that checkpoint.", senderName)); }
				queueSend(wire(std::format("READY|{:08x}:{}|{}", tag, seq, WireValue::toText(isReady))));
			});
	}

	void askPeers(const std::string& command)
	{
		if (pendingAsk) { return; }

		uint32_t seq        = nextSeq++;
		uint64_t deadlineMs = realTimeMs() + (uint64_t)(getDeliverySeconds() * 1000) + kMaxPrepareMs;
		pendingAsk = PendingAsk{ command, seq, {}, deadlineMs };
		for (const auto& [tag, peer] : peers) { pendingAsk->unansweredTags.insert(tag); }
		queueSend(wire("ASK|" + command, 0, seq));
		updateInputLocks();
		showCommandMessage(command, ": checking that everyone has it");
	}

	void onReadyMessage(uint32_t tag, const std::string& answer)
	{
		uint32_t askedTag = 0, askedSeq = 0, isReady = 0;
		if (sscanf_s(answer.c_str(), "%x:%u|%u", &askedTag, &askedSeq, &isReady) != 3) { PLOG_WARNING << "[Co-op sync] malformed answer: " << answer; return; }

		std::string command;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (!pendingAsk || askedTag != ownTag() || askedSeq != pendingAsk->seq) { return; }
			if (isReady != 1)
			{
				cancelAsk(std::format("{} doesn't have that checkpoint", playerName(tag)));
				return;
			}
			pendingAsk->unansweredTags.erase(tag);
			if (!pendingAsk->unansweredTags.empty()) { return; }

			command = pendingAsk->command;
			pendingAsk.reset();
			updateInputLocks();
		}
		if (!trySync(command, true)) { showCommandMessage(command, " cancelled, nobody is left to sync with."); }
	}

	void cancelAsk(const std::string& reason)
	{
		showCommandMessage(pendingAsk->command, std::format(" cancelled, {}.", reason));
		pendingAsk.reset();
		updateInputLocks();
	}

	void cancelUnansweredAsk()
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		if (!pendingAsk || realTimeMs() <= pendingAsk->deadlineMs) { return; }

		std::string names;
		for (uint32_t tag : pendingAsk->unansweredTags) { names += (names.empty() ? "" : ", ") + playerName(tag); }
		cancelAsk("no answer from " + names);
	}

	// Reverts and restarts rewind the tick counter, which would push a later command's target tick
	// far into the future. A speed change shortens the real time left before the target tick.
	static bool changesTickTiming(const PendingExec& exec)
	{
		if (auto syncedCommand = SyncedCommand::fromText(exec.command))
		{
			auto inject = CoopCheckpoint::InjectCommand::fromSyncedCommand(*syncedCommand);
			return inject && inject->forcesRevert;
		}
		return exec.command == "cmd|forceRevertEvent"
			|| exec.command == "cmd|forceDoubleRevertEvent"
			|| exec.command == "cmd|forceMissionRestartEvent"
			|| exec.command.starts_with("set|speedhack");
	}

	void onGameTick(uint32_t tick)
	{
		std::vector<PendingExec> due;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			std::erase_if(pendingExec, [&](const PendingExec& exec)
				{
					if (exec.targetTick > tick) { return false; }
					due.push_back(exec);
					return true;
				});
		}

		std::sort(due.begin(), due.end(), [](const PendingExec& a, const PendingExec& b)
			{
				return std::tie(a.targetTick, a.senderTag, a.seq) < std::tie(b.targetTick, b.senderTag, b.seq);
			});

		for (const auto& exec : due)
		{
			if (!exec.wasSent)
			{
				showCancelled(exec);
				continue;
			}
			if (exec.targetTick != tick) { PLOG_WARNING << std::format("[Co-op sync] {} applied {} ticks late", exec.command, tick - exec.targetTick); }
			try { applyCommand(exec); }
			catch (HCMRuntimeException& ex) { showCommandMessage(exec.command, std::format(" failed: {}", ex.what())); }
			catch (std::exception& ex) { showCommandMessage(exec.command, std::format(" failed: {}", ex.what())); }
		}
	}

	void updateTickSubscription()
	{
		bool wantsTicks;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			wantsTicks = !peers.empty() || !pendingExec.empty();
		}
		auto game = syncedGames.find(getCurrentGame());
		auto wantedTickHook = wantsTicks && game != syncedGames.end() ? game->second.gameTickEventHook : nullptr;
		if (wantedTickHook == subscribedTickHook) { return; }

		gameTickCallback.reset();
		subscribedTickHook = wantedTickHook;
		if (!subscribedTickHook) { return; }
		gameTickCallback = subscribedTickHook->getGameTickEvent()->subscribe([this](uint32_t tick) { onGameTick(tick); });
	}

	void trackTick(uint32_t tick)
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		if (tick != lastTick)
		{
			lastTick         = tick;
			lastTickChangeMs = realTimeMs();
		}
		if (tick == 0 || !isSyncOn())
		{
			if (tick != 0 && !peers.empty()) { queueSend(wire("BYE")); }
			peers.clear();
			playersAtMenu.clear();
			byeSequences.clear();
			pendingExec.clear();
			pendingAsk.reset();
		}
		updateInputLocks();
	}

	void onPumpTick()
	{
		if (!ownNetId)
		{
			void* mgr = readChatManager();
			if (mgr) { ownNetId = resolveOwnNetId(mgr); }
		}

		uint32_t tick = readMissionTick();
		trackTick(tick);
		updateHaltLimits(isSyncOn() ? getGameSpeed() : 1.0);
		updateOtherPlayers();
		cancelUnsentWhilePaused();
		cancelUnansweredAsk();
		updateCoopState(tick);
		turnOffPauseAsClient();
		turnOffTogglesOnEntry();
		updateTickSubscription();
		updateStatus(tick);

		uint64_t now = realTimeMs();
		bool isAtMenu = mccStateHook->getCurrentMCCState().currentPlayState == PlayState::MainMenu;
		if (!isAtMenu) { atMenuSinceMs = 0; }
		if (isAtMenu && atMenuSinceMs == 0) { atMenuSinceMs = now; }
		if (tick == 0 || !isSyncOn()) { lastHelloMs = 0; return; }
		if (now < lastHelloMs + kBeaconIntervalMs) { return; }
		lastHelloMs = now;
		queueSend(makeBeacon(now));
	}

	static void pumpHookFn(SafetyHookContext& ctx)
	{
		FeatureSyncImpl* self = instance;
		if (!self) { return; }
		try { self->onPumpTick(); }
		catch (HCMRuntimeException& ex) { PLOG_ERROR << "[Co-op sync] pump: " << ex.what(); }
		catch (std::exception& ex) { PLOG_ERROR << "[Co-op sync] pump: " << ex.what(); }
	}

	// Fires on FUN_14025B170 returns inside the chat pipeline; each call site
	// keeps its out std::string at a different [rbp+off]. Blanking produces
	// the normal empty-message (filtered) case.
	static void consumeExtracted(uintptr_t rbp, intptr_t off)
	{
		FeatureSyncImpl* self = instance;
		if (!self || !rbp) { return; }
		uintptr_t ss = rbp + off;
		char* text = hcmTextOrNull(ss);
		if (!text) { return; }

		self->onHcmMessage(text);
		if (!self->settings->coopSyncHideChatMessages->GetValue()) { return; }
		*(size_t*)(ss + 0x10) = 0;
		*text = 0;
	}

	static char* hcmTextOrNull(uintptr_t ss)
	{
		size_t size = *(size_t*)(ss + 0x10);
		size_t cap  = *(size_t*)(ss + 0x18);
		char* text = cap >= 0x10 ? *(char**)ss : (char*)ss;
		if (size < 5 || !pageReadable(text, 5) || memcmp(text, "HCM|v", 5) != 0) { return nullptr; }
		return text;
	}

	// Record-loop extraction, out string at [rbp+0x70]
	static void postExtractFn(SafetyHookContext& ctx)
	{
		try { consumeExtracted(ctx.rbp, 0x70); }
		catch (...) {}
	}

	// History-entry extraction, out string at [rbp+0x07]
	static void postExtractFn2(SafetyHookContext& ctx)
	{
		try { consumeExtracted(ctx.rbp, 0x07); }
		catch (...) {}
	}

	// rsi = out string, already holds the original text. dil = the player's text chat filtering setting:
	// when set, MCC replaces a text its online check called unsafe with "####". That check can flag every HCM message of a player.
	static void skipChatFilterFn(SafetyHookContext& ctx)
	{
		if (!instance || !pageReadable((void*)ctx.rsi, 0x20)) { return; }
		if (!hcmTextOrNull(ctx.rsi)) { return; }
		ctx.rdi &= ~0xFFull;
	}

	// Null check of the local echo callback (rcx) in MCC's send function, message text at [rbp-0x38]. A null callback only skips the
	// sender's own chat entry. Blanking the text here is not an option: MCC
	// returns without sending when it is empty.
	static void skipOwnEchoFn(SafetyHookContext& ctx)
	{
		FeatureSyncImpl* self = instance;
		if (!self || !ctx.rbp) { return; }
		try
		{
			if (!self->settings->coopSyncHideChatMessages->GetValue()) { return; }
			if (!hcmTextOrNull(ctx.rbp - 0x38)) { return; }
			ctx.rcx = 0;
		}
		catch (...) {}
	}

	void workerDrain(std::shared_ptr<std::atomic<bool>> stop) // Party API can't run inside the pump callback; all sends go through here
	{
		while (!stop->load())
		{
			Sleep(50);
			if (queueIsEmpty()) { continue; }
			try { drainSends(); }
			catch (std::exception& ex) { PLOG_ERROR << "[Co-op sync] send: " << ex.what(); }
			catch (...) { PLOG_ERROR << "[Co-op sync] send: unknown exception"; }
		}
	}

public:
	FeatureSyncImpl(std::shared_ptr<PointerDataStore> ptr, std::shared_ptr<IMessagesGUI> mes, std::shared_ptr<SettingsStateAndEvents> settings, std::shared_ptr<IMCCStateHook> mccStateHook, const GameTickEventHooks& gameTickEventHooks)
		: messagesGUIWeak(mes),
		settings(settings),
		mccStateHook(mccStateHook),
		syncedActions
		{
			{ nameof(forceCheckpointEvent)    , { "Force Checkpoint"     , settings->forceCheckpointEvent    , settings->forceCheckpointLocked     } },
			{ nameof(forceRevertEvent)        , { "Force Revert"         , settings->forceRevertEvent        , settings->forceRevertLocked         } },
			{ nameof(forceDoubleRevertEvent)  , { "Force Double Revert"  , settings->forceDoubleRevertEvent  , settings->forceDoubleRevertLocked   } },
			{ nameof(forceMissionRestartEvent), { "Force Mission Restart", settings->forceMissionRestartEvent, settings->forceMissionRestartLocked } },
		},
		commandLocks(getCommandLocks(*settings))
	{
		for (const auto& [game, hook] : gameTickEventHooks)
		{
			try
			{
				syncedGames[game] = { hook, ptr->getData<std::shared_ptr<MultilevelPointer>>("tickCounter", GameState(game)) };
			}
			catch (HCMInitException& ex)
			{
				PLOG_ERROR << std::format("[Co-op sync] {} cannot sync: {}", GameState(game).toString(), ex.what());
			}
		}
		for (auto& [game, syncedGame] : syncedGames)
		{
			try
			{
				auto netIdOffset = *ptr->getData<std::shared_ptr<int64_t>>("playerRecordNetIdOffset", GameState(game));
				auto datumOffset = *ptr->getData<std::shared_ptr<int64_t>>("playerRecordDatumOffset", GameState(game));
				syncedGame.firstPlayerDatum       = ptr->getData<std::shared_ptr<MultilevelPointer>>("playerDatum", GameState(game));
				syncedGame.firstPlayerNetIdOffset = netIdOffset - datumOffset;
			}
			catch (HCMInitException& ex)
			{
				PLOG_INFO << std::format("[Co-op sync] {} cannot tell who the host is: {}", GameState(game).toString(), ex.what());
			}
		}
		if (syncedGames.empty()) { throw HCMInitException("no game tick hook available"); }

		buildSyncedSettings();

		chatManagerGlobal       = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatManagerGlobal));
		chatPumpFunction        = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatPumpFunction));
		chatExtractReturn       = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatExtractReturn));
		chatExtractReturn2      = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatExtractReturn2));
		chatEchoCallbackCheck   = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatEchoCallbackCheck));
		chatSubmitFunction      = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatSubmitFunction));
		chatSendCheckedFunction = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatSendCheckedFunction));
		chatFilterCheck         = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatFilterCheck));
		haltMaxBudget           = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(haltMaxBudget) , GameState(GameState::Value::HaloReach));
		haltCountDecay          = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(haltCountDecay), GameState(GameState::Value::HaloReach));

		uintptr_t submitAddress;
		if (!chatSubmitFunction->resolve(&submitAddress)) { throw HCMInitException(std::format("chat submit function unresolved: {}", MultilevelPointer::GetLastError())); }
		submitFn = (ChatSubmitFn)submitAddress;

		instance = this;
		pumpHook        = ModuleMidHook::make(L"main", chatPumpFunction       , (safetyhook::MidHookFn)&pumpHookFn      , true);
		extractHook     = ModuleMidHook::make(L"main", chatExtractReturn      , (safetyhook::MidHookFn)&postExtractFn   , true);
		extractHook2    = ModuleMidHook::make(L"main", chatExtractReturn2     , (safetyhook::MidHookFn)&postExtractFn2  , true);
		echoHook        = ModuleMidHook::make(L"main", chatEchoCallbackCheck  , (safetyhook::MidHookFn)&skipOwnEchoFn   , true);
		sendCheckedHook = ModuleMidHook::make(L"main", chatSendCheckedFunction, (safetyhook::MidHookFn)&sendCheckedFn   , true);
		chatFilterHook  = ModuleMidHook::make(L"main", chatFilterCheck        , (safetyhook::MidHookFn)&skipChatFilterFn, true);

		for (const auto& [name, setting] : syncedSettings) { setting.setIntercepted(true); }
		mccStateCallback = std::make_unique<ScopedCallback<eventpp::CallbackList<void(const MCCState&)>>>(mccStateHook->getMCCStateChangedEvent(), [this](const MCCState&) { turnOffTogglesOnEntry(); });
		std::thread([this, stop = workerStop]() { workerDrain(stop); }).detach();
	}

	// The next pump tick sends the BYE.
	void sayBye()
	{
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (peers.empty()) { return; }
			isClosing = true;
		}
		Sleep(kByeWaitMs);
	}

	~FeatureSyncImpl()
	{
		sayBye();
		mccStateCallback.reset();
		for (const auto& [name, setting] : syncedSettings) { setting.setIntercepted(false); }
		instance = nullptr;
		workerStop->store(true);
		pumpHook->setWantsToBeAttached(false);
		extractHook->setWantsToBeAttached(false);
		extractHook2->setWantsToBeAttached(false);
		echoHook->setWantsToBeAttached(false);
		sendCheckedHook->setWantsToBeAttached(false);
		chatFilterHook->setWantsToBeAttached(false);
		Sleep(150); // let the drain thread and in-flight hooks finish before we unmap
		updateHaltLimits(1.0);
		setCoopState(false, false);
		setPauseLocked(false);
		settings->coopSyncToggle->SetInputLocked(false);
		for (const auto& [name, setting] : syncedSettings) { setting.setLocked(false); }
		for (const auto& [name, action] : syncedActions)   { action.isLocked->store(false); }
		for (const auto& [name, isLocked] : commandLocks)  { isLocked->store(false); }
		gameTickCallback.reset();
		Sleep(50);
	}

	// Returns false when there is nobody to sync with and the caller should apply locally right away.
	bool trySync(const std::string& command, bool isEveryoneReady = false)
	{
		if (!isSyncOn()) { return false; }

		uint32_t tick = readMissionTick();
		if (tick == 0)
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			bool isLoading = mccStateHook->getCurrentMCCState().currentPlayState == PlayState::Loading;
			if (!isLoading || otherPlayers.empty()) { return false; }
			showBlocked("mission loading");
			return true;
		}

		uint32_t leadTicks;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (isAloneInMission()) { return false; }

			if (auto blockReason = findBlockReason())
			{
				showBlocked(*blockReason);
				return true;
			}
			if (isAlreadyPending(command)) { return true; }
			if (std::any_of(pendingExec.begin(), pendingExec.end(), changesTickTiming))
			{
				showBlocked("revert, restart or speed change pending");
				return true;
			}
			if (needsPreparation(command) && !isEveryoneReady)
			{
				askPeers(command);
				return true;
			}

			bool isPaused = isPausedAsHost(tick);
			leadTicks = isPaused ? 1 : getExecLeadTicks();
			uint32_t targetTick = tick + leadTicks;
			uint32_t seq = nextSeq++;
			PendingExec exec{ targetTick, ownTag(), seq, command };
			exec.wasSent      = false;
			exec.lastSendTick = isPaused ? tick : targetTick - leadTicks / kDeliveryFraction;
			if (isPaused)
			{
				uint64_t holdMs = (uint64_t)(std::max(kMinExecLeadSeconds, getDeliverySeconds()) * 1000);
				exec.holdPauseUntilMs = realTimeMs() + holdMs;
				exec.sendDeadlineMs   = exec.holdPauseUntilMs - holdMs / kDeliveryFraction;
				setPauseLocked(true);
			}
			pendingExec.push_back(exec);
			queueSend(wire("EXEC|" + command, targetTick, seq));
			updateInputLocks();
		}
		showCommandMessage(command, toDelayText(leadTicks));
		return true;
	}
};

FeatureSync::FeatureSync(std::shared_ptr<PointerDataStore> ptr, std::shared_ptr<IMessagesGUI> mes, std::shared_ptr<SettingsStateAndEvents> settings, std::shared_ptr<IMCCStateHook> mccStateHook, const GameTickEventHooks& gameTickEventHooks)
{
	try
	{
		pimpl = std::make_unique<FeatureSyncImpl>(ptr, mes, settings, mccStateHook, gameTickEventHooks);
	}
	catch (HCMInitException& ex)
	{
		PLOG_ERROR << "[Co-op sync] init failed: " << ex.what();
		mes->addMessage("[Co-op sync] not ready");
		settings->coopSyncStatus->set({ .summary = std::format("Unavailable: {}", ex.what()) });
	}

	routeRequest(settings->forceCheckpointRequestEvent    , settings->forceCheckpointEvent    , nameof(forceCheckpointEvent));
	routeRequest(settings->forceRevertRequestEvent        , settings->forceRevertEvent        , nameof(forceRevertEvent));
	routeRequest(settings->forceDoubleRevertRequestEvent  , settings->forceDoubleRevertEvent  , nameof(forceDoubleRevertEvent));
	routeRequest(settings->forceMissionRestartRequestEvent, settings->forceMissionRestartEvent, nameof(forceMissionRestartEvent));

	commandRequestCallback = std::make_unique<ScopedCallback<SyncedCommandRequestEvent>>(settings->syncedCommandRequestEvent, [this, settings](GameState game, const SyncedCommand& command)
		{
			if (pimpl && pimpl->trySync(command.toText())) { return; }
			applySyncedCommand(*settings, game, command);
		});
}

void FeatureSync::applySyncedCommand(SettingsStateAndEvents& settings, GameState game, const SyncedCommand& command)
{
	bool isHandled = false;
	settings.syncedCommandEvent->operator()(game, command, isHandled);
	if (!isHandled) { throw HCMRuntimeException(std::format("{} is not available in {}", command.getName(), game.toString())); }
}

void FeatureSync::routeRequest(std::shared_ptr<ActionEvent> requestEvent, std::shared_ptr<ActionEvent> applyEvent, std::string applyEventName)
{
	requestCallbacks.push_back(std::make_unique<ScopedCallback<ActionEvent>>(requestEvent, [this, applyEvent, applyEventName]()
		{
			if (pimpl && pimpl->trySync("cmd|" + applyEventName)) { return; }
			applyEvent->operator()();
		}));
}

FeatureSync::~FeatureSync() = default;
