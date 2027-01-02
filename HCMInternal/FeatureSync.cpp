#include "pch.h"
#include "FeatureSync.h"
#include "ModuleHook.h"
#include "MultilevelPointer.h"
#include "CoopCheckpoint.h"
#include "PacketChannel.h"
#include "SyncPlayer.h"

// SyncMessage.h has the format of the messages. The commands in them:
//   cmd|<eventName>                             fires an ActionEvent
//   set|<name>|<value>[|<name>|<value>..]       writes settings
//   <SyncedCommandType>|<args..>                runs a cheat on the target the sender worked out

static constexpr uint64_t kPingIntervalMs        = 100;
static constexpr uint64_t kUnknownPingIntervalMs = 2000; // to players whose HCM has not answered
static constexpr uint64_t kMembersIntervalMs     = 250;
static constexpr uint64_t kOffIntervalMs         = 10;
static constexpr int      kOffCopies             = 3; // packets can get lost
static constexpr int      kMaxRoundsWhileClosing = 200; // closing must not hang if sending fails
static constexpr int      kMaxReadsPerRound      = 64;
static constexpr int      kMaxReadsAtStart       = 100000;
static constexpr uint64_t kFastCopyIntervalMs    = 10;
static constexpr uint64_t kFastCopiesMs          = 200;
static constexpr uint64_t kSlowCopyIntervalMs    = 100;
static constexpr uint64_t kAskIntervalMs         = 100;

static constexpr uint64_t kMenuSettleMs        = 3000; // the state can flicker while a mission loads
static constexpr uint64_t kStatusIntervalMs    = 250;
static constexpr double   kMaxLeadSeconds      = 2;
static constexpr double   kMaxTargetSeconds    = 4;  // how far ahead another player can schedule a command. The PCs are never on the same tick
static constexpr size_t   kMaxPendingPerPlayer = 32;
static constexpr double   kMaxLeadSpeed        = 10; // the game cannot reach much higher speeds, and the delay would only grow
static constexpr uint32_t kTickReadJitter      = 2;  // the tick is read on two threads
static constexpr uint64_t kPauseSettleMs       = 100; // without a new tick, before the game counts as paused
static constexpr uint64_t kMinHoldPauseMs      = 200;
static constexpr uint64_t kMaxPrepareMs        = 5000; // for a player to prepare for a command

// Reach's host kicks a client that made it halt too often or for too long. The allowed lag is counted in ticks and the
// time on the sped-up clock, so at high game speed ordinary latency is enough to get a healthy client kicked.
static constexpr int   kDefaultHaltMaxBudgetMs = 60000;
static constexpr float kDefaultHaltCountDecay  = 1.0f / 6.0f; // per second
static constexpr float kSpedUpHaltCountDecay   = 1000.0f;     // clears the count between two halts

static constexpr size_t   kMaxChatUsers        = 64;
static constexpr size_t   kMaxGamertagLength   = 64;

class FeatureSync::FeatureSyncImpl
{
private:
	static inline std::atomic<FeatureSyncImpl*> instance = nullptr;

	struct PendingExec
	{
		uint32_t targetTick;
		uint64_t senderId;
		uint64_t seq;
		std::string command;

		// own commands only
		bool isOwn = false;
		uint64_t createdMs = 0;
		uint64_t nextCopyMs = 0;
		uint64_t holdPauseUntilMs = 0; // only when sent while paused
	};

	struct PendingAsk
	{
		std::string command;
		uint64_t seq;
		std::set<uint64_t> unansweredIds;
		uint64_t deadlineMs;
		uint64_t nextCopyMs = 0;
	};

	struct OutgoingMessage
	{
		uint64_t receiverId;
		std::string text;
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
	std::shared_ptr<MultilevelPointer> haltMaxBudget;
	std::shared_ptr<MultilevelPointer> haltCountDecay;

	std::unique_ptr<ModuleMidHook> pumpHook;
	std::unique_ptr<ScopedCallback<GameTickEvent>> gameTickCallback;
	std::shared_ptr<GameTickEventHook> subscribedTickHook;
	std::unique_ptr<ScopedCallback<eventpp::CallbackList<void(const MCCState&)>>> mccStateCallback;

	std::atomic<uint64_t>& ownNetId = *settings->localPlayerNetId; // the chat id, which the player records of the games also use

	std::atomic<bool> isClosing = false;
	std::atomic<uint64_t> atMenuSinceMs = 0;

	std::mutex stateMutex; // guards the members below, up to the blank line
	uint32_t currentTick = 0; // 0 outside a mission
	uint32_t lastAppliedTick = 0;
	uint64_t lastTickChangeMs = 0;
	uint64_t runningMs = 0; // real time that passed while the game was not paused
	uint64_t lastRunningUpdateMs = realTimeMs();
	bool isEntryCheckPending = true;
	bool isPlayerListKnown = false;
	uint64_t ownPeerId = 0;
	std::map<uint64_t, SyncPlayer> players; // everyone else in the session, with or without HCM, by the id that packets come from
	std::map<uint32_t, std::string> gamertags; // by tag, the low half of the chat id
	std::vector<PendingExec> pendingExec;
	std::optional<PendingAsk> pendingAsk; // own one only
	std::vector<OutgoingMessage> outbox;
	// Seeded from the clock so sequences keep increasing when HCM restarts mid-session;
	// the others would otherwise reject the new instance's messages as duplicates.
	uint64_t nextCommandSeq = unixTimeMs();
	uint64_t nextPingSeq = unixTimeMs();

	uint64_t lastStatusMs = 0;
	bool haltLimitsRaised = false;

	// Network thread only.
	PacketChannel packetChannel;
	bool areOldPacketsDiscarded = false;
	uint64_t lastMembersMs = 0;
	uint64_t lastPingMs = 0;
	uint64_t lastUnknownPingMs = 0;
	int offCopiesSent = 0;
	std::map<uint64_t, uint64_t> sentPings; // seq -> time sent, recent ones only

	std::thread networkThread;
	std::jthread prepareThread; // waits for the one before it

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

	void* readChatManager()
	{
		uintptr_t slot = 0;
		if (!chatManagerGlobal->resolve(&slot)) { return nullptr; }
		return *(void**)slot;
	}

	// Returns nullopt when the list cannot be read, so callers keep the last known names.
	std::optional<std::map<uint32_t, std::string>> readGamertags()
	{
		uintptr_t mgr = (uintptr_t)readChatManager();
		if (!mgr || !ownNetId) { return std::nullopt; }

		// mgr+0x68: map of chat users, self included. MSVC layout: +0x08 sentinel node ptr,
		// +0x10 size; node+0x00 next, +0x38 netId, +0x40 gamertag (std::wstring).
		uintptr_t sentinel = *(uintptr_t*)(mgr + 0x70);
		size_t count = *(size_t*)(mgr + 0x78);
		if (count > kMaxChatUsers || !pageReadable((void*)sentinel, sizeof(uintptr_t))) { return std::nullopt; }

		std::map<uint32_t, std::string> names;
		uintptr_t node = *(uintptr_t*)sentinel;
		for (size_t i = 0; i < count; i++)
		{
			if (node == sentinel || !pageReadable((void*)node, 0x60)) { return std::nullopt; }
			uint32_t tag = (uint32_t)*(uint64_t*)(node + 0x38);
			names[tag] = readGamertag(node + 0x40, tag);
			node = *(uintptr_t*)node;
		}
		return names;
	}

	void updateGamertags()
	{
		auto names = readGamertags();
		if (!names) { return; }
		std::lock_guard<std::mutex> lock(stateMutex);
		gamertags = std::move(*names);
	}

	std::string playerName(uint64_t peerId) const
	{
		auto player = players.find(peerId);
		if (player == players.end()) { return "a player who left"; }
		auto tag = player->second.getTag();
		if (!tag) { return "unknown player"; }
		auto name = gamertags.find(*tag);
		return name == gamertags.end() ? std::format("{:08x}", *tag) : name->second;
	}

	// A synced action has to reach every player, or the session desyncs.
	std::optional<std::string> findBlockReason() const
	{
		uint64_t now = realTimeMs();
		for (const auto& [peerId, player] : players)
		{
			std::string name = playerName(peerId);
			switch (player.getStatus(now))
			{
			case SyncPlayerStatus::synced:
				if (getExecLeadTicks(player) > kMaxLeadSeconds * getTicksPerRealSecond()) { return std::format("connection to {} is too slow", name); }
				break;
			case SyncPlayerStatus::atMenu:            break;
			case SyncPlayerStatus::loading:           return std::format("{} is still loading", name);
			case SyncPlayerStatus::waitingForMission: return std::format("{} is not in the mission yet", name);
			case SyncPlayerStatus::interrupted:       return std::format("connection to {} is interrupted", name);
			case SyncPlayerStatus::otherVersion:      return std::format("{} has a different HCM version", name);
			default:                                  return std::format("no HCM sync detected for {}", name);
			}
		}
		return std::nullopt;
	}

	bool isAloneInMission() const
	{
		return std::all_of(players.begin(), players.end(), [](const auto& player) { return player.second.hasLeftMission(); });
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
		return tick == currentTick && realTimeMs() >= lastTickChangeMs + kPauseSettleMs;
	}

	// The next tick must not run until every player has the command that is scheduled for it.
	bool isHoldingPause() const
	{
		uint64_t now = realTimeMs();
		return std::any_of(pendingExec.begin(), pendingExec.end(), [now](const PendingExec& exec) { return now < exec.holdPauseUntilMs; });
	}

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
			if (command && exec.isOwn) { pendingNames.insert(syncedCommands.at(command->type).lockName); }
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

	static uint64_t unixTimeMs()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	}

	bool isSyncOn() const { return settings->coopSyncToggle->GetValue() && !isClosing; }

	double getGameSpeed() const
	{
		return settings->speedhackToggle->GetValue() ? settings->speedhackSetting->GetValue() : 1.0;
	}

	double getTicksPerSecond() const { return getCurrentGame() == GameState(GameState::Value::Halo1) ? 30 : 60; }

	double getTicksPerRealSecond() const { return getTicksPerSecond() * std::clamp(getGameSpeed(), 1.0, kMaxLeadSpeed); }

	uint64_t getHoldPauseMs() const
	{
		uint64_t holdMs = kMinHoldPauseMs;
		for (const auto& [peerId, player] : players)
		{
			if (!player.hasLeftMission()) { holdMs = std::max(holdMs, player.getRoundTripMs().value_or(0)); }
		}
		return holdMs;
	}

	uint32_t getExecLeadTicks(const SyncPlayer& player) const
	{
		return getCommandLeadTicks(player.getReportedLateTicks(), getTicksPerRealSecond());
	}

	uint32_t getExecLeadTicks() const
	{
		uint32_t leadTicks = 0;
		for (const auto& [peerId, player] : players)
		{
			if (!player.hasLeftMission()) { leadTicks = std::max(leadTicks, getExecLeadTicks(player)); }
		}
		return leadTicks;
	}

	bool isRunning() const { return realTimeMs() < lastTickChangeMs + kPauseSettleMs; }

	void updateRunningTime(uint64_t now)
	{
		if (isRunning()) { runningMs += now - lastRunningUpdateMs; }
		lastRunningUpdateMs = now;
	}

	void discardLateness()
	{
		uint64_t now = realTimeMs();
		for (auto& [peerId, player] : players) { player.discardLateness(now); }
	}

	SyncPlayerState getOwnState(uint64_t now) const
	{
		if (!isSyncOn())      { return SyncPlayerState::off; }
		if (currentTick != 0) { return SyncPlayerState::mission; }
		uint64_t menuSinceMs = atMenuSinceMs;
		return menuSinceMs != 0 && now >= menuSinceMs + kMenuSettleMs ? SyncPlayerState::menu : SyncPlayerState::loading;
	}

	std::string makeMessage(const std::string& kind, const std::string& args, uint32_t tick, uint64_t seq) const
	{
		return SyncMessage{ ownTag(), seq, tick, kind, args }.toText();
	}

	std::string makePing(SyncPlayerState state, uint64_t now)
	{
		SyncPing ping{ state };
		for (const auto& [peerId, player] : players)
		{
			if (auto answer = player.makePingAnswer(peerId, now, runningMs)) { ping.answers.push_back(*answer); }
		}

		std::erase_if(sentPings, [now](const auto& sent) { return now > sent.second + kUnknownPingIntervalMs; });
		sentPings[nextPingSeq] = now;
		return makeMessage("HI", ping.toArgs(), currentTick, nextPingSeq++);
	}

	void addDuePings(std::vector<OutgoingMessage>& messages, uint64_t now)
	{
		SyncPlayerState state = getOwnState(now);
		if (state != SyncPlayerState::off) { offCopiesSent = 0; }
		if (offCopiesSent >= kOffCopies) { return; }
		if (now < lastPingMs + (state == SyncPlayerState::off ? kOffIntervalMs : kPingIntervalMs)) { return; }
		lastPingMs = now;
		if (state == SyncPlayerState::off) { offCopiesSent++; }

		bool isUnknownDue = state != SyncPlayerState::off && now >= lastUnknownPingMs + kUnknownPingIntervalMs;
		if (isUnknownDue) { lastUnknownPingMs = now; }

		std::vector<uint64_t> receiverIds;
		for (const auto& [peerId, player] : players)
		{
			if (isUnknownDue || player.isHcmKnown(now)) { receiverIds.push_back(peerId); }
		}
		if (receiverIds.empty()) { return; }

		std::string text = makePing(state, now);
		for (uint64_t peerId : receiverIds) { messages.push_back({ peerId, text }); }
	}

	void addDueCommands(std::vector<OutgoingMessage>& messages, uint64_t now)
	{
		for (auto& exec : pendingExec)
		{
			if (!exec.isOwn || now < exec.nextCopyMs) { continue; }
			exec.nextCopyMs = now + (now < exec.createdMs + kFastCopiesMs ? kFastCopyIntervalMs : kSlowCopyIntervalMs);

			std::string text = makeMessage("EXEC", exec.command, exec.targetTick, exec.seq);
			for (const auto& [peerId, player] : players)
			{
				if (!player.hasLeftMission()) { messages.push_back({ peerId, text }); }
			}
		}

		if (!pendingAsk || now < pendingAsk->nextCopyMs) { return; }
		pendingAsk->nextCopyMs = now + kAskIntervalMs;
		for (uint64_t peerId : pendingAsk->unansweredIds) { messages.push_back({ peerId, makeMessage("ASK", pendingAsk->command, 0, pendingAsk->seq) }); }
	}

	void sendDueMessages()
	{
		std::vector<OutgoingMessage> messages;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			uint64_t now = realTimeMs();
			updateRunningTime(now);
			messages.swap(outbox);
			addDueCommands(messages, now);
			addDuePings(messages, now);
		}
		for (const auto& message : messages) { packetChannel.send(message.receiverId, message.text); }
	}

	// MCC's list is the only source of ids. Sending to any other could open a connection to a stranger.
	void updateSessionMembers()
	{
		uint64_t now = realTimeMs();
		if (now < lastMembersMs + kMembersIntervalMs) { return; }
		lastMembersMs = now;

		auto members = packetChannel.getSessionMembers();
		auto tags    = packetChannel.getPlayerTags();

		std::lock_guard<std::mutex> lock(stateMutex);
		isPlayerListKnown = true;
		ownPeerId         = members.ownPeerId;
		for (auto player = players.begin(); player != players.end();)
		{
			if (std::ranges::contains(members.otherPeerIds, player->first)) { ++player; continue; }
			PLOG_INFO << std::format("[Co-op sync] {:016x} {} left the session", player->first, playerName(player->first));
			if (pendingAsk && pendingAsk->unansweredIds.contains(player->first)) { cancelAsk(playerName(player->first) + " left"); }
			player = players.erase(player);
		}
		for (uint64_t peerId : members.otherPeerIds)
		{
			if (players.try_emplace(peerId).second) { PLOG_INFO << std::format("[Co-op sync] {:016x} is in the session", peerId); }
		}
		for (const auto& [peerId, tag] : tags)
		{
			auto player = players.find(peerId);
			if (player != players.end()) { player->second.setRosterTag(tag); }
		}
	}

	void receiveMessages()
	{
		// They wait in MCC while HCM is closed, and their old ticks say nothing any more.
		if (!areOldPacketsDiscarded)
		{
			for (int i = 0; i < kMaxReadsAtStart && packetChannel.receive(); i++) {}
			areOldPacketsDiscarded = true;
		}
		for (int i = 0; i < kMaxReadsPerRound; i++)
		{
			auto packet = packetChannel.receive();
			if (!packet) { return; }
			onPacket(*packet);
		}
	}

	void runNetwork()
	{
		int roundsWhileClosing = 0;
		while (true)
		{
			try
			{
				if (packetChannel.isConnectable()) { receiveMessages(); }
				updateSessionMembers();
				sendDueMessages();
			}
			catch (HCMRuntimeException& ex) { PLOG_ERROR << "[Co-op sync] network: " << ex.what(); }
			catch (std::exception& ex)      { PLOG_ERROR << "[Co-op sync] network: " << ex.what(); }
			if (isClosing && (offCopiesSent >= kOffCopies || ++roundsWhileClosing >= kMaxRoundsWhileClosing)) { return; }
			Sleep(1);
		}
	}

	void onPing(SyncPlayer& player, const SyncMessage& message)
	{
		auto ping = SyncPing::fromArgs(message.args);
		if (!ping) { PLOG_WARNING << "[Co-op sync] malformed ping: " << message.args; return; }

		uint64_t now = realTimeMs();
		bool hadLeft = player.hasLeftMission();
		if (!player.onPing(ping->state, message.seq, now, currentTick != 0)) { return; }
		if (!hadLeft && player.hasLeftMission()) { PLOG_INFO << "[Co-op sync] a player left the mission"; }
		player.measureLateness(message.tick, currentTick, isRunning(), now, runningMs);

		for (const auto& answer : ping->answers)
		{
			if (answer.peerId != ownPeerId) { continue; }
			auto sent = sentPings.find(answer.seq);
			if (sent == sentPings.end() || now < sent->second + answer.heldMs) { continue; }
			player.onPingAnswer(answer.seq, now - sent->second - answer.heldMs, answer.lateTicks);
		}
	}

	std::string getPlayerStatusText(const SyncPlayer& player) const
	{
		if (!isSyncOn()) { return "-"; }
		switch (player.getStatus(realTimeMs()))
		{
		case SyncPlayerStatus::synced:            return "Synced";
		case SyncPlayerStatus::loading:           return "Loading";
		case SyncPlayerStatus::atMenu:            return "At the menu";
		case SyncPlayerStatus::waitingForMission: return "Waiting for mission";
		case SyncPlayerStatus::interrupted:       return "Connection interrupted";
		case SyncPlayerStatus::otherVersion:      return "Different HCM version";
		default:                                  return "No HCM sync";
		}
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
			if (tick != 0 && !isAloneInMission())
			{
				uint32_t leadTicks = getExecLeadTicks();
				status.delay = std::format("Command delay: {:.2f} s ({} ticks)", leadTicks / (getTicksPerSecond() * getGameSpeed()), leadTicks);
			}
			auto ownGamertag = gamertags.find(ownTag());
			if (ownGamertag != gamertags.end()) { status.players.push_back({ ownGamertag->second, "You", std::nullopt }); }
			for (const auto& [peerId, player] : players) { status.players.push_back({ playerName(peerId), getPlayerStatusText(player), player.getRoundTripMs() }); }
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
			if (players.empty())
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

	static std::vector<std::string> splitPipes(const std::string& text) { return splitText(text, '|'); }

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
		PLOG_INFO << std::format("[Co-op sync] applying @{} from {:016x} q{}: {}", exec.targetTick, exec.senderId, exec.seq, exec.command);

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

	void onPacket(const PacketChannel::Packet& packet)
	{
		auto message = SyncMessage::fromText(packet.text);
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			auto found = players.find(packet.peerId);
			if (found == players.end() || !isSyncOn()) { return; }

			SyncPlayer& player = found->second;
			if (SyncMessage::isFromOtherVersion(packet.text))
			{
				if (player.onOtherVersion()) { PLOG_WARNING << std::format("[Co-op sync] {:016x} has a different HCM version: {}", packet.peerId, packet.text); }
				return;
			}
			if (!message) { PLOG_WARNING << std::format("[Co-op sync] malformed message from {:016x}: {}", packet.peerId, packet.text); return; }

			player.onMessage(message->senderTag, realTimeMs());
			if (message->kind == "HI")                                             { onPing(player, *message); return; }
			if (message->kind == "EXEC" && !player.markSequenceSeen(message->seq)) { return; }
		}

		if (message->kind == "EXEC")  { onExecMessage(packet.peerId, *message); return; }
		if (message->kind == "ASK")   { onAskMessage(packet.peerId, message->seq, message->args); return; }
		if (message->kind == "READY") { onReadyMessage(packet.peerId, message->args); return; }
		PLOG_WARNING << "[Co-op sync] unknown message: " << packet.text;
	}

	void onExecMessage(uint64_t senderId, const SyncMessage& message)
	{
		const std::string& command = message.args;
		if (!isSupportedCommand(command))
		{
			PLOG_WARNING << std::format("[Co-op sync] {:016x} sent an unsupported command, HCM versions differ? {}", senderId, command);
			showMessage("Ignored a command that this HCM does not support, expect a desync.");
			return;
		}

		std::string outcome;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			outcome = schedulePeerCommand({ message.tick, senderId, message.seq, command });
		}
		showCommandMessage(command, outcome);
	}

	// Returns what to tell this player about it.
	std::string schedulePeerCommand(const PendingExec& exec)
	{
		std::string name = playerName(exec.senderId);
		if (currentTick == 0) { return std::format(" from {} ignored, no mission is running", name); }

		// The hook may already have run for the current tick.
		if (exec.targetTick < currentTick || exec.targetTick <= lastAppliedTick)
		{
			return std::format(" from {} arrived too late ({} ticks), expect a desync", name, std::max(currentTick, lastAppliedTick) - exec.targetTick);
		}
		if (exec.targetTick - currentTick > kMaxTargetSeconds * getTicksPerRealSecond()) { return std::format(" from {} ignored, it is scheduled too far ahead. Expect a desync", name); }

		size_t pendingCount = std::count_if(pendingExec.begin(), pendingExec.end(), [&](const PendingExec& other) { return other.senderId == exec.senderId; });
		if (pendingCount >= kMaxPendingPerPlayer) { return std::format(" from {} ignored, too many commands are pending. Expect a desync", name); }

		pendingExec.push_back(exec);
		updateInputLocks();
		return std::format(" from {}{}", name, toDelayText(exec.targetTick - currentTick));
	}

	static bool needsPreparation(const std::string& command)
	{
		auto syncedCommand = SyncedCommand::fromText(command);
		return syncedCommand && syncedCommands.at(syncedCommand->type).needsPreparation;
	}

	// The ASK is repeated until the answer arrives, so a lost answer only has to be sent again.
	void sendReadyAnswer(uint64_t receiverId, uint64_t askSeq, bool isReady)
	{
		outbox.push_back({ receiverId, makeMessage("READY", SyncReadyAnswer{ askSeq, isReady }.toArgs(), 0, nextCommandSeq++) });
	}

	void onAskMessage(uint64_t senderId, uint64_t seq, const std::string& command)
	{
		std::string senderName;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			auto player = players.find(senderId);
			if (currentTick == 0 || player == players.end() || seq < player->second.newestAskSeq) { return; }
			if (seq == player->second.newestAskSeq)
			{
				if (player->second.askAnswer) { sendReadyAnswer(senderId, seq, *player->second.askAnswer); }
				return;
			}
			player->second.newestAskSeq = seq;
			player->second.askAnswer.reset();
			senderName = playerName(senderId);
		}
		if (!isSupportedCommand(command) || !needsPreparation(command))
		{
			PLOG_WARNING << std::format("[Co-op sync] {:016x} asked for an unsupported command, HCM versions differ? {}", senderId, command);
			return;
		}

		// Assigning to a running thread would wait for it here and stop the pings, so the new thread does the waiting.
		prepareThread = std::jthread([this, previous = std::move(prepareThread), senderId, seq, command, senderName, game = getCurrentGame()]() mutable
			{
				if (previous.joinable()) { previous.join(); }
				if (isClosing) { return; }

				bool isReady = false;
				try { settings->prepareSyncedCommandEvent->operator()(game, *SyncedCommand::fromText(command), isReady); }
				catch (HCMRuntimeException& ex) { PLOG_ERROR << "[Co-op sync] prepare: " << ex.what(); }
				catch (std::exception& ex)      { PLOG_ERROR << "[Co-op sync] prepare: " << ex.what(); }

				PLOG_INFO << std::format("[Co-op sync] {} from {:016x} q{}, ready: {}", command, senderId, seq, isReady);
				if (!isReady) { showCommandMessage(command, std::format(" from {} is not possible, you don't have that checkpoint.", senderName)); }

				std::lock_guard<std::mutex> lock(stateMutex);
				auto player = players.find(senderId);
				if (player == players.end() || player->second.newestAskSeq != seq) { return; }
				player->second.askAnswer = isReady;
				sendReadyAnswer(senderId, seq, isReady);
			});
	}

	void askPeers(const std::string& command)
	{
		if (pendingAsk) { return; }

		pendingAsk = PendingAsk{ command, nextCommandSeq++, {}, realTimeMs() + kMaxPrepareMs };
		for (const auto& [peerId, player] : players)
		{
			if (!player.hasLeftMission()) { pendingAsk->unansweredIds.insert(peerId); }
		}
		updateInputLocks();
		showCommandMessage(command, ": checking that everyone has it");
	}

	void onReadyMessage(uint64_t senderId, const std::string& args)
	{
		auto answer = SyncReadyAnswer::fromArgs(args);
		if (!answer) { PLOG_WARNING << "[Co-op sync] malformed answer: " << args; return; }

		std::string command;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (!pendingAsk || answer->askSeq != pendingAsk->seq || !pendingAsk->unansweredIds.contains(senderId)) { return; }
			if (!answer->isReady)
			{
				cancelAsk(std::format("{} doesn't have that checkpoint", playerName(senderId)));
				return;
			}
			pendingAsk->unansweredIds.erase(senderId);
			if (!pendingAsk->unansweredIds.empty()) { return; }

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
		for (uint64_t peerId : pendingAsk->unansweredIds) { names += (names.empty() ? "" : ", ") + playerName(peerId); }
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
			updateCurrentTick(tick);
			lastAppliedTick = tick;
			std::erase_if(pendingExec, [&](const PendingExec& exec)
				{
					if (exec.targetTick > tick) { return false; }
					due.push_back(exec);
					return true;
				});
			if (std::any_of(due.begin(), due.end(), changesTickTiming)) { discardLateness(); }
		}

		std::sort(due.begin(), due.end(), [](const PendingExec& a, const PendingExec& b)
			{
				return std::tie(a.targetTick, a.senderId, a.seq) < std::tie(b.targetTick, b.senderId, b.seq);
			});

		for (const auto& exec : due)
		{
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
			wantsTicks = !pendingExec.empty() || (currentTick != 0 && isSyncOn() && !isAloneInMission());
		}
		auto game = syncedGames.find(getCurrentGame());
		auto wantedTickHook = wantsTicks && game != syncedGames.end() ? game->second.gameTickEventHook : nullptr;
		if (wantedTickHook == subscribedTickHook) { return; }

		gameTickCallback.reset();
		subscribedTickHook = wantedTickHook;
		if (!subscribedTickHook) { return; }
		gameTickCallback = subscribedTickHook->getGameTickEvent()->subscribe([this](uint32_t tick) { onGameTick(tick); });
	}

	void updateCurrentTick(uint32_t tick)
	{
		if (tick == currentTick) { return; }
		bool isBackwards = tick < currentTick;
		if (isBackwards && tick != 0 && currentTick - tick <= kTickReadJitter) { return; }

		if (isBackwards)                     { lastAppliedTick = 0; }
		if (isBackwards || currentTick == 0) { discardLateness(); }
		currentTick      = tick;
		lastTickChangeMs = realTimeMs();
	}

	void trackTick(uint32_t tick)
	{
		std::lock_guard<std::mutex> lock(stateMutex);
		updateCurrentTick(tick);
		if (tick == 0 || !isSyncOn())
		{
			for (auto& [peerId, player] : players) { player.onMissionEnded(); }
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
		updateGamertags();
		cancelUnansweredAsk();
		updateCoopState(tick);
		turnOffPauseAsClient();
		turnOffTogglesOnEntry();
		updateTickSubscription();
		updateStatus(tick);

		bool isAtMenu = mccStateHook->getCurrentMCCState().currentPlayState == PlayState::MainMenu;
		if (!isAtMenu) { atMenuSinceMs = 0; }
		if (isAtMenu && atMenuSinceMs == 0) { atMenuSinceMs = realTimeMs(); }
	}

	static void pumpHookFn(SafetyHookContext& ctx)
	{
		FeatureSyncImpl* self = instance;
		if (!self) { return; }
		try { self->onPumpTick(); }
		catch (HCMRuntimeException& ex) { PLOG_ERROR << "[Co-op sync] pump: " << ex.what(); }
		catch (std::exception& ex) { PLOG_ERROR << "[Co-op sync] pump: " << ex.what(); }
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
		commandLocks(getCommandLocks(*settings)),
		packetChannel(ptr)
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

		chatManagerGlobal = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatManagerGlobal));
		chatPumpFunction  = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(chatPumpFunction));
		haltMaxBudget     = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(haltMaxBudget) , GameState(GameState::Value::HaloReach));
		haltCountDecay    = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(haltCountDecay), GameState(GameState::Value::HaloReach));

		instance = this;
		pumpHook = ModuleMidHook::make(L"main", chatPumpFunction, (safetyhook::MidHookFn)&pumpHookFn, true);

		for (const auto& [name, setting] : syncedSettings) { setting.setIntercepted(true); }
		mccStateCallback = std::make_unique<ScopedCallback<eventpp::CallbackList<void(const MCCState&)>>>(mccStateHook->getMCCStateChangedEvent(), [this](const MCCState&) { turnOffTogglesOnEntry(); });
		networkThread = std::thread([this]() { runNetwork(); });
	}

	~FeatureSyncImpl()
	{
		isClosing = true; // the network thread tells the others and ends
		networkThread.join();
		if (prepareThread.joinable()) { prepareThread.join(); }
		mccStateCallback.reset();
		for (const auto& [name, setting] : syncedSettings) { setting.setIntercepted(false); }
		instance = nullptr;
		pumpHook->setWantsToBeAttached(false);
		Sleep(150); // let an in-flight hook finish before we unmap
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
			if (!isLoading || players.empty()) { return false; }
			showBlocked("mission loading");
			return true;
		}

		uint32_t leadTicks;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (!isPlayerListKnown)
			{
				showBlocked("player list not available yet");
				return true;
			}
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
			PendingExec exec{ tick + leadTicks, ownPeerId, nextCommandSeq++, command, true, realTimeMs() };
			if (isPaused)
			{
				exec.holdPauseUntilMs = exec.createdMs + getHoldPauseMs();
				setPauseLocked(true);
			}
			pendingExec.push_back(exec);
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
