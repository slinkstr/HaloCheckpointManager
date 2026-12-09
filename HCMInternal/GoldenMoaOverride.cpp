#include "pch.h"
#include "GoldenMoaOverride.h"
#include "PointerDataStore.h"
#include "MultilevelPointer.h"
#include "ModuleHook.h"
#include "RuntimeExceptionHandler.h"
#include "IMessagesGUI.h"
#include "SettingsStateAndEvents.h"
/**/#include "imgui.h"
/**/#include "ControlDefs.h"
/**/#include "ScopedCallback.h"

// The hook sits in MCC's scavenger-hunt definition lookup (name -> weekly golden moa definition), at the
// point where rbx holds the found hashmap node, or the map's end sentinel on a miss. The game copies the
// definition record out of a found node and spawns the moa; a miss suppresses it. Swapping rbx before
// that branch forces either outcome. rbx is restored from the stack right after, so the swap never escapes.
class GoldenMoaOverrideImpl
{
private:
	static constexpr ptrdiff_t lookupMapStackOffset    = 0x28;
	static constexpr ptrdiff_t mapEndSentinelOffset    = 0x48;
	static constexpr ptrdiff_t nodeDefinitionOffset    = 0x30;
	static constexpr size_t    definitionRecordSize    = 0x24;

	static inline std::atomic<SettingsEnums::GoldenMoaMode> currentMode = SettingsEnums::GoldenMoaMode::Default;

	// Minimal valid definition {valid=1, no position/rotation/vitality overrides}: the moa spawns at its own placement.
	static inline std::array<byte, nodeDefinitionOffset + definitionRecordSize> fabricatedNode = []()
		{
			std::array<byte, nodeDefinitionOffset + definitionRecordSize> node{};
			node[nodeDefinitionOffset] = 1;
			return node;
		}();

	ScopedCallback<eventpp::CallbackList<void(SettingsEnums::GoldenMoaMode&)>> goldenMoaModeCallback;

	std::weak_ptr<IMessagesGUI>              messagesWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;

	std::shared_ptr<ModuleMidHook> scavengerDefinitionLookupHook;
/**/std::shared_ptr<ModuleMidHook> debugScavengerJsonParseHook;
/**/static inline std::atomic_int debugScavengerJsonDumpCount = 0;
/**/
/**/static void debugScavengerJsonParseHookFunction(SafetyHookContext& ctx)
/**/{
/**/	const char* json = reinterpret_cast<const char*>(ctx.rdx);
/**/	if (!json || IsBadReadPtr(json, 1)) { return; }
/**/	const std::string body(json);
/**/	wchar_t tempPath[MAX_PATH] {};
/**/	GetTempPathW(MAX_PATH, tempPath);
/**/	const auto outDir = std::filesystem::path(tempPath) / L"moa-hunts";
/**/	std::filesystem::create_directories(outDir);
/**/	const auto outFile = outDir / std::format(L"scavenger-hunts_{}.json", ++debugScavengerJsonDumpCount);
/**/	std::ofstream(outFile, std::ios::binary).write(body.data(), body.size());
/**/	PLOG_INFO << std::format("DEBUG-MOAHUNT dumped {} bytes of scavenger hunt JSON (caller 0x{:X})", body.size(), *reinterpret_cast<uintptr_t*>(ctx.rsp)) << " to " << outFile.string();
/**/}

/**/struct DebugSeenMoa { std::string name; bool cmsHit; };
/**/static inline thread_local std::string debugLookupName;
/**/static inline std::mutex debugMoaMutex;
/**/static inline std::vector<DebugSeenMoa> debugSeenMoas;
/**/static inline std::unordered_map<std::string, bool> debugMoaOverrides;
/**/static inline uint64_t debugLastLookupTime = 0;
/**/std::shared_ptr<ModuleMidHook> debugLookupEntryHook;
/**/std::unique_ptr<ScopedCallback<RenderEvent>> debugMoaListRenderCallback;
/**/std::weak_ptr<SettingsStateAndEvents> debugSettingsWeak;
/**/
/**/static void debugLookupEntryHookFunction(SafetyHookContext& ctx)
/**/{
/**/	const uintptr_t nameString = ctx.rdx;
/**/	const size_t    length     = *reinterpret_cast<size_t*>(nameString + 0x10);
/**/	const size_t    capacity   = *reinterpret_cast<size_t*>(nameString + 0x18);
/**/	const char*     chars      = capacity >= 0x10 ? *reinterpret_cast<const char**>(nameString) : reinterpret_cast<const char*>(nameString);
/**/	debugLookupName.assign(chars, length);
/**/}
/**/
/**/static std::optional<bool> debugRecordLookupAndGetOverride(bool cmsHit)
/**/{
/**/	std::lock_guard<std::mutex> lock(debugMoaMutex);
/**/	const uint64_t now = GetTickCount64();
/**/	if (now - debugLastLookupTime > 2000) { debugSeenMoas.clear(); }
/**/	debugLastLookupTime = now;
/**/	if (std::ranges::none_of(debugSeenMoas, [](const DebugSeenMoa& seen) { return seen.name == debugLookupName; })) { debugSeenMoas.push_back({ debugLookupName, cmsHit }); }
/**/	PLOG_INFO << "DEBUG-MOALIST lookup " << debugLookupName << " cms " << (cmsHit ? "hit" : "miss");
/**/	auto found = debugMoaOverrides.find(debugLookupName);
/**/	if (found == debugMoaOverrides.end()) { return std::nullopt; }
/**/	return found->second;
/**/}
/**/
/**/static bool debugModeSpawns(bool cmsHit)
/**/{
/**/	switch (currentMode.load())
/**/	{
/**/	case SettingsEnums::GoldenMoaMode::None: return false;
/**/	case SettingsEnums::GoldenMoaMode::All:  return true;
/**/	default:                                 return cmsHit;
/**/	}
/**/}
/**/
/**/void debugRenderMoaList()
/**/{
/**/	auto settings = debugSettingsWeak.lock();
/**/	if (!settings || !settings->GUIWindowOpen->GetValue()) { return; }
/**/	std::lock_guard<std::mutex> lock(debugMoaMutex);
/**/	ImGui::SetNextWindowSize({ 320, 220 }, ImGuiCond_FirstUseEver);
/**/	if (!ImGui::Begin("Golden moas this level (debug)"))
/**/	{
/**/		ImGui::End();
/**/		return;
/**/	}
/**/	ImGui::TextUnformatted("Applies on next level load / Restart Mission.");
/**/	if (debugSeenMoas.empty()) { ImGui::TextUnformatted("No moas looked up yet: load a level."); }
/**/	for (const auto& seen : debugSeenMoas)
/**/	{
/**/		auto found  = debugMoaOverrides.find(seen.name);
/**/		bool spawns = found != debugMoaOverrides.end() ? found->second : debugModeSpawns(seen.cmsHit);
/**/		if (ImGui::Checkbox(std::format("{}{}{}", seen.name, seen.cmsHit ? " (this week)" : "", found != debugMoaOverrides.end() ? " *" : "").c_str(), &spawns)) { debugMoaOverrides[seen.name] = spawns; }
/**/	}
/**/	if (ImGui::Button("Clear overrides")) { debugMoaOverrides.clear(); }
/**/	ImGui::End();
/**/}
/**/
	static void scavengerDefinitionLookupHookFunction(SafetyHookContext& ctx)
	{
		auto lookupMap      = *reinterpret_cast<uintptr_t*>(ctx.rsp + lookupMapStackOffset);
		auto mapEndSentinel = *reinterpret_cast<uintptr_t*>(lookupMap + mapEndSentinelOffset);

/**/	const auto debugOverride = debugRecordLookupAndGetOverride(ctx.rbx != mapEndSentinel);
/**/	if (debugOverride.has_value())
/**/	{
/**/		if (!debugOverride.value()) { ctx.rbx = mapEndSentinel; }
/**/		else if (ctx.rbx == mapEndSentinel) { ctx.rbx = reinterpret_cast<uintptr_t>(fabricatedNode.data()); }
/**/		return;
/**/	}
		switch (currentMode.load())
		{
		case SettingsEnums::GoldenMoaMode::None:
			ctx.rbx = mapEndSentinel;
			break;

		case SettingsEnums::GoldenMoaMode::All:
			if (ctx.rbx == mapEndSentinel)
			{
				ctx.rbx = reinterpret_cast<uintptr_t>(fabricatedNode.data());
			}
			break;

		default:
			break;
		}
	}

	void onGoldenMoaModeChanged(SettingsEnums::GoldenMoaMode& newMode)
	{
		try
		{
			applyMode(newMode);
			lockOrThrow(messagesWeak, messages);
			messages->addMessage(std::format("Golden Moas: {}.", magic_enum::enum_name(newMode)));
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
	}

	void applyMode(SettingsEnums::GoldenMoaMode newMode)
	{
		currentMode = newMode;
/**/	scavengerDefinitionLookupHook->setWantsToBeAttached(true);
	}

public:
	GoldenMoaOverrideImpl(IDIContainer& dicon)
		: goldenMoaModeCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->goldenMoaMode->valueChangedEvent, [this](SettingsEnums::GoldenMoaMode& n) { onGoldenMoaModeChanged(n); }),
		messagesWeak(dicon.Resolve<IMessagesGUI>()),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>())
	{
		auto ptr = dicon.Resolve<PointerDataStore>().lock();
		auto scavengerDefinitionLookupFunction = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(scavengerDefinitionLookupFunction));
		scavengerDefinitionLookupHook = ModuleMidHook::make(L"main", scavengerDefinitionLookupFunction, scavengerDefinitionLookupHookFunction);
/**/	debugScavengerJsonParseHook = ModuleMidHook::make(L"main", std::make_shared<MultilevelPointerSpecialisation::ExeOffset>(std::vector<int64_t>{ 0x5477A8 }), debugScavengerJsonParseHookFunction, true);
/**/	PLOG_INFO << "DEBUG-MOAHUNT parser hook installed";
/**/	debugLookupEntryHook       = ModuleMidHook::make(L"main", std::make_shared<MultilevelPointerSpecialisation::ExeOffset>(std::vector<int64_t>{ 0x34B184 }), debugLookupEntryHookFunction, true);
/**/	debugSettingsWeak          = dicon.Resolve<SettingsStateAndEvents>();
/**/	debugMoaListRenderCallback = std::make_unique<ScopedCallback<RenderEvent>>(std::shared_ptr<RenderEvent>(dicon.Resolve<RenderEvent>()), [this](SimpleMath::Vector2) { debugRenderMoaList(); });

		applyMode(dicon.Resolve<SettingsStateAndEvents>().lock()->goldenMoaMode->GetValue());
	}

	~GoldenMoaOverrideImpl()
	{
		PLOG_DEBUG << "~" << nameof(GoldenMoaOverrideImpl);
	}
};


namespace
{
	std::unique_ptr<GoldenMoaOverrideImpl> sharedImpl;
	std::mutex                             sharedImplConstruction;
}

// One MCC-wide hook serves every game, so only the first per-game instance builds it.
GoldenMoaOverride::GoldenMoaOverride(GameState game, IDIContainer& dicon)
{
	std::lock_guard<std::mutex> lock(sharedImplConstruction);
	if (!sharedImpl)
	{
		sharedImpl = std::make_unique<GoldenMoaOverrideImpl>(dicon);
	}
}

GoldenMoaOverride::~GoldenMoaOverride()
{
	std::lock_guard<std::mutex> lock(sharedImplConstruction);
	sharedImpl.reset();
}
