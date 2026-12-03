#include "pch.h"
#include "GoldenMoaOverride.h"
#include "PointerDataStore.h"
#include "MultilevelPointer.h"
#include "ModuleHook.h"
#include "MidhookContextInterpreter.h"
#include "DynamicStructFactory.h"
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
	enum class scavengerLookupMapFields { endSentinel };
	enum class scavengerLookupNodeFields { definition };

	static constexpr size_t definitionRecordSize = 0x24;

	static inline GoldenMoaOverrideImpl* instance = nullptr;
	static inline std::mutex             mDestructionGuard{};

	static inline std::atomic<SettingsEnums::GoldenMoaMode> currentMode = SettingsEnums::GoldenMoaMode::Default;

	// Minimal valid definition {valid=1, no position/rotation/vitality overrides}: the moa spawns at its own placement.
	static inline std::vector<byte> fabricatedNode;

	ScopedCallback<eventpp::CallbackList<void(SettingsEnums::GoldenMoaMode&)>> goldenMoaModeCallback;

	std::weak_ptr<IMessagesGUI>              messagesWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;

	std::shared_ptr<MidhookContextInterpreter>               scavengerDefinitionLookupFunctionContext;
	std::shared_ptr<DynamicStruct<scavengerLookupMapFields>> lookupMapStruct;
	std::shared_ptr<ModuleMidHook>                           scavengerDefinitionLookupHook;

	static std::vector<byte> fabricateNode(std::shared_ptr<PointerDataStore> ptr)
	{
		auto nodeStruct = DynamicStructFactory::make<scavengerLookupNodeFields>(ptr);
		nodeStruct->currentBaseAddress = 0;
		auto definitionOffset = reinterpret_cast<uintptr_t>(nodeStruct->field<byte>(scavengerLookupNodeFields::definition));

		std::vector<byte> node(definitionOffset + definitionRecordSize);
		node.at(definitionOffset) = 1;
		return node;
	}

	uintptr_t readMapEndSentinel(SafetyHookContext& ctx)
	{
		enum class param
		{
			pLookupMap
		};

		lookupMapStruct->currentBaseAddress = *scavengerDefinitionLookupFunctionContext->getParameterRef(ctx, (int)param::pLookupMap);

		auto* endSentinel = lookupMapStruct->field<uintptr_t>(scavengerLookupMapFields::endSentinel);
		if (IsBadReadPtr(endSentinel, sizeof(uintptr_t)))
		{
			throw HCMRuntimeException(std::format("Bad read of scavenger lookup map end sentinel at {:X}", reinterpret_cast<uintptr_t>(endSentinel)));
		}
		return *endSentinel;
	}

	static void scavengerDefinitionLookupHookFunction(SafetyHookContext& ctx)
	{
		std::unique_lock<std::mutex> lock(mDestructionGuard);
		if (!instance)
		{
			return;
		}

		try
		{
			auto mapEndSentinel = instance->readMapEndSentinel(ctx);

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
		catch (HCMRuntimeException ex)
		{
			instance->runtimeExceptions->handleMessage(ex);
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
		scavengerDefinitionLookupFunctionContext = ptr->getData<std::shared_ptr<MidhookContextInterpreter>>(nameof(scavengerDefinitionLookupFunctionContext));
		lookupMapStruct                          = DynamicStructFactory::make<scavengerLookupMapFields>(ptr);
		fabricatedNode                           = fabricateNode(ptr);
		scavengerDefinitionLookupHook            = ModuleMidHook::make(L"main", scavengerDefinitionLookupFunction, scavengerDefinitionLookupHookFunction);

		instance = this;
		applyMode(dicon.Resolve<SettingsStateAndEvents>().lock()->goldenMoaMode->GetValue());
	}

	~GoldenMoaOverrideImpl()
	{
		PLOG_DEBUG << "~" << nameof(GoldenMoaOverrideImpl);
		scavengerDefinitionLookupHook->setWantsToBeAttached(false);
		std::unique_lock<std::mutex> lock(mDestructionGuard);
		instance = nullptr;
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
