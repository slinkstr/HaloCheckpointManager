#include "pch.h"
#include "GameTickEventHook.h"
#include "ModuleHook.h"
#include "PointerDataStore.h"
#include "RuntimeExceptionHandler.h"
/**/#include "ModuleCache.h"

template <GameState::Value gameT>
class GameTickEventHookTemplated : public GameTickEventHook::GameTickEventHookImpl
{
private:
	GameState mGame;

	static inline std::atomic_bool gameTickHookRunningMutex = false;
	static inline GameTickEventHookTemplated<gameT>* instance = nullptr;

	std::shared_ptr<ObservedEvent<GameTickEvent>> gameTickEvent;
	std::unique_ptr<ScopedCallback<ActionEvent>> gameTickEventCallbackListChanged;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;


	std::unique_ptr<ModuleMidHook> tickIncrementHook;
	std::shared_ptr<MultilevelPointer> tickCounter;

/**/static constexpr DWORD debugArmRngWatchCode    = 0xE0DB0001;
/**/static constexpr int   debugRngWatchWriteLimit = 1500;
/**/static inline std::unique_ptr<ModuleMidHook> debugSeedSetHook;
/**/static inline PVOID     debugRngWatchVeh       = nullptr;
/**/static inline uintptr_t debugRngStateAddress   = 0;
/**/static inline uintptr_t debugModuleBase        = 0;
/**/static inline uintptr_t debugTickCounterAddress = 0;
/**/static inline uintptr_t debugLastWriteSite     = 0;
/**/static inline int       debugRngWriteCount     = 0;
/**/static inline bool      debugRngWatchArmed     = false;
/**/static inline uint32_t  debugLastRngValue      = 0;
/**/
/**/static std::string debugReadTickCounter()
/**/{
/**/	if (!debugTickCounterAddress || IsBadReadPtr((void*)debugTickCounterAddress, 4)) { return "?"; }
/**/	return std::to_string(*reinterpret_cast<uint32_t*>(debugTickCounterAddress));
/**/}
/**/
/**/static void debugCacheTickCounterAddress()
/**/{
/**/	uintptr_t resolved = 0;
/**/	if (instance && instance->tickCounter->resolve(&resolved)) { debugTickCounterAddress = resolved; }
/**/}
/**/
/**/static std::string debugFormatAddress(uintptr_t address)
/**/{
/**/	if (address >= debugModuleBase && address < debugModuleBase + 0x10000000) { return std::format("odst+0x{:X}", address - debugModuleBase); }
/**/	return std::format("0x{:X}", address);
/**/}
/**/
/**/static std::string debugUnwindCallers(const CONTEXT* faultContext)
/**/{
/**/	CONTEXT unwindContext = *faultContext;
/**/	std::string callers;
/**/	for (int frame = 0; frame < 6; frame++)
/**/	{
/**/		DWORD64 imageBase = 0;
/**/		auto functionEntry = RtlLookupFunctionEntry(unwindContext.Rip, &imageBase, nullptr);
/**/		if (!functionEntry) { break; }
/**/		PVOID handlerData = nullptr;
/**/		DWORD64 establisherFrame = 0;
/**/		RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, unwindContext.Rip, functionEntry, &unwindContext, &handlerData, &establisherFrame, nullptr);
/**/		if (!unwindContext.Rip) { break; }
/**/		callers += " <- " + debugFormatAddress(unwindContext.Rip);
/**/	}
/**/	return callers;
/**/}
/**/
/**/static LONG CALLBACK debugRngWatchHandler(PEXCEPTION_POINTERS exceptionPointers)
/**/{
/**/	auto record  = exceptionPointers->ExceptionRecord;
/**/	auto context = exceptionPointers->ContextRecord;
/**/	if (record->ExceptionCode == debugArmRngWatchCode)
/**/	{
/**/		context->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
/**/		context->Dr0 = debugRngStateAddress;
/**/		context->Dr7 = (context->Dr7 & ~0xF0003ull) | 1ull | (1ull << 16) | (3ull << 18);
/**/		return EXCEPTION_CONTINUE_EXECUTION;
/**/	}
/**/	if (record->ExceptionCode != EXCEPTION_SINGLE_STEP || (context->Dr6 & 1) == 0 || context->Dr0 != debugRngStateAddress) { return EXCEPTION_CONTINUE_SEARCH; }
/**/	context->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
/**/	context->Dr6 = 0;
/**/	const uint32_t value          = *reinterpret_cast<uint32_t*>(debugRngStateAddress);
/**/	const uint32_t expectedValue  = debugLastRngValue * 0x19660Du + 0x3C6EF35Fu;
/**/	debugLastRngValue = value;
/**/	if (value != expectedValue)
/**/	{
/**/		debugRngWriteCount = 0;
/**/		debugLastWriteSite = context->Rip;
/**/		debugRngWatchArmed = true;
/**/		PLOG_INFO << std::format("DEBUG-RNGWRITE state replaced counter {} value 0x{:08X} (LCG successor 0x{:08X}) after {}{}", debugReadTickCounter(), value, expectedValue, debugFormatAddress(context->Rip), debugUnwindCallers(context));
/**/		return EXCEPTION_CONTINUE_EXECUTION;
/**/	}
/**/	if (!debugRngWatchArmed) { return EXCEPTION_CONTINUE_EXECUTION; }
/**/	debugRngWriteCount++;
/**/	const bool siteChanged = context->Rip != debugLastWriteSite;
/**/	debugLastWriteSite = context->Rip;
/**/	PLOG_INFO << std::format("DEBUG-RNGWRITE #{} counter {} value 0x{:08X} after {}{}", debugRngWriteCount, debugReadTickCounter(), value, debugFormatAddress(context->Rip), siteChanged ? debugUnwindCallers(context) : std::string());
/**/	if (debugRngWriteCount >= debugRngWatchWriteLimit)
/**/	{
/**/		debugRngWatchArmed = false;
/**/		PLOG_INFO << "DEBUG-RNGWRITE logging window closed after " << debugRngWriteCount << " writes, watch stays armed for the next state replacement";
/**/	}
/**/	return EXCEPTION_CONTINUE_EXECUTION;
/**/}
/**/
/**/static inline std::unique_ptr<ModuleMidHook> debugStirHook;
/**/
/**/static void debugStirHookFunction(SafetyHookContext& ctx)
/**/{
/**/	if (!debugRngWatchArmed) { return; }
/**/	const uintptr_t update     = ctx.rcx;
/**/	const uint32_t  playerMask = *reinterpret_cast<uint32_t*>(update + 0x8);
/**/	std::string players;
/**/	for (int slot = 0; slot < 16; slot++)
/**/	{
/**/		if ((playerMask & (1u << slot)) == 0) { continue; }
/**/		const float yaw   = *reinterpret_cast<float*>(update + 0x20 + 0x240 * slot);
/**/		const float pitch = *reinterpret_cast<float*>(update + 0x24 + 0x240 * slot);
/**/		const int   draws = (yaw > 0.0f ? 4 : 8) | (pitch > 0.0f ? 1 : (pitch < 0.0f ? 2 : 0));
/**/		players += std::format(" slot {} yaw {:.9g} (0x{:08X}) pitch {:.9g} draws {}", slot, yaw, std::bit_cast<uint32_t>(yaw), pitch, draws);
/**/	}
/**/	PLOG_INFO << std::format("DEBUG-RNGWRITE stir counter {} after write #{} mask 0x{:X}{}", debugReadTickCounter(), debugRngWriteCount, playerMask, players);
/**/}
/**/
/**/static void debugSeedSetHookFunction(SafetyHookContext& ctx)
/**/{
/**/	debugModuleBase      = (uintptr_t)ModuleCache::getModuleHandle(L"halo3odst.dll").value_or(nullptr);
/**/	debugRngStateAddress = ctx.rcx;
/**/	debugRngWriteCount   = 0;
/**/	debugLastWriteSite   = 0;
/**/	debugRngWatchArmed   = true;
/**/	debugCacheTickCounterAddress();
/**/	PLOG_INFO << std::format("DEBUG-RNGWRITE seed set to 0x{:08X} at state 0x{:X} on thread {}, counter {}, arming watch", (uint32_t)ctx.rax, ctx.rcx, GetCurrentThreadId(), debugReadTickCounter());
/**/	RaiseException(debugArmRngWatchCode, 0, 0, nullptr);
/**/}


	void onGameTickEventCallbackListChanged()
	{
		PLOG_DEBUG << "eeeeeettt";
		tickIncrementHook->setWantsToBeAttached(gameTickEvent->isEventSubscribed());
	}

	static void tickIncrementHookFunction(SafetyHookContext& ctx)
	{
		static int errorCount = 0;
		if (!instance) { PLOG_ERROR << "null GameTickEventHookTemplated instance"; return; }
		ScopedAtomicBool lock(gameTickHookRunningMutex);
/**/	if constexpr (gameT == GameState::Value::Halo3ODST)
/**/	{
/**/		debugCacheTickCounterAddress();
/**/		if (debugRngWatchArmed) { PLOG_INFO << std::format("DEBUG-RNGWRITE tick hook fired, counter {}, after write #{}", debugReadTickCounter(), debugRngWriteCount); }
/**/	}
		try
		{
			instance->gameTickEvent->fireEvent(instance->getCurrentGameTick());
			errorCount = 0;
		}
		catch (HCMRuntimeException ex)
		{
			errorCount++;
			PLOG_ERROR << "Error in game tick hook. This is only a problem if it happens repeatedly. Error details: " << ex.what();
			if (errorCount == 10)
			{
				ex.append("10x\n");
				instance->runtimeExceptions->handleMessage(ex);
			}
		}

	}

public:
	GameTickEventHookTemplated(GameState game, IDIContainer& dicon) 
		: 
		mGame(game),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>().lock()),
		gameTickEvent(std::make_shared<ObservedEvent<GameTickEvent>>([this]() {onGameTickEventCallbackListChanged(); }))
	{
		if (instance) throw HCMInitException("Cannot have more than one GameTickEventHookTemplated per game");
		auto ptr = dicon.Resolve<PointerDataStore>().lock();
		auto tickIncrementFunction = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(tickIncrementFunction), game);
		tickCounter = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(tickCounter), game);
		tickIncrementHook = ModuleMidHook::make(game.toModuleName(), tickIncrementFunction, tickIncrementHookFunction);
/**/	if constexpr (gameT == GameState::Value::Halo3ODST)
/**/	{
/**/		debugRngWatchVeh = AddVectoredExceptionHandler(1, debugRngWatchHandler);
/**/		debugSeedSetHook = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0x109AD1 }), debugSeedSetHookFunction, true);
/**/		debugStirHook    = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0x10CAA4 }), debugStirHookFunction, true);
/**/	}


		instance = this;
	}

	std::shared_ptr<ObservedEvent<GameTickEvent>> getGameTickEvent()
	{
		return gameTickEvent;
	}

	virtual uint32_t getCurrentGameTick() override
	{
			uint32_t out;
			if (!tickCounter->readData(&out)) throw HCMRuntimeException(std::format("Could not resolve tickcounter: {}", MultilevelPointer::GetLastError()));
			return out;
	}

	~GameTickEventHookTemplated()
	{
		PLOG_DEBUG << "~GameTickEventHookTemplated";
		if (gameTickHookRunningMutex)
		{
			PLOG_INFO << "Waiting for gameTickHook to finish execution";
			gameTickHookRunningMutex.wait(true);
		}

		tickIncrementHook.reset();
/**/	if constexpr (gameT == GameState::Value::Halo3ODST)
/**/	{
/**/		debugSeedSetHook.reset();
/**/		debugStirHook.reset();
/**/		if (debugRngWatchVeh) { RemoveVectoredExceptionHandler(debugRngWatchVeh); }
/**/	}

		instance = nullptr;
	}
};


GameTickEventHook::GameTickEventHook(GameState game, IDIContainer& dicon)
{
	std::lock_guard<std::mutex> lock(constructionMutex);
	if (pimpl) return;

	switch (game)
	{
	case GameState::Value::Halo1: pimpl = std::make_unique<GameTickEventHookTemplated<GameState::Value::Halo1>>(game, dicon); break;
	case GameState::Value::Halo2: pimpl = std::make_unique<GameTickEventHookTemplated<GameState::Value::Halo2>>(game, dicon); break;
	case GameState::Value::Halo3: pimpl = std::make_unique<GameTickEventHookTemplated<GameState::Value::Halo3>>(game, dicon); break;
	case GameState::Value::Halo3ODST: pimpl = std::make_unique<GameTickEventHookTemplated<GameState::Value::Halo3ODST>>(game, dicon); break;
	case GameState::Value::HaloReach: pimpl = std::make_unique<GameTickEventHookTemplated<GameState::Value::HaloReach>>(game, dicon); break;
	case GameState::Value::Halo4: pimpl = std::make_unique<GameTickEventHookTemplated<GameState::Value::Halo4>>(game, dicon); break;
	}

}

GameTickEventHook::~GameTickEventHook()
{
	PLOG_DEBUG << "~" << getName();
}

std::shared_ptr<ObservedEvent<GameTickEvent>> GameTickEventHook::getGameTickEvent() { return pimpl->getGameTickEvent();  }

uint32_t GameTickEventHook::getCurrentGameTick() { return pimpl->getCurrentGameTick(); }