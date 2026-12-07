#include "pch.h"
#include "GoldenMoaOverride.h"
#include "PointerDataStore.h"
#include "MultilevelPointer.h"
#include "ModuleHook.h"
#include "RuntimeExceptionHandler.h"
#include "IMessagesGUI.h"
#include "SettingsStateAndEvents.h"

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

	static void scavengerDefinitionLookupHookFunction(SafetyHookContext& ctx)
	{
		auto lookupMap      = *reinterpret_cast<uintptr_t*>(ctx.rsp + lookupMapStackOffset);
		auto mapEndSentinel = *reinterpret_cast<uintptr_t*>(lookupMap + mapEndSentinelOffset);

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
		scavengerDefinitionLookupHook->setWantsToBeAttached(newMode != SettingsEnums::GoldenMoaMode::Default);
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
