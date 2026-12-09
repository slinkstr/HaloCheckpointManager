#include "pch.h"
#include "GameTickEventHook.h"
#include "ModuleHook.h"
#include "PointerDataStore.h"
#include "RuntimeExceptionHandler.h"
/**/#include "ModuleCache.h"
/**/#include <tlhelp32.h>
/**/#include "imgui.h"
/**/#include "GetTagName.h"
/**/#include "IMakeOrGetCheat.h"
/**/#include "ControlDefs.h"
/**/#include "ScopedCallback.h"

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
/**/static inline std::string debugModuleLabel     = "odst";
/**/static inline bool      debugAlwaysUnwind      = false;
/**/static inline DWORD     debugWatchThreadId     = 0;
/**/static constexpr uintptr_t debugCeRngStateOffset = 0x2EA74F8;
/**/static constexpr std::array<std::pair<uint32_t, uint32_t>, 3> debugCeTickWindows {{ { 55, 100 }, { 212, 230 }, { 244, 256 } }};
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
/**/	if (address >= debugModuleBase && address < debugModuleBase + 0x10000000) { return std::format("{}+0x{:X}", debugModuleLabel, address - debugModuleBase); }
/**/	return std::format("0x{:X}", address);
/**/}
/**/
/**/static std::string debugUnwindCallers(const CONTEXT* faultContext)
/**/{
/**/	CONTEXT unwindContext = *faultContext;
/**/	std::string callers;
/**/	for (int frame = 0; frame < (debugAlwaysUnwind ? 8 : 6); frame++)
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
/**/static inline uintptr_t debugFlagWatchAddress = 0;
/**/static inline uint16_t  debugFlagWatchLastValue = 0;
/**/static constexpr uint32_t debugCePlayerObjectIndex = 0x38E;
/**/
/**/static void debugApplyFlagWatch(CONTEXT& context)
/**/{
/**/	if (!debugFlagWatchAddress) { return; }
/**/	context.Dr1 = debugFlagWatchAddress;
/**/	context.Dr7 = (context.Dr7 & ~0xF0000Cull) | (1ull << 2) | (1ull << 20) | (1ull << 22);
/**/}
/**/
/**/static LONG CALLBACK debugRngWatchHandler(PEXCEPTION_POINTERS exceptionPointers)
/**/{
/**/	auto record  = exceptionPointers->ExceptionRecord;
/**/	auto context = exceptionPointers->ContextRecord;
/**/	if (record->ExceptionCode == EXCEPTION_SINGLE_STEP && (context->Dr6 & 2) != 0 && debugFlagWatchAddress && context->Dr1 == debugFlagWatchAddress)
/**/	{
/**/		context->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
/**/		context->Dr6 &= ~2ull;
/**/		const uint16_t value = *reinterpret_cast<uint16_t*>(debugFlagWatchAddress);
/**/		if (value != debugFlagWatchLastValue)
/**/		{
/**/			PLOG_INFO << std::format("DEBUG-RNGFLAG counter {} player header flags 0x{:04X} -> 0x{:04X} after {}{} | current {}", debugReadTickCounter(), debugFlagWatchLastValue, value, debugFormatAddress(context->Rip), debugUnwindCallers(context), debugCeDescribeObject(debugCeCurrentObjectHandle));
/**/			debugFlagWatchLastValue = value;
/**/		}
/**/		if ((context->Dr6 & 1) == 0) { return EXCEPTION_CONTINUE_EXECUTION; }
/**/	}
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
/**/	PLOG_INFO << std::format("DEBUG-RNGWRITE #{} thread {} counter {} value 0x{:08X} after {}{}{}", debugRngWriteCount, GetCurrentThreadId(), debugReadTickCounter(), value, debugFormatAddress(context->Rip), (siteChanged || debugAlwaysUnwind) ? debugUnwindCallers(context) : std::string(), debugAlwaysUnwind ? " | " + debugCeDescribeObject(debugCeCurrentObjectHandle) : std::string());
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
/**/
/**/static void debugArmWatchOnOtherThreads()
/**/{
/**/	HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
/**/	if (snapshot == INVALID_HANDLE_VALUE) { return; }
/**/	THREADENTRY32 entry { .dwSize = sizeof(THREADENTRY32) };
/**/	int armedCount = 0;
/**/	for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
/**/	{
/**/		if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId()) { continue; }
/**/		HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
/**/		if (!thread) { continue; }
/**/		if (SuspendThread(thread) != (DWORD)-1)
/**/		{
/**/			CONTEXT context { .ContextFlags = CONTEXT_DEBUG_REGISTERS };
/**/			if (GetThreadContext(thread, &context))
/**/			{
/**/				context.Dr0 = debugRngStateAddress;
/**/				context.Dr7 = (context.Dr7 & ~0xF0003ull) | 1ull | (1ull << 16) | (3ull << 18);
/**/				if (SetThreadContext(thread, &context)) { armedCount++; }
/**/			}
/**/			ResumeThread(thread);
/**/		}
/**/		CloseHandle(thread);
/**/	}
/**/	CloseHandle(snapshot);
/**/	PLOG_INFO << "DEBUG-RNGWRITE CE armed watch on " << armedCount << " other threads";
/**/}
/**/
/**/static constexpr uintptr_t debugCeObjectHeaderArrayOffset = 0x1C42248;
/**/static constexpr uintptr_t debugCeObjectPoolOffset        = 0x2D9CDF8;
/**/static inline uint32_t  debugCeCurrentObjectHandle = 0xFFFFFFFF;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeObjectTypeUpdateHook;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeObjectActivateHook;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeObjectDeactivateHook;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeObjectDisconnectHook;
/**/
/**/static std::string debugCeDescribeObject(uint32_t handle)
/**/{
/**/	if (!debugModuleBase || handle == 0xFFFFFFFF) { return std::format("obj 0x{:08X}", handle); }
/**/	const uintptr_t headerArray = *reinterpret_cast<uintptr_t*>(debugModuleBase + debugCeObjectHeaderArrayOffset);
/**/	const uintptr_t pool        = *reinterpret_cast<uintptr_t*>(debugModuleBase + debugCeObjectPoolOffset);
/**/	if (!headerArray || !pool || IsBadReadPtr((void*)(headerArray + 0x34), 4)) { return std::format("obj 0x{:08X}", handle); }
/**/	const uintptr_t header = headerArray + *reinterpret_cast<int32_t*>(headerArray + 0x34) + (handle & 0xFFFF) * 0xC;
/**/	if (IsBadReadPtr((void*)header, 0xC)) { return std::format("obj 0x{:08X} bad header", handle); }
/**/	const uint8_t  headerFlags = *reinterpret_cast<uint8_t*>(header + 2);
/**/	const int32_t  dataOffset  = *reinterpret_cast<int32_t*>(header + 8);
/**/	const uintptr_t object     = pool + 0x34 + dataOffset;
/**/	if (dataOffset == -1 || IsBadReadPtr((void*)object, 0xE0)) { return std::format("obj 0x{:08X} hflags 0x{:02X} no data", handle, headerFlags); }
/**/	return std::format("obj 0x{:08X} hflags 0x{:02X} tag 0x{:08X} type {} parent 0x{:08X} pos ({:.2f},{:.2f},{:.2f})", handle, headerFlags, *reinterpret_cast<uint32_t*>(object), *reinterpret_cast<int16_t*>(object + 0x70), *reinterpret_cast<uint32_t*>(object + 0xD8), *reinterpret_cast<float*>(object + 0x5C), *reinterpret_cast<float*>(object + 0x60), *reinterpret_cast<float*>(object + 0x64));
/**/}
/**/
/**/static void debugCeLogObjectEvent(const char* eventName, uint32_t handle)
/**/{
/**/	if (!debugTickCounterAddress || IsBadReadPtr((void*)debugTickCounterAddress, 4)) { return; }
/**/	if (*reinterpret_cast<uint32_t*>(debugTickCounterAddress) > 260) { return; }
/**/	PLOG_INFO << std::format("DEBUG-RNGOBJ {} counter {} {}", eventName, debugReadTickCounter(), debugCeDescribeObject(handle));
/**/}
/**/
/**/static inline std::unique_ptr<ModuleMidHook> debugCeObjectUpdateHook;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeUnitAnimationStateHook;
/**/
/**/static uintptr_t debugCeObjectAddress(uint32_t handle)
/**/{
/**/	if (!debugModuleBase || handle == 0xFFFFFFFF) { return 0; }
/**/	const uintptr_t headerArray = *reinterpret_cast<uintptr_t*>(debugModuleBase + debugCeObjectHeaderArrayOffset);
/**/	const uintptr_t pool        = *reinterpret_cast<uintptr_t*>(debugModuleBase + debugCeObjectPoolOffset);
/**/	if (!headerArray || !pool || IsBadReadPtr((void*)(headerArray + 0x34), 4)) { return 0; }
/**/	const uintptr_t header = headerArray + *reinterpret_cast<int32_t*>(headerArray + 0x34) + (handle & 0xFFFF) * 0xC;
/**/	if (IsBadReadPtr((void*)header, 0xC) || *reinterpret_cast<int32_t*>(header + 8) == -1) { return 0; }
/**/	const uintptr_t object = pool + 0x34 + *reinterpret_cast<int32_t*>(header + 8);
/**/	return IsBadReadPtr((void*)object, 0x300) ? 0 : object;
/**/}
/**/
/**/static std::string debugHexBytes(uintptr_t address, size_t count)
/**/{
/**/	std::string out;
/**/	for (size_t i = 0; i < count; i++) { out += std::format("{:02X}", *reinterpret_cast<uint8_t*>(address + i)); if (i % 4 == 3 && i + 1 < count) { out += ' '; } }
/**/	return out;
/**/}
/**/
/**/static bool debugCeInBoardingWindow()
/**/{
/**/	if (!debugTickCounterAddress || IsBadReadPtr((void*)debugTickCounterAddress, 4)) { return false; }
/**/	const uint32_t counter = *reinterpret_cast<uint32_t*>(debugTickCounterAddress);
/**/	return counter >= 55 && counter <= 100;
/**/}
/**/
/**/static void debugCeObjectUpdateHookFunction(SafetyHookContext& ctx)
/**/{
/**/	if (!debugCeInBoardingWindow()) { return; }
/**/	const uint32_t  handle = (uint32_t)ctx.rcx;
/**/	const uintptr_t object = debugCeObjectAddress(handle);
/**/	if (!object) { return; }
/**/	const int16_t type = *reinterpret_cast<int16_t*>(object + 0x70);
/**/	if (type != 0 && type != 1) { return; }
/**/	PLOG_INFO << std::format("DEBUG-RNGOBJ update counter {} {} obj+80 [{}] anim+C0 [{}] unit+280 [{}]", debugReadTickCounter(), debugCeDescribeObject(handle), debugHexBytes(object + 0x80, 0x20), debugHexBytes(object + 0xC0, 0x20), debugHexBytes(object + 0x280, 0x10));
/**/}
/**/
/**/static void debugCeUnitAnimationStateHookFunction(SafetyHookContext& ctx)
/**/{
/**/	if (!debugCeInBoardingWindow()) { return; }
/**/	const uint32_t  handle = (uint32_t)ctx.rcx;
/**/	const uintptr_t object = debugCeObjectAddress(handle);
/**/	if (!object) { return; }
/**/	PLOG_INFO << std::format("DEBUG-RNGOBJ animstate counter {} state {} {} obj+80 [{}] anim+C0 [{}] unit+280 [{}] after {}", debugReadTickCounter(), (int16_t)ctx.rdx, debugCeDescribeObject(handle), debugHexBytes(object + 0x80, 0x20), debugHexBytes(object + 0xC0, 0x20), debugHexBytes(object + 0x280, 0x10), debugFormatAddress(*reinterpret_cast<uintptr_t*>(ctx.rsp)));
/**/}
/**/
/**/static inline std::unique_ptr<ModuleMidHook> debugCeDatumNewHook;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeDatumNewAtIndexHook;
/**/static inline std::unique_ptr<ModuleMidHook> debugCeDatumDeleteHook;
/**/static inline uint64_t  debugCeLastTickHookTime  = 0;
/**/static inline uint32_t  debugCeLastSlotCounter   = 0xFFFFFFFF;
/**/static inline std::vector<int16_t> debugCeSlotShadow;
/**/static constexpr uint32_t debugCeSlotLogLastCounter = 70;
/**/
/**/static uintptr_t debugCeObjectArray()
/**/{
/**/	if (!debugModuleBase) { return 0; }
/**/	return *reinterpret_cast<uintptr_t*>(debugModuleBase + debugCeObjectHeaderArrayOffset);
/**/}
/**/
/**/static bool debugCeSlotLoggingActive()
/**/{
/**/	const bool loading = GetTickCount64() - debugCeLastTickHookTime > 250;
/**/	if (loading) { return true; }
/**/	return debugTickCounterAddress && !IsBadReadPtr((void*)debugTickCounterAddress, 4) && *reinterpret_cast<uint32_t*>(debugTickCounterAddress) <= debugCeSlotLogLastCounter;
/**/}
/**/
/**/static int16_t debugCeSlotIdentifier(uintptr_t array, int slot)
/**/{
/**/	return *reinterpret_cast<int16_t*>(array + *reinterpret_cast<int32_t*>(array + 0x34) + slot * *reinterpret_cast<uint16_t*>(array + 0x22));
/**/}
/**/
/**/static std::string debugCeArrayMarks(uintptr_t array)
/**/{
/**/	return std::format("next_index 0x{:X} high 0x{:X} count {}", *reinterpret_cast<int16_t*>(array + 0x2C), *reinterpret_cast<int16_t*>(array + 0x2E), *reinterpret_cast<int16_t*>(array + 0x30));
/**/}
/**/
/**/static std::string debugCeEntryCallers(SafetyHookContext& ctx)
/**/{
/**/	CONTEXT callerContext {};
/**/	callerContext.Rip = *reinterpret_cast<uintptr_t*>(ctx.rsp);
/**/	callerContext.Rsp = ctx.rsp + 8;
/**/	callerContext.Rbx = ctx.rbx; callerContext.Rbp = ctx.rbp; callerContext.Rsi = ctx.rsi; callerContext.Rdi = ctx.rdi;
/**/	callerContext.R12 = ctx.r12; callerContext.R13 = ctx.r13; callerContext.R14 = ctx.r14; callerContext.R15 = ctx.r15;
/**/	return debugFormatAddress(callerContext.Rip) + debugUnwindCallers(&callerContext);
/**/}
/**/
/**/static void debugCeDatumNewHookFunction(SafetyHookContext& ctx)
/**/{
/**/	const uintptr_t array = debugCeObjectArray();
/**/	if (!array || ctx.rcx != array || !debugCeSlotLoggingActive()) { return; }
/**/	const int16_t maxCount = *reinterpret_cast<int16_t*>(array + 0x20);
/**/	int slot = *reinterpret_cast<int16_t*>(array + 0x2C);
/**/	while (slot < maxCount && debugCeSlotIdentifier(array, slot) != 0) { slot++; }
/**/	PLOG_INFO << std::format("DEBUG-RNGSLOT new slot 0x{:X} ({}) counter {} after {}", slot, debugCeArrayMarks(array), debugReadTickCounter(), debugCeEntryCallers(ctx));
/**/}
/**/
/**/static void debugCeDatumNewAtIndexHookFunction(SafetyHookContext& ctx)
/**/{
/**/	const uintptr_t array = debugCeObjectArray();
/**/	if (!array || ctx.rcx != array || !debugCeSlotLoggingActive()) { return; }
/**/	PLOG_INFO << std::format("DEBUG-RNGSLOT new-at-index slot 0x{:X} ({}) counter {} after {}", (uint32_t)ctx.rdx & 0xFFFF, debugCeArrayMarks(array), debugReadTickCounter(), debugCeEntryCallers(ctx));
/**/}
/**/
/**/static void debugCeDatumDeleteHookFunction(SafetyHookContext& ctx)
/**/{
/**/	const uintptr_t array = debugCeObjectArray();
/**/	if (!array || ctx.rcx != array || !debugCeSlotLoggingActive()) { return; }
/**/	const int slot = (int16_t)ctx.rdx;
/**/	PLOG_INFO << std::format("DEBUG-RNGSLOT delete slot 0x{:X} ({}) counter {} {} after {}", slot, debugCeArrayMarks(array), debugReadTickCounter(), debugCeDescribeObject(((uint32_t)(uint16_t)debugCeSlotIdentifier(array, slot) << 16) | (uint32_t)slot), debugCeEntryCallers(ctx));
/**/}
/**/
/**/static void debugCeLogSlotChanges(uint32_t counter)
/**/{
/**/	const uintptr_t array = debugCeObjectArray();
/**/	if (!array || IsBadReadPtr((void*)array, 0x38)) { return; }
/**/	const int16_t maxCount = *reinterpret_cast<int16_t*>(array + 0x20);
/**/	const bool restarted = counter < debugCeLastSlotCounter || debugCeSlotShadow.size() != (size_t)maxCount;
/**/	debugCeLastSlotCounter = counter;
/**/	if (!restarted && counter > debugCeSlotLogLastCounter) { return; }
/**/	if (restarted) { PLOG_INFO << std::format("DEBUG-RNGSLOT full state counter {} ({})", counter, debugCeArrayMarks(array)); }
/**/	debugCeSlotShadow.resize(maxCount, 0);
/**/	for (int slot = 0; slot < maxCount; slot++)
/**/	{
/**/		const int16_t identifier = debugCeSlotIdentifier(array, slot);
/**/		if (!restarted && identifier == debugCeSlotShadow[slot]) { continue; }
/**/		if (restarted && identifier == 0) { debugCeSlotShadow[slot] = 0; continue; }
/**/		const char* change = restarted ? "live" : (identifier == 0 ? "freed" : "taken");
/**/		PLOG_INFO << std::format("DEBUG-RNGSLOT {} slot 0x{:X} counter {} {}", change, slot, counter, identifier == 0 ? std::string() : debugCeDescribeObject(((uint32_t)(uint16_t)identifier << 16) | (uint32_t)slot));
/**/		debugCeSlotShadow[slot] = identifier;
/**/	}
/**/}
/**/
/**/struct DebugObjectRow { int slot; uint32_t handle; uint8_t headerFlags; int16_t type; uint32_t tag; uint32_t parent; uint32_t animationTag; int16_t animation; int16_t frame; float x, y, z; };
/**/static inline std::unique_ptr<ScopedCallback<RenderEvent>> debugObjectTableRenderCallback;
/**/static inline std::weak_ptr<GetTagName> debugGetTagNameWeak;
/**/static inline std::unordered_map<uint32_t, std::string> debugTagNameCache;
/**/static inline std::vector<DebugObjectRow> debugObjectRows;
/**/static inline bool     debugObjectTableFrozen   = false;
/**/static inline uint32_t debugObjectTableCounter  = 0;
/**/static inline std::string debugObjectTableMarks;
/**/static constexpr std::array<const char*, 12> debugCeObjectTypeNames { "biped", "vehicle", "weapon", "equipment", "garbage", "projectile", "scenery", "machine", "control", "light fixture", "placeholder", "sound scenery" };
/**/
/**/static const std::string& debugTagName(uint32_t tag)
/**/{
/**/	auto cached = debugTagNameCache.find(tag);
/**/	if (cached != debugTagNameCache.end()) { return cached->second; }
/**/	std::string name = std::format("0x{:08X}", tag);
/**/	try { if (auto getTagName = debugGetTagNameWeak.lock()) { name = getTagName->getTagName(Datum(tag)); } } catch (...) {}
/**/	return debugTagNameCache.emplace(tag, name).first->second;
/**/}
/**/
/**/static inline std::unordered_map<uint64_t, std::string> debugAnimationNameCache;
/**/static constexpr uintptr_t debugCeTagMetaHeaderOffset = 0x2D9CE10;
/**/static constexpr int64_t   debugCeTagBase            = -0x50000000;
/**/
/**/static std::string debugReadAnimationName(uint32_t animationTag, int16_t animation)
/**/{
/**/	const uintptr_t moduleBase = (uintptr_t)ModuleCache::getModuleHandle(L"halo1.dll").value_or(nullptr);
/**/	if (!moduleBase || animationTag == 0xFFFFFFFF) { return "?"; }
/**/	const uintptr_t metaHeader = *reinterpret_cast<uintptr_t*>(moduleBase + debugCeTagMetaHeaderOffset);
/**/	if (!metaHeader || IsBadReadPtr((void*)metaHeader, 0x28)) { return "?"; }
/**/	const auto mapAddress = [metaHeader](uint32_t address) { return (uintptr_t)((int64_t)metaHeader + (int64_t)address + debugCeTagBase); };
/**/	const uint32_t tagCount = *reinterpret_cast<uint32_t*>(metaHeader + 0xC);
/**/	const uint16_t tagIndex = animationTag & 0xFFFF;
/**/	if (tagIndex >= tagCount) { return "?"; }
/**/	const uintptr_t tagElement = mapAddress(*reinterpret_cast<uint32_t*>(metaHeader)) + tagIndex * 0x20;
/**/	if (IsBadReadPtr((void*)tagElement, 0x20) || *reinterpret_cast<uint32_t*>(tagElement + 0xC) != animationTag) { return "?"; }
/**/	const uintptr_t tagData = mapAddress(*reinterpret_cast<uint32_t*>(tagElement + 0x14));
/**/	if (IsBadReadPtr((void*)(tagData + 0x74), 8)) { return "?"; }
/**/	const int32_t animationCount = *reinterpret_cast<int32_t*>(tagData + 0x74);
/**/	if (animation >= animationCount) { return "?"; }
/**/	const uintptr_t entry = mapAddress(*reinterpret_cast<uint32_t*>(tagData + 0x78)) + animation * 0xB4;
/**/	if (IsBadReadPtr((void*)entry, 32)) { return "?"; }
/**/	return std::string(reinterpret_cast<const char*>(entry), strnlen(reinterpret_cast<const char*>(entry), 32));
/**/}
/**/
/**/static const std::string& debugAnimationName(uint32_t animationTag, int16_t animation)
/**/{
/**/	const uint64_t key = ((uint64_t)animationTag << 16) | (uint16_t)animation;
/**/	auto cached = debugAnimationNameCache.find(key);
/**/	if (cached != debugAnimationNameCache.end()) { return cached->second; }
/**/	return debugAnimationNameCache.emplace(key, debugReadAnimationName(animationTag, animation)).first->second;
/**/}
/**/
/**/static void debugCollectObjectRows()
/**/{
/**/	const uintptr_t moduleBase = (uintptr_t)ModuleCache::getModuleHandle(L"halo1.dll").value_or(nullptr);
/**/	if (!moduleBase) { return; }
/**/	const uintptr_t array = *reinterpret_cast<uintptr_t*>(moduleBase + debugCeObjectHeaderArrayOffset);
/**/	const uintptr_t pool  = *reinterpret_cast<uintptr_t*>(moduleBase + debugCeObjectPoolOffset);
/**/	if (!array || !pool || IsBadReadPtr((void*)array, 0x38)) { return; }
/**/	const uint32_t counter = (debugTickCounterAddress && !IsBadReadPtr((void*)debugTickCounterAddress, 4)) ? *reinterpret_cast<uint32_t*>(debugTickCounterAddress) : 0;
/**/	if (counter < debugObjectTableCounter) { debugTagNameCache.clear(); debugAnimationNameCache.clear(); }
/**/	debugObjectTableCounter = counter;
/**/	debugObjectTableMarks   = debugCeArrayMarks(array);
/**/	debugObjectRows.clear();
/**/	const int16_t highMark = *reinterpret_cast<int16_t*>(array + 0x2E);
/**/	for (int slot = 0; slot < highMark; slot++)
/**/	{
/**/		const uintptr_t header     = array + *reinterpret_cast<int32_t*>(array + 0x34) + slot * 0xC;
/**/		const int16_t   identifier = *reinterpret_cast<int16_t*>(header);
/**/		if (identifier == 0) { continue; }
/**/		const int32_t   dataOffset = *reinterpret_cast<int32_t*>(header + 8);
/**/		const uintptr_t object     = pool + 0x34 + dataOffset;
/**/		DebugObjectRow row { slot, ((uint32_t)(uint16_t)identifier << 16) | (uint32_t)slot, *reinterpret_cast<uint8_t*>(header + 2), -1, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, -1, -1, 0, 0, 0 };
/**/		if (dataOffset != -1 && !IsBadReadPtr((void*)object, 0xE0))
/**/		{
/**/			row.tag    = *reinterpret_cast<uint32_t*>(object);
/**/			row.type   = *reinterpret_cast<int16_t*>(object + 0x70);
/**/			row.parent = *reinterpret_cast<uint32_t*>(object + 0xD8);
/**/			row.animationTag = *reinterpret_cast<uint32_t*>(object + 0x88);
/**/			row.animation = *reinterpret_cast<int16_t*>(object + 0x8C);
/**/			row.frame     = *reinterpret_cast<int16_t*>(object + 0x8E);
/**/			row.x      = *reinterpret_cast<float*>(object + 0x5C);
/**/			row.y      = *reinterpret_cast<float*>(object + 0x60);
/**/			row.z      = *reinterpret_cast<float*>(object + 0x64);
/**/		}
/**/		debugObjectRows.push_back(row);
/**/	}
/**/}
/**/
/**/static void debugRenderObjectTable(SimpleMath::Vector2)
/**/{
/**/	try { if (!debugObjectTableFrozen) { debugCollectObjectRows(); } } catch (...) { return; }
/**/	ImGui::SetNextWindowSize({ 760, 520 }, ImGuiCond_FirstUseEver);
/**/	if (!ImGui::Begin("CE object table (debug)"))
/**/	{
/**/		ImGui::End();
/**/		return;
/**/	}
/**/	ImGui::Checkbox("Freeze", &debugObjectTableFrozen);
/**/	ImGui::SameLine();
/**/	ImGui::Text("counter %u | %s | %zu live", debugObjectTableCounter, debugObjectTableMarks.c_str(), debugObjectRows.size());
/**/	constexpr auto tableFlags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit;
/**/	if (ImGui::BeginTable("objects", 9, tableFlags))
/**/	{
/**/		ImGui::TableSetupScrollFreeze(0, 1);
/**/		ImGui::TableSetupColumn("Slot");
/**/		ImGui::TableSetupColumn("Handle");
/**/		ImGui::TableSetupColumn("Type");
/**/		ImGui::TableSetupColumn("Tag", ImGuiTableColumnFlags_WidthStretch);
/**/		ImGui::TableSetupColumn("Parent");
/**/		ImGui::TableSetupColumn("Flags");
/**/		ImGui::TableSetupColumn("Anim");
/**/		ImGui::TableSetupColumn("Frame");
/**/		ImGui::TableSetupColumn("Position");
/**/		ImGui::TableHeadersRow();
/**/		ImGuiListClipper clipper;
/**/		clipper.Begin((int)debugObjectRows.size());
/**/		while (clipper.Step())
/**/		{
/**/			for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
/**/			{
/**/				const auto& row = debugObjectRows[i];
/**/				ImGui::TableNextRow();
/**/				ImGui::TableNextColumn(); ImGui::Text("0x%03X", row.slot);
/**/				ImGui::TableNextColumn(); ImGui::Text("%08X", row.handle);
/**/				ImGui::TableNextColumn(); ImGui::TextUnformatted(row.type >= 0 && row.type < (int)debugCeObjectTypeNames.size() ? debugCeObjectTypeNames[row.type] : "?");
/**/				ImGui::TableNextColumn(); ImGui::TextUnformatted(row.tag == 0xFFFFFFFF ? "-" : debugTagName(row.tag).c_str());
/**/				ImGui::TableNextColumn(); if (row.parent == 0xFFFFFFFF) { ImGui::TextUnformatted("-"); } else { ImGui::Text("0x%03X", row.parent & 0xFFFF); }
/**/				ImGui::TableNextColumn(); ImGui::Text("%02X", row.headerFlags);
/**/				ImGui::TableNextColumn(); if (row.animation < 0) { ImGui::TextUnformatted("-"); } else { ImGui::Text("0x%X (%s)", row.animation, debugAnimationName(row.animationTag, row.animation).c_str()); }
/**/				ImGui::TableNextColumn(); if (row.animation < 0) { ImGui::TextUnformatted("-"); } else { ImGui::Text("%d", row.frame); }
/**/				ImGui::TableNextColumn(); ImGui::Text("%.2f, %.2f, %.2f", row.x, row.y, row.z);
/**/			}
/**/		}
/**/		ImGui::EndTable();
/**/	}
/**/	ImGui::End();
/**/}
/**/
/**/static void debugCeObjectTypeUpdateHookFunction(SafetyHookContext& ctx) { debugCeCurrentObjectHandle = (uint32_t)ctx.rcx; }
/**/static void debugCeObjectActivateHookFunction(SafetyHookContext& ctx)   { debugCeLogObjectEvent("activate", (uint32_t)ctx.rcx); }
/**/static void debugCeObjectDeactivateHookFunction(SafetyHookContext& ctx) { debugCeLogObjectEvent("deactivate", (uint32_t)ctx.rcx); }
/**/static void debugCeObjectDisconnectHookFunction(SafetyHookContext& ctx) { debugCeLogObjectEvent("deactivate-0x80000", (uint32_t)ctx.rcx); }
/**/
/**/static bool debugArmThreadFromHelper(DWORD threadId)
/**/{
/**/	bool armed = false;
/**/	std::thread helper([threadId, &armed]()
/**/	{
/**/		HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, threadId);
/**/		if (!thread) { return; }
/**/		if (SuspendThread(thread) != (DWORD)-1)
/**/		{
/**/			CONTEXT context { .ContextFlags = CONTEXT_DEBUG_REGISTERS };
/**/			if (GetThreadContext(thread, &context))
/**/			{
/**/				context.Dr0 = debugRngStateAddress;
/**/				context.Dr7 = (context.Dr7 & ~0xF0003ull) | 1ull | (1ull << 16) | (3ull << 18);
/**/				debugApplyFlagWatch(context);
/**/				if (!debugFlagWatchAddress) { context.Dr1 = 0; context.Dr7 &= ~0xF0000Cull; }
/**/				armed = SetThreadContext(thread, &context) != 0;
/**/			}
/**/			ResumeThread(thread);
/**/		}
/**/		CloseHandle(thread);
/**/	});
/**/	helper.join();
/**/	return armed;
/**/}
/**/
/**/static std::pair<DWORD64, DWORD64> debugReadOwnDebugRegisters()
/**/{
/**/	CONTEXT ownContext { .ContextFlags = CONTEXT_DEBUG_REGISTERS };
/**/	GetThreadContext(GetCurrentThread(), &ownContext);
/**/	return { ownContext.Dr0, ownContext.Dr7 };
/**/}
/**/
/**/static void debugCeTickHook(uint32_t tick)
/**/{
/**/	if (!debugRngStateAddress)
/**/	{
/**/		debugModuleBase      = (uintptr_t)ModuleCache::getModuleHandle(L"halo1.dll").value_or(nullptr);
/**/		if (!debugModuleBase) { return; }
/**/		debugRngStateAddress = debugModuleBase + debugCeRngStateOffset;
/**/		debugModuleLabel     = "halo1";
/**/		debugAlwaysUnwind    = true;
/**/		debugLastRngValue    = *reinterpret_cast<uint32_t*>(debugRngStateAddress);
/**/	}
/**/	debugCacheTickCounterAddress();
/**/	if (debugWatchThreadId != GetCurrentThreadId())
/**/	{
/**/		debugWatchThreadId = GetCurrentThreadId();
/**/		PLOG_INFO << std::format("DEBUG-RNGWRITE CE arming watch on state 0x{:X} value 0x{:08X} on thread {}, tick {}", debugRngStateAddress, *reinterpret_cast<uint32_t*>(debugRngStateAddress), debugWatchThreadId, tick);
/**/		const auto [dr0Before, dr7Before] = debugReadOwnDebugRegisters();
/**/		const bool armedByHelper = debugArmThreadFromHelper(debugWatchThreadId);
/**/		const auto [dr0After, dr7After] = debugReadOwnDebugRegisters();
/**/		PLOG_INFO << std::format("DEBUG-RNGWRITE CE own thread arm via helper {}: before Dr0 0x{:X} Dr7 0x{:X}, after Dr0 0x{:X} Dr7 0x{:X}", armedByHelper, dr0Before, dr7Before, dr0After, dr7After);
/**/		debugArmWatchOnOtherThreads();
/**/	}
/**/	const uint32_t flagWatchCounter = debugTickCounterAddress ? *reinterpret_cast<uint32_t*>(debugTickCounterAddress) : 0;
/**/	debugCeLogSlotChanges(flagWatchCounter);
/**/	debugCeLastTickHookTime = GetTickCount64();
/**/	if (!debugFlagWatchAddress && flagWatchCounter >= 55 && flagWatchCounter <= 70)
/**/	{
/**/		const uintptr_t headerArray = *reinterpret_cast<uintptr_t*>(debugModuleBase + debugCeObjectHeaderArrayOffset);
/**/		debugFlagWatchAddress   = headerArray + *reinterpret_cast<int32_t*>(headerArray + 0x34) + debugCePlayerObjectIndex * 0xC + 2;
/**/		debugFlagWatchLastValue = *reinterpret_cast<uint16_t*>(debugFlagWatchAddress);
/**/		const bool flagArmed = debugArmThreadFromHelper(debugWatchThreadId);
/**/		PLOG_INFO << std::format("DEBUG-RNGFLAG armed {} at 0x{:X} counter {} value 0x{:04X}", flagArmed, debugFlagWatchAddress, flagWatchCounter, debugFlagWatchLastValue);
/**/	}
/**/	else if (debugFlagWatchAddress && (flagWatchCounter < 55 || flagWatchCounter > 70))
/**/	{
/**/		debugFlagWatchAddress = 0;
/**/		const bool flagDisarmed = debugArmThreadFromHelper(debugWatchThreadId);
/**/		PLOG_INFO << std::format("DEBUG-RNGFLAG disarmed {} at counter {}", flagDisarmed, flagWatchCounter);
/**/	}
/**/	const auto [dr0Now, dr7Now] = debugReadOwnDebugRegisters();
/**/	if (dr0Now != debugRngStateAddress || (dr7Now & 1) == 0)
/**/	{
/**/		const bool rearmed = debugArmThreadFromHelper(debugWatchThreadId);
/**/		const auto [dr0After, dr7After] = debugReadOwnDebugRegisters();
/**/		PLOG_INFO << std::format("DEBUG-RNGWRITE CE own watch lost at tick {} (Dr0 0x{:X} Dr7 0x{:X}), rearm {} -> Dr0 0x{:X} Dr7 0x{:X}", tick, dr0Now, dr7Now, rearmed, dr0After, dr7After);
/**/	}
/**/	const bool inWindow = std::ranges::any_of(debugCeTickWindows, [tick](const auto& window) { return tick >= window.first && tick <= window.second; });
/**/	if (inWindow && !debugRngWatchArmed)
/**/	{
/**/		debugRngWriteCount = 0;
/**/		debugLastWriteSite = 0;
/**/		PLOG_INFO << std::format("DEBUG-RNGWRITE CE window open at tick {} value 0x{:08X}", tick, *reinterpret_cast<uint32_t*>(debugRngStateAddress));
/**/	}
/**/	debugRngWatchArmed = inWindow;
/**/	if (inWindow) { PLOG_INFO << std::format("DEBUG-RNGWRITE CE tick hook fired, tick {}, counter {}, after write #{}, value 0x{:08X}", tick, debugReadTickCounter(), debugRngWriteCount, *reinterpret_cast<uint32_t*>(debugRngStateAddress)); }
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
/**/	if constexpr (gameT == GameState::Value::Halo1)
/**/	{
/**/		try { debugCeTickHook(instance->getCurrentGameTick()); } catch (HCMRuntimeException ex) { PLOG_ERROR << "DEBUG-RNGWRITE CE tick read failed: " << ex.what(); }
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
/**/	if constexpr (gameT == GameState::Value::Halo1)
/**/	{
/**/		debugRngWatchVeh = AddVectoredExceptionHandler(1, debugRngWatchHandler);
/**/		debugCeObjectTypeUpdateHook = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xBA5098 }), debugCeObjectTypeUpdateHookFunction, true);
/**/		debugCeObjectActivateHook   = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xB3591C }), debugCeObjectActivateHookFunction, true);
/**/		debugCeObjectDeactivateHook = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xB35994 }), debugCeObjectDeactivateHookFunction, true);
/**/		debugCeObjectDisconnectHook = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xB367C4 }), debugCeObjectDisconnectHookFunction, true);
/**/		debugCeObjectUpdateHook       = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xB3A06C }), debugCeObjectUpdateHookFunction, true);
/**/		debugCeUnitAnimationStateHook = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xB012A8 }), debugCeUnitAnimationStateHookFunction, true);
/**/		debugCeDatumNewHook           = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xBBB5A4 }), debugCeDatumNewHookFunction, true);
/**/		debugCeDatumNewAtIndexHook    = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xBBB480 }), debugCeDatumNewAtIndexHookFunction, true);
/**/		debugCeDatumDeleteHook        = ModuleMidHook::make(game.toModuleName(), std::make_shared<MultilevelPointerSpecialisation::ModuleOffset>(game.toModuleName(), std::vector<int64_t>{ 0xBBB63C }), debugCeDatumDeleteHookFunction, true);
/**/		try { debugGetTagNameWeak = resolveDependentCheat(GetTagName); } catch (HCMInitException ex) { PLOG_ERROR << "DEBUG object table: no GetTagName: " << ex.what(); }
/**/		debugObjectTableRenderCallback = std::make_unique<ScopedCallback<RenderEvent>>(std::shared_ptr<RenderEvent>(dicon.Resolve<RenderEvent>()), [](SimpleMath::Vector2 screenSize) { debugRenderObjectTable(screenSize); });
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
/**/	if constexpr (gameT == GameState::Value::Halo1)
/**/	{
/**/		debugCeObjectTypeUpdateHook.reset();
/**/		debugCeObjectActivateHook.reset();
/**/		debugCeObjectDeactivateHook.reset();
/**/		debugCeObjectDisconnectHook.reset();
/**/		debugCeObjectUpdateHook.reset();
/**/		debugCeUnitAnimationStateHook.reset();
/**/		debugCeDatumNewHook.reset();
/**/		debugCeDatumNewAtIndexHook.reset();
/**/		debugCeDatumDeleteHook.reset();
/**/		debugObjectTableRenderCallback.reset();
/**/		if (debugRngWatchVeh) { RemoveVectoredExceptionHandler(debugRngWatchVeh); }
/**/		debugRngStateAddress = 0;
/**/		debugWatchThreadId   = 0;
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