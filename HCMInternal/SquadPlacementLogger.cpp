#include "pch.h"
#include "SquadPlacementLogger.h"
#include "PointerDataStore.h"
#include "MultilevelPointer.h"
#include "ModuleHook.h"
#include "SettingsStateAndEvents.h"
#include "RuntimeExceptionHandler.h"
#include "IMessagesGUI.h"
#include "DirPathContainer.h"
#include "GameTickEventHook.h"
#include "GameEngineFunctions.h"
#include "IMakeOrGetCheat.h"
#include "IGetMCCVersion.h"

constexpr const char* squadPlacementLogFileName = "SquadPlacements.csv";
constexpr const char* squadPlacementLogHeader   = "mcc_version,wall_time,tick,seed,rng,ai_ref,squad_index,squad_name";
constexpr const char* ghostTrialLogFileName     = "GhostTrials.csv";
constexpr const char* ghostTrialLogHeader       = "mcc_version,wall_time,trial,seed,rng_at_roll,reseeded,teleport_tick,spawner_tick,spawner_fired,ghost,placed_squads";

// Encoding of the ai reference handed to the engine's ai_place: type in the top 3 bits, squad index in the low 16
constexpr uint32_t aiReferenceTypeShift = 29;
constexpr uint32_t aiReferenceTypeSquad = 1;

// h100 area 030 entry from the Kizingo side. The set_030_040 zone switch box straddles the tv_bsp_030 edge (x = y - 20);
// the load zone point is inside the box but outside tv_bsp_030, the trigger point is fl_030_sp_07, well inside tv_bsp_030.
constexpr float loadZonePoint[3]     = { 61.37f, 78.74f, 6.2f };
constexpr float spawnTriggerPoint[3] = { 52.10f, 88.26f, 6.2f };
constexpr float teleportForward[3]   = { -0.7071f, 0.7071f, 0.0f };
constexpr float teleportUp[3]        = { 0.0f, 0.0f, 1.0f };

constexpr const char* ghostSquadName        = "sq_bsp_030_09";
constexpr const char* spawnerMarkerSquads[] = { "sq_bsp_030_03", "sq_bsp_030_06" };

// The Mombasa Streets start plays a cutscene behind cinematic_skip_start, which makes a cinematic skip save first and plays only
// while (not (game_reverted)). A player skip is the engine reverting to that save, so reverting it ourselves is the same skip.
// Reverting before that save exists lands at the level start instead, and how many ticks in it is made differs between builds,
// so the revert waits for the engine's own skip active flag and for the save to finish.
// The first squad placement after the restart marks gameplay start.
constexpr uint32_t cutsceneSkipReadyTicks   = 30;
constexpr uint32_t maxCutsceneSkipAttempts  = 3;
constexpr std::chrono::seconds cutsceneTimeout{ 60 };
constexpr uint32_t settleTicksAfterGameplay = 30;
constexpr uint32_t loadZoneWaitTicks        = 150;
constexpr uint32_t rollWaitTicks            = 90;
constexpr uint32_t maxPlausibleTick         = 10'000'000;
constexpr uint32_t maxRestartAttempts       = 3;
constexpr std::chrono::seconds restartTimeout{ 30 };

enum class GhostTrialStage { Idle, RequestRestart, AwaitRestart, SkipCutscene, AwaitSettle, AwaitLoadZone, AwaitRoll };

typedef uint32_t(__fastcall* EngineGenerateSeed)();
typedef void(__fastcall* EngineTeleportObject)(uint32_t objectDatum, const float* position, const float* forward, const float* up, uint8_t unknownTrue);

template<GameState::Value mGame>
class SquadPlacementLoggerImpl : public SquadPlacementLoggerImplUntemplated
{
private:
	static inline std::mutex mDestructionGuard{};
	static inline SquadPlacementLoggerImpl<mGame>* instance = nullptr;

	ScopedCallback<ToggleEvent> mLogToggleCallbackHandle;
	ScopedCallback<ToggleEvent> mTrialsToggleCallbackHandle;
	std::unique_ptr<ScopedCallback<GameTickEvent>> mGameTickCallbackHandle;

	std::weak_ptr<IMessagesGUI> messagesGUIWeak;
	std::weak_ptr<SettingsStateAndEvents> settingsWeak;
	std::weak_ptr<GameTickEventHook> gameTickEventHookWeak;
	std::weak_ptr<GameEngineFunctions> gameEngineFunctionsWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;

	std::shared_ptr<ModuleMidHook> squadPlacementHook;
	std::shared_ptr<MultilevelPointer> squadPlacementScenario;
	std::shared_ptr<MultilevelPointer> squadPlacementTagBase;
	std::shared_ptr<MultilevelPointer> squadPlacementTlsIndex;
	std::shared_ptr<MultilevelPointer> squadTrialTeleportFunction;
	std::shared_ptr<MultilevelPointer> seedGeneratorFunction;
	std::shared_ptr<MultilevelPointer> gameSavePendingFlag;
	std::shared_ptr<MultilevelPointer> tickCounter;
	int64_t scenarioSquadsOffset;
	int64_t squadStride;
	int64_t rngTlsSlot;
	int64_t gameGlobalsTlsSlot;
	int64_t gameGlobalsSeedOffset;
	int64_t playersTlsSlot;
	int64_t cinematicGlobalsTlsSlot;
	int64_t gameSaveStateTlsSlot;

	std::string mccVersion;
	std::string logFilePath;
	std::string trialLogFilePath;

	GhostTrialStage trialStage      = GhostTrialStage::Idle;
	uint32_t trialStageStartTick    = 0;
	uint32_t trialNumber            = 0;
	uint32_t trialGhostCount        = 0;
	uint32_t trialFiredCount        = 0;
	uint32_t trialRngAtRoll         = 0;
	uint32_t trialTeleportTick      = 0;
	uint32_t trialSpawnerTick       = 0;
	uint32_t skipReadyTicks         = 0;
	uint32_t skipAttempts           = 0;
	uint32_t placementsSinceRestart = 0;
	uint32_t restartAttempts        = 0;
	uint32_t lastImplausibleTick    = 0;
	std::chrono::steady_clock::time_point restartRequestedAt{};
	std::chrono::steady_clock::time_point cutsceneStartedAt{};
	bool trialReseeded              = false;
	bool trialCollecting            = false;
	std::vector<std::string> trialPlacedSquads;

	uintptr_t getTlsBlock()
	{
		uintptr_t tlsIndexAddress;
		if (!squadPlacementTlsIndex->resolve(&tlsIndexAddress))
		{
			return 0;
		}
		uintptr_t tlsArray = __readgsqword(0x58);
		auto* tlsBlockSlot = (uintptr_t*)(tlsArray + (uintptr_t)(*(uint32_t*)tlsIndexAddress) * 8);
		if (IsBadReadPtr(tlsBlockSlot, 8))
		{
			return 0;
		}
		return *tlsBlockSlot;
	}

	uint32_t* getRngState()
	{
		uintptr_t tlsBlock = getTlsBlock();
		if (!tlsBlock)
		{
			return nullptr;
		}
		auto* rngBlockSlot = (uint32_t**)(tlsBlock + rngTlsSlot);
		if (IsBadReadPtr(rngBlockSlot, 8) || IsBadReadPtr(*rngBlockSlot, 4))
		{
			return nullptr;
		}
		return *rngBlockSlot;
	}

	bool isCinematicSkipReady()
	{
		constexpr int64_t skipActiveOffset = 0x6;

		uintptr_t tlsBlock = getTlsBlock();
		uint8_t savePending;
		if (!tlsBlock || !gameSavePendingFlag->readData(&savePending))
		{
			return false;
		}
		auto* cinematicGlobalsSlot = (uintptr_t*)(tlsBlock + cinematicGlobalsTlsSlot);
		auto* gameSaveStateSlot    = (uint32_t**)(tlsBlock + gameSaveStateTlsSlot);
		if (IsBadReadPtr(cinematicGlobalsSlot, 8) || IsBadReadPtr((void*)*cinematicGlobalsSlot, skipActiveOffset + 1)
			|| IsBadReadPtr(gameSaveStateSlot, 8) || IsBadReadPtr(*gameSaveStateSlot, 4))
		{
			return false;
		}
		bool skipActive = *(uint8_t*)(*cinematicGlobalsSlot + skipActiveOffset) != 0;
		bool saving     = savePending != 0 || **gameSaveStateSlot != 0;
		return skipActive && !saving;
	}

	uint32_t readSeed()
	{
		uintptr_t tlsBlock = getTlsBlock();
		if (!tlsBlock)
		{
			return 0;
		}
		auto* gameGlobalsSlot = (uintptr_t*)(tlsBlock + gameGlobalsTlsSlot);
		if (IsBadReadPtr(gameGlobalsSlot, 8) || IsBadReadPtr((void*)(*gameGlobalsSlot + gameGlobalsSeedOffset), 4))
		{
			return 0;
		}
		return *(uint32_t*)(*gameGlobalsSlot + gameGlobalsSeedOffset);
	}

	// Restart Mission restarts from the live game options, so the seed written there is the one the restarted level loads with.
	// The engine's own generator (time ^ CRT rand ^ milliseconds) is what a fresh start from the main menu uses.
	void writeFreshSeed()
	{
		uintptr_t tlsBlock = getTlsBlock();
		uintptr_t generator;
		if (!tlsBlock || !seedGeneratorFunction->resolve(&generator))
		{
			throw HCMRuntimeException("could not resolve the seed generator or game globals");
		}
		auto* gameGlobalsSlot = (uintptr_t*)(tlsBlock + gameGlobalsTlsSlot);
		if (IsBadReadPtr(gameGlobalsSlot, 8) || IsBadWritePtr((void*)(*gameGlobalsSlot + gameGlobalsSeedOffset), 4))
		{
			throw HCMRuntimeException("game options seed is not writable");
		}
		*(uint32_t*)(*gameGlobalsSlot + gameGlobalsSeedOffset) = ((EngineGenerateSeed)generator)();
	}

	uint32_t readPlayerUnitDatum()
	{
		constexpr int64_t dataArrayElementSizeOffset = 0x24;
		constexpr int64_t dataArrayCountOffset       = 0x3C;
		constexpr int64_t dataArrayDataOffset        = 0x48;
		constexpr int64_t playerUnitDatumOffset      = 0x28;

		uintptr_t tlsBlock = getTlsBlock();
		if (!tlsBlock)
		{
			return UINT32_MAX;
		}
		auto* playersSlot = (uintptr_t*)(tlsBlock + playersTlsSlot);
		if (IsBadReadPtr(playersSlot, 8) || IsBadReadPtr((void*)*playersSlot, 0x50))
		{
			return UINT32_MAX;
		}
		uintptr_t players = *playersSlot;
		int32_t count     = *(int32_t*)(players + dataArrayCountOffset);
		int32_t stride    = *(int32_t*)(players + dataArrayElementSizeOffset);
		uintptr_t data    = *(uintptr_t*)(players + dataArrayDataOffset);
		for (int32_t i = 0; i < count; i++)
		{
			uintptr_t record = data + (uintptr_t)i * stride;
			if (IsBadReadPtr((void*)record, playerUnitDatumOffset + 4))
			{
				return UINT32_MAX;
			}
			if (*(uint16_t*)record != 0)
			{
				return *(uint32_t*)(record + playerUnitDatumOffset);
			}
		}
		return UINT32_MAX;
	}

	bool teleportPlayer(const float* position)
	{
		uint32_t unitDatum = readPlayerUnitDatum();
		uintptr_t teleportFunction;
		if (unitDatum == UINT32_MAX || !squadTrialTeleportFunction->resolve(&teleportFunction))
		{
			return false;
		}
		((EngineTeleportObject)teleportFunction)(unitDatum, position, teleportForward, teleportUp, 1);
		return true;
	}

	std::string readSquadName(uint32_t squadIndex)
	{
		uintptr_t scenario;
		uintptr_t tagBase;
		if (!squadPlacementScenario->readData(&scenario) || !squadPlacementTagBase->readData(&tagBase))
		{
			return "<unresolved>";
		}

		auto* squadsBlock = (const uint32_t*)(scenario + scenarioSquadsOffset);
		if (IsBadReadPtr(squadsBlock, 8))
		{
			return "<unresolved>";
		}

		uint32_t squadCount    = squadsBlock[0];
		uint32_t squadsAddress = squadsBlock[1];
		if (squadIndex >= squadCount)
		{
			return "<out of range>";
		}

		auto* name = (const char*)(tagBase + (uintptr_t)squadsAddress * 4 + (uintptr_t)squadIndex * squadStride);
		if (IsBadReadPtr(name, 32))
		{
			return "<unresolved>";
		}
		return std::string(name, strnlen(name, 32));
	}

	static std::string wallTime()
	{
		std::tm tm = {};
		const time_t t = std::time(nullptr);
		localtime_s(&tm, &t);
		std::ostringstream out;
		out << std::put_time(&tm, "%Y-%m-%d %H:%M:%S");
		return out.str();
	}

	void onSquadPlaced(uint32_t aiReference)
	{
		if ((aiReference >> aiReferenceTypeShift) != aiReferenceTypeSquad)
		{
			return;
		}
		uint32_t squadIndex   = aiReference & 0xFFFF;
		std::string squadName = readSquadName(squadIndex);

		uint32_t tick = 0;
		tickCounter->readData(&tick);

		placementsSinceRestart++;
		if (trialCollecting)
		{
			if (trialPlacedSquads.empty() && squadName == spawnerMarkerSquads[0])
			{
				trialSpawnerTick = tick;
			}
			trialPlacedSquads.push_back(squadName);
		}

		lockOrThrow(settingsWeak, settings);
		if (!settings->squadPlacementLogToggle->GetValue())
		{
			return;
		}

		uint32_t* rng = getRngState();

		std::ofstream file(logFilePath, std::ios::app);
		file << mccVersion << ','
			<< wallTime() << ','
			<< tick << ','
			<< std::format("0x{:08X},0x{:08X},0x{:08X}", readSeed(), rng ? *rng : 0, aiReference) << ','
			<< squadIndex << ','
			<< squadName << std::endl;
	}

	static void squadPlacementHookFunction(SafetyHookContext& ctx)
	{
		std::unique_lock<std::mutex> lock(mDestructionGuard);
		if (!instance)
		{
			return;
		}

		try
		{
			instance->onSquadPlaced((uint32_t)ctx.rcx);
		}
		catch (HCMRuntimeException ex)
		{
			instance->runtimeExceptions->handleMessage(ex);
		}
	}

	void setTrialStage(GhostTrialStage stage, uint32_t tick)
	{
		PLOG_INFO << "Ghost trial stage " << magic_enum::enum_name(trialStage) << " -> " << magic_enum::enum_name(stage) << " at tick " << tick;
		trialStage          = stage;
		trialStageStartTick = tick;
	}

	void finishTrial()
	{
		trialCollecting = false;
		trialNumber++;

		bool ghost = std::ranges::find(trialPlacedSquads, ghostSquadName) != trialPlacedSquads.end();
		bool fired = std::ranges::any_of(spawnerMarkerSquads, [this](const char* marker) { return std::ranges::find(trialPlacedSquads, marker) != trialPlacedSquads.end(); });
		trialGhostCount += ghost ? 1 : 0;
		trialFiredCount += fired ? 1 : 0;

		std::string placed;
		for (const auto& name : trialPlacedSquads)
		{
			placed += (placed.empty() ? "" : ";") + name;
		}

		std::ofstream file(trialLogFilePath, std::ios::app);
		file << mccVersion << ','
			<< wallTime() << ','
			<< trialNumber << ','
			<< std::format("0x{:08X},0x{:08X}", readSeed(), trialRngAtRoll) << ','
			<< trialReseeded << ','
			<< trialTeleportTick << ','
			<< trialSpawnerTick << ','
			<< fired << ','
			<< ghost << ','
			<< placed << std::endl;

		lockOrThrow(messagesGUIWeak, messagesGUI);
		messagesGUI->addMessage(std::format("Ghost trial {}: {} (ghost {}/{}, spawner fired {}/{})",
			trialNumber, !fired ? "spawner did not fire" : ghost ? "GHOST" : "no ghost", trialGhostCount, trialNumber, trialFiredCount, trialNumber));
	}

	// Restart is requested off the game thread: the engine handle's set_event may wait on the game thread we are running on
	void requestRestart()
	{
		lockOrThrow(gameEngineFunctionsWeak, gameEngineFunctions);
		std::thread([gameEngineFunctions]() { gameEngineFunctions->RestartLevel(); }).detach();
	}

	void requestCinematicSkip()
	{
		lockOrThrow(gameEngineFunctionsWeak, gameEngineFunctions);
		std::thread([gameEngineFunctions]() { gameEngineFunctions->RestartCheckpoint(); }).detach();
	}

	void onGameTick(uint32_t tick)
	{
		try
		{
			if (tick > maxPlausibleTick)
			{
				if (tick != lastImplausibleTick)
				{
					PLOG_INFO << std::format("Ghost trials ignoring implausible tick 0x{:08X}", tick);
					lastImplausibleTick = tick;
				}
				return;
			}

			lockOrThrow(settingsWeak, settings);
			uint32_t elapsed = tick - trialStageStartTick;

			switch (trialStage)
			{
			case GhostTrialStage::Idle:
				return;

			case GhostTrialStage::RequestRestart:
				if (restartAttempts >= maxRestartAttempts)
				{
					throw HCMRuntimeException("the mission did not restart");
				}
				restartAttempts++;
				restartRequestedAt = std::chrono::steady_clock::now();
				trialReseeded      =settings->squadPlacementTrialsReseed->GetValue();
				if (trialReseeded)
				{
					writeFreshSeed();
				}
				requestRestart();
				setTrialStage(GhostTrialStage::AwaitRestart, tick);
				return;

			case GhostTrialStage::AwaitRestart:
				if (tick < trialStageStartTick)
				{
					restartAttempts        = 0;
					placementsSinceRestart = 0;
					skipReadyTicks         = 0;
					skipAttempts           = 0;
					cutsceneStartedAt      = std::chrono::steady_clock::now();
					setTrialStage(GhostTrialStage::SkipCutscene, tick);
				}
				else if (std::chrono::steady_clock::now() - restartRequestedAt > restartTimeout)
				{
					setTrialStage(GhostTrialStage::RequestRestart, tick);
				}
				return;

			case GhostTrialStage::SkipCutscene:
				if (placementsSinceRestart > 0)
				{
					setTrialStage(GhostTrialStage::AwaitSettle, tick);
				}
				else if (std::chrono::steady_clock::now() - cutsceneStartedAt > cutsceneTimeout)
				{
					throw HCMRuntimeException("gameplay did not start after the restart");
				}
				else if (!isCinematicSkipReady())
				{
					skipReadyTicks = 0;
				}
				else if (++skipReadyTicks >= cutsceneSkipReadyTicks)
				{
					if (skipAttempts >= maxCutsceneSkipAttempts)
					{
						throw HCMRuntimeException("the cutscene skip did not take effect");
					}
					skipAttempts++;
					skipReadyTicks = 0;
					PLOG_INFO << "Ghost trials skipping cutscene at tick " << tick << ", attempt " << skipAttempts;
					requestCinematicSkip();
				}
				return;

			case GhostTrialStage::AwaitSettle:
				if (elapsed >= settleTicksAfterGameplay && teleportPlayer(loadZonePoint))
				{
					setTrialStage(GhostTrialStage::AwaitLoadZone, tick);
				}
				return;

			case GhostTrialStage::AwaitLoadZone:
				if (elapsed < loadZoneWaitTicks)
				{
					return;
				}
				{
					uint32_t* rng  = getRngState();
					trialRngAtRoll = rng ? *rng : 0;
				}
				trialPlacedSquads.clear();
				trialTeleportTick = tick;
				trialSpawnerTick  = 0;
				trialCollecting   = true;
				if (!teleportPlayer(spawnTriggerPoint))
				{
					throw HCMRuntimeException("could not resolve the player to teleport");
				}
				setTrialStage(GhostTrialStage::AwaitRoll, tick);
				return;

			case GhostTrialStage::AwaitRoll:
				if (elapsed < rollWaitTicks)
				{
					return;
				}
				finishTrial();
				setTrialStage(GhostTrialStage::RequestRestart, tick);
				return;
			}
		}
		catch (HCMRuntimeException ex)
		{
			ex.prepend("Ghost trials stopped: ");
			runtimeExceptions->handleMessage(ex);
			trialStage      = GhostTrialStage::Idle;
			trialCollecting = false;
		}
	}

	void updateHookAttachment()
	{
		lockOrThrow(settingsWeak, settings);
		squadPlacementHook->setWantsToBeAttached(settings->squadPlacementLogToggle->GetValue() || settings->squadPlacementTrialsToggle->GetValue());
	}

	void onLogToggleChange(bool& newValue)
	{
		try
		{
			updateHookAttachment();
			if (newValue)
			{
				lockOrThrow(messagesGUIWeak, messagesGUI);
				messagesGUI->addMessage(std::format("Logging squad placements to {}", logFilePath));
			}
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
	}

	void onTrialsToggleChange(bool& newValue)
	{
		try
		{
			updateHookAttachment();
			lockOrThrow(messagesGUIWeak, messagesGUI);
			if (newValue)
			{
				lockOrThrow(gameTickEventHookWeak, gameTickEventHook);
				trialNumber     = 0;
				trialGhostCount = 0;
				trialFiredCount = 0;
				restartAttempts = 0;
				setTrialStage(GhostTrialStage::RequestRestart, 0);
				mGameTickCallbackHandle = gameTickEventHook->getGameTickEvent()->subscribe([this](uint32_t tick) { onGameTick(tick); });
				messagesGUI->addMessage(std::format("Running ghost trials, results in {}", trialLogFilePath));
			}
			else
			{
				mGameTickCallbackHandle.reset();
				trialStage      = GhostTrialStage::Idle;
				trialCollecting = false;
				messagesGUI->addMessage(std::format("Ghost trials stopped after {} trials ({} ghosts)", trialNumber, trialGhostCount));
			}
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
	}

	static void ensureLogFile(const std::string& path, const char* header)
	{
		if (!fileExists(path))
		{
			std::ofstream file(path);
			file << header << std::endl;
		}
	}

public:
	SquadPlacementLoggerImpl(GameState game, IDIContainer& dicon)
		: mLogToggleCallbackHandle(dicon.Resolve<SettingsStateAndEvents>().lock()->squadPlacementLogToggle->valueChangedEvent, [this](bool& n) { onLogToggleChange(n); }),
		mTrialsToggleCallbackHandle(dicon.Resolve<SettingsStateAndEvents>().lock()->squadPlacementTrialsToggle->valueChangedEvent, [this](bool& n) { onTrialsToggleChange(n); }),
		messagesGUIWeak(dicon.Resolve<IMessagesGUI>()),
		settingsWeak(dicon.Resolve<SettingsStateAndEvents>()),
		gameTickEventHookWeak(resolveDependentCheat(GameTickEventHook)),
		gameEngineFunctionsWeak(resolveDependentCheat(GameEngineFunctions)),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>())
	{
		auto ptr = dicon.Resolve<PointerDataStore>().lock();
		auto squadPlacementFunction = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(squadPlacementFunction), mGame);
		squadPlacementScenario      = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(squadPlacementScenario), mGame);
		squadPlacementTagBase       = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(squadPlacementTagBase), mGame);
		squadPlacementTlsIndex      = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(squadPlacementTlsIndex), mGame);
		squadTrialTeleportFunction  = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(squadTrialTeleportFunction), mGame);
		seedGeneratorFunction       = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(seedGeneratorFunction), mGame);
		tickCounter                 = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(tickCounter), mGame);
		scenarioSquadsOffset        = *ptr->getData<std::shared_ptr<int64_t>>(nameof(scenarioSquadsOffset), mGame);
		squadStride                 = *ptr->getData<std::shared_ptr<int64_t>>(nameof(squadStride), mGame);
		rngTlsSlot                  = *ptr->getData<std::shared_ptr<int64_t>>(nameof(rngTlsSlot), mGame);
		gameGlobalsTlsSlot          = *ptr->getData<std::shared_ptr<int64_t>>(nameof(gameGlobalsTlsSlot), mGame);
		gameGlobalsSeedOffset       = *ptr->getData<std::shared_ptr<int64_t>>(nameof(gameGlobalsSeedOffset), mGame);
		playersTlsSlot              = *ptr->getData<std::shared_ptr<int64_t>>(nameof(playersTlsSlot), mGame);
		gameSavePendingFlag         = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(gameSavePendingFlag), mGame);
		cinematicGlobalsTlsSlot     = *ptr->getData<std::shared_ptr<int64_t>>(nameof(cinematicGlobalsTlsSlot), mGame);
		gameSaveStateTlsSlot        = *ptr->getData<std::shared_ptr<int64_t>>(nameof(gameSaveStateTlsSlot), mGame);

		mccVersion        = std::string(dicon.Resolve<IGetMCCVersion>().lock()->getMCCVersionAsString());
		auto logDirectory = dicon.Resolve<DirPathContainer>().lock()->dirPath + "Logs\\";
		logFilePath       = logDirectory + squadPlacementLogFileName;
		trialLogFilePath  = logDirectory + ghostTrialLogFileName;
		ensureLogFile(logFilePath, squadPlacementLogHeader);
		ensureLogFile(trialLogFilePath, ghostTrialLogHeader);

		squadPlacementHook = ModuleMidHook::make(GameState(mGame).toModuleName(), squadPlacementFunction, squadPlacementHookFunction);
		instance = this;
	}

	~SquadPlacementLoggerImpl()
	{
		std::unique_lock<std::mutex> lock(mDestructionGuard);
		instance = nullptr;
	}
};

SquadPlacementLogger::SquadPlacementLogger(GameState gameImpl, IDIContainer& dicon)
{
	switch (gameImpl)
	{
	case GameState::Value::Halo3ODST:
		pimpl = std::make_unique<SquadPlacementLoggerImpl<GameState::Value::Halo3ODST>>(gameImpl, dicon);
		break;
	default:
		throw HCMInitException("not impl yet");
	}
}

SquadPlacementLogger::~SquadPlacementLogger()
{
	PLOG_VERBOSE << "~" << getName();
}
