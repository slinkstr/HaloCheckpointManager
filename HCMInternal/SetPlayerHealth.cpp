#include "pch.h"
#include "SetPlayerHealth.h"
#include "RuntimeExceptionHandler.h"
#include "IMessagesGUI.h"
#include "SettingsStateAndEvents.h"
#include "IMakeOrGetCheat.h"
#include "GetObjectHealth.h"
#include "GetPlayerDatum.h"
#include "IMCCStateHook.h"

class SetPlayerHealth::SetPlayerHealthImpl
{
private:

	GameState mImplGame;

	//event callbacks
	ScopedCallback<ActionEvent> SetPlayerHealthSetCallback;
	ScopedCallback<SyncedCommandEvent> syncedCommandCallback;

	// injected services
	std::weak_ptr<IMessagesGUI> messagesGUIWeak;
	std::weak_ptr<SettingsStateAndEvents> settingsWeak;
	std::weak_ptr<GetObjectHealth> getObjectHealthWeak;
	std::weak_ptr<GetPlayerDatum> getPlayerDatumWeak;
	std::weak_ptr<IMCCStateHook> mccStateHookWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;

	void onSetPlayerHealth()
	{
		try
		{

			lockOrThrow(mccStateHookWeak, mccStateHook);
			if (mccStateHook->isGameCurrentlyPlaying(mImplGame) == false) return;


			lockOrThrow(getPlayerDatumWeak, getPlayerDatum);
			lockOrThrow(settingsWeak, settings);

			Datum playerDatum = getPlayerDatum->getLocalPlayerDatum();

			if (playerDatum.isNull()) throw HCMRuntimeException("Null player datum!");

			SimpleMath::Vector2 newValue = settings->setPlayerHealthVec2->GetValue();
			settings->syncedCommandRequestEvent->operator()(mImplGame, SyncedCommand::make(SyncedCommandType::health, playerDatum, newValue.x, newValue.y));
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
	}

	void onSyncedCommand(GameState game, const SyncedCommand& command, bool& isHandled) // throws HCMRuntimes
	{
		if (game != mImplGame) { return; }
		if (command.type != SyncedCommandType::health) { return; }
		isHandled = true;

		Datum playerDatum = command.getArg<Datum>(0);
		SimpleMath::Vector2 newValue{ command.getArg<float>(1), command.getArg<float>(2) };

		// get mutable pointer to player health/shields
		lockOrThrow(getObjectHealthWeak, getObjectHealth);
		auto* playerHealth = getObjectHealth->getObjectHealthMutable(playerDatum);
		auto* playerShields = getObjectHealth->getObjectShieldsMutable(playerDatum);

		// write the new value
		playerHealth->value = newValue.x;
		playerShields->value = newValue.y;

		lockOrThrow(messagesGUIWeak, messagesGUI);
		messagesGUI->addMessage(std::format("Setting player health/shields: {}", vec2ToString(newValue)));
	}



public:
	SetPlayerHealthImpl(GameState game, IDIContainer& dicon)
		:mImplGame(game),
		messagesGUIWeak(dicon.Resolve<IMessagesGUI>()),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>()),
		settingsWeak(dicon.Resolve<SettingsStateAndEvents>()),
		mccStateHookWeak(dicon.Resolve<IMCCStateHook>()),
		SetPlayerHealthSetCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->setPlayerHealthEvent, [this]() {onSetPlayerHealth(); }),
		syncedCommandCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->syncedCommandEvent, [this](GameState g, const SyncedCommand& command, bool& isHandled) { onSyncedCommand(g, command, isHandled); }),
		getObjectHealthWeak(resolveDependentCheat(GetObjectHealth)),
		getPlayerDatumWeak(resolveDependentCheat(GetPlayerDatum))
	{

	}
};




SetPlayerHealth::SetPlayerHealth(GameState game, IDIContainer& dicon)
{
	pimpl = std::make_unique< SetPlayerHealth::SetPlayerHealthImpl>(game, dicon);
}

SetPlayerHealth::~SetPlayerHealth()
{
	PLOG_DEBUG << "~" << getName();
}