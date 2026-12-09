#include "pch.h"
#include "InjectRngSeed.h"
#include "PointerDataStore.h"
#include "MultilevelPointer.h"
#include "ModuleHook.h"
#include "MidhookContextInterpreter.h"
#include "IMCCStateHook.h"
#include "IMessagesGUI.h"
#include "RuntimeExceptionHandler.h"
#include "SettingsStateAndEvents.h"

// The hook sits on the map-start instruction that reads game_globals->options.random_seed right before
// it is copied into the deterministic RNG state. Overwriting the options field there seeds the RNG and
// keeps the stored seed (shown in 2D info) consistent with it.
template<GameState::Value mGame>
class InjectRngSeedImpl : public InjectRngSeedImplUntemplated
{
private:
	ScopedCallback<ToggleEvent>                                 injectRngSeedToggleCallback;
	ScopedCallback<eventpp::CallbackList<void(uint32_t&)>>      injectRngSeedValueCallback;

	std::weak_ptr<IMCCStateHook>             mccStateHookWeak;
	std::weak_ptr<IMessagesGUI>              messagesGUIWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;

	static inline std::atomic<uint32_t>                       injectedSeed = 0;
	static inline std::shared_ptr<ModuleMidHook>              rngSeedLoadHook;
	static inline std::shared_ptr<MidhookContextInterpreter>  rngSeedLoadFunctionContext;

	static void rngSeedLoadHookFunction(SafetyHookContext& ctx)
	{
		try
		{
			auto seedField = reinterpret_cast<uint32_t*>(rngSeedLoadFunctionContext->getParameterRef(ctx, 0));
			*seedField = injectedSeed.load();
		}
		catch (HCMRuntimeException ex)
		{
			PLOG_ERROR << "InjectRngSeed hook failed: " << ex.what();
		}
	}

	void onToggleChange(bool& newValue)
	{
		try
		{
			rngSeedLoadHook->setWantsToBeAttached(newValue);

			lockOrThrow(mccStateHookWeak, mccStateHook);
			lockOrThrow(messagesGUIWeak, messagesGUI);
			if (mccStateHook->isGameCurrentlyPlaying(mGame))
			{
				messagesGUI->addMessage(newValue
					? std::format("RNG seed 0x{:08X} applies on the next level load or mission restart.", injectedSeed.load())
					: "RNG seed injection off.");
			}
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
	}

	void onValueChange(uint32_t& newValue)
	{
		injectedSeed = newValue;
	}

public:
	InjectRngSeedImpl(IDIContainer& dicon)
		: injectRngSeedToggleCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->injectRngSeedToggle->valueChangedEvent, [this](bool& n) { onToggleChange(n); }),
		injectRngSeedValueCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->injectRngSeedValue->valueChangedEvent, [this](uint32_t& n) { onValueChange(n); }),
		mccStateHookWeak(dicon.Resolve<IMCCStateHook>()),
		messagesGUIWeak(dicon.Resolve<IMessagesGUI>()),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>())
	{
		auto ptr      = dicon.Resolve<PointerDataStore>().lock();
		auto settings = dicon.Resolve<SettingsStateAndEvents>().lock();

		auto rngSeedLoadFunction   = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(rngSeedLoadFunction), mGame);
		rngSeedLoadFunctionContext = ptr->getData<std::shared_ptr<MidhookContextInterpreter>>(nameof(rngSeedLoadFunctionContext), mGame);
		rngSeedLoadHook            = ModuleMidHook::make(GameState(mGame).toModuleName(), rngSeedLoadFunction, rngSeedLoadHookFunction);

		injectedSeed = settings->injectRngSeedValue->GetValue();
		rngSeedLoadHook->setWantsToBeAttached(settings->injectRngSeedToggle->GetValue());
	}

	~InjectRngSeedImpl()
	{
		PLOG_DEBUG << "~" << nameof(InjectRngSeedImpl);
	}
};


InjectRngSeed::InjectRngSeed(GameState gameImpl, IDIContainer& dicon)
{
	switch (gameImpl)
	{
	case GameState::Value::Halo1:
		pimpl = std::make_unique<InjectRngSeedImpl<GameState::Value::Halo1>>(dicon);
		break;

	case GameState::Value::Halo2:
		pimpl = std::make_unique<InjectRngSeedImpl<GameState::Value::Halo2>>(dicon);
		break;

	case GameState::Value::Halo3:
		pimpl = std::make_unique<InjectRngSeedImpl<GameState::Value::Halo3>>(dicon);
		break;

	case GameState::Value::Halo3ODST:
		pimpl = std::make_unique<InjectRngSeedImpl<GameState::Value::Halo3ODST>>(dicon);
		break;

	case GameState::Value::HaloReach:
		pimpl = std::make_unique<InjectRngSeedImpl<GameState::Value::HaloReach>>(dicon);
		break;

	case GameState::Value::Halo4:
		pimpl = std::make_unique<InjectRngSeedImpl<GameState::Value::Halo4>>(dicon);
		break;

	default:
		throw HCMInitException("not impl yet");
	}
}

InjectRngSeed::~InjectRngSeed()
{
	PLOG_VERBOSE << "~" << getName();
}
