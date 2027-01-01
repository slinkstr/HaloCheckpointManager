#include "pch.h"
#include "ForceLaunch.h"
#include "SettingsStateAndEvents.h"
#include "MultilevelPointer.h"
#include "MidhookContextInterpreter.h"
#include "PointerDataStore.h"
#include "SettingsStateAndEvents.h"
#include "Datum.h"
#include "RuntimeExceptionHandler.h"
#include "DIContainer.h"
#include "IMCCStateHook.h"
#include "GetPlayerDatum.h"
#include "IMakeOrGetCheat.h"
#include "GetPlayerViewAngle.h"
#include "GetObjectPhysics.h"
//#include "UnfreezeObjectPhysics.h"

class ForceLaunchSimple : public ForceLaunchImplUntemplated
{
private:
	GameState mGame;

	//callbacks
	ScopedCallback<ActionEvent> mForceLaunchEventCallback;
	ScopedCallback<SyncedCommandEvent> syncedCommandCallback;


	// injected services
	std::weak_ptr<IMCCStateHook> mccStateHookWeak;
	std::weak_ptr<IMessagesGUI> messagesGUIWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;
	std::weak_ptr<SettingsStateAndEvents> settingsWeak;
	std::weak_ptr< GetPlayerDatum> getPlayerDatumWeak;
	std::optional<std::weak_ptr<GetPlayerViewAngle>> getPlayerViewAngleWeak;
	std::weak_ptr< GetObjectPhysics> getObjectPhysicsWeak;
	//std::optional<std::weak_ptr< UnfreezeObjectPhysics>> unfreezeObjectPhysicsWeak;




	void onForceLaunchEvent()
	{
		bool launchingPlayer = true;
		try
		{
			lockOrThrow(mccStateHookWeak, mccStateHook);
			if (!mccStateHook->isGameCurrentlyPlaying(mGame)) return;

			lockOrThrow(settingsWeak, settings);

			Datum datumToLaunch;
			if (settings->forceLaunchApplyToPlayer->GetValue())
			{
				lockOrThrow(getPlayerDatumWeak, getPlayerDatum);
				datumToLaunch = getPlayerDatum->getLocalPlayerDatum();
			}
			else
			{
				launchingPlayer = false;
				datumToLaunch = settings->forceLaunchCustomObject->GetValue();
			}
			PLOG_INFO << "Launching object with datum: " << datumToLaunch;
			if (datumToLaunch.isNull()) { throw HCMRuntimeException("Null object datum!"); }


			// test for manual vs relative settings being in an invalid state (neither enabled or both enabled)
			// In a valid state, xor ing the values will return true.
			// If state invalid, we'll just set it to relative and display a message saying we fixed it.
			if ((settings->forceLaunchManual->GetValue() ^ settings->forceLaunchForward->GetValue()) == false)
			{
				settings->forceLaunchManual->GetValueDisplay() = false;
				settings->forceLaunchManual->UpdateValueWithInput();
				settings->forceLaunchForward->GetValueDisplay() = true;
				settings->forceLaunchForward->UpdateValueWithInput();
				lockOrThrow(messagesGUIWeak, messagesGUI);
				messagesGUI->addMessage("Force Launch radio button was in invalid state. \nHCM has set it to a valid state (relative)");
			}


			if (settings->forceLaunchManual->GetValue())
			{
				settings->syncedCommandRequestEvent->operator()(mGame, SyncedCommand::make(SyncedCommandType::launch, datumToLaunch, settings->forceLaunchAbsoluteVec3->GetValue()));
			}
			else
			{
				requestLaunchRelativeToPlayer(settings->forceLaunchRelativeVec3->GetValue(), datumToLaunch);
			}
			

		}
		catch (HCMRuntimeException ex)
		{
			ex.prepend((launchingPlayer ? "Error launching player: " : "Error launching custom object: "));
			runtimeExceptions->handleMessage(ex);
		}

	}

	void onSyncedCommand(GameState game, const SyncedCommand& command, bool& isHandled) // throws HCMRuntimes
	{
		if (game != mGame) { return; }
		bool isAdded = command.type == SyncedCommandType::launchBy;
		if (command.type != SyncedCommandType::launch && !isAdded) { return; }
		isHandled = true;

		SimpleMath::Vector3 velocity = command.getVector3(1);
		lockOrThrow(getObjectPhysicsWeak, getObjectPhysics);
		auto* currentVelocityMutable = getObjectPhysics->getObjectVelocityMutable(command.getArg<Datum>(0));
		*currentVelocityMutable = isAdded ? *currentVelocityMutable + velocity : velocity;

		lockOrThrow(messagesGUIWeak, messagesGUI);
		messagesGUI->addMessage(std::format("Launching with {}velocity {:.2f}, {:.2f}, {:.2f}", isAdded ? "added " : "", velocity.x, velocity.y, velocity.z));
	}


public:
	ForceLaunchSimple(GameState game, IDIContainer& dicon)
		: mGame(game),
		settingsWeak(dicon.Resolve<SettingsStateAndEvents>()),
		mForceLaunchEventCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->forceLaunchEvent, [this]() {onForceLaunchEvent(); }),
		syncedCommandCallback(dicon.Resolve<SettingsStateAndEvents>().lock()->syncedCommandEvent, [this](GameState g, const SyncedCommand& command, bool& isHandled) { onSyncedCommand(g, command, isHandled); }),
		mccStateHookWeak(dicon.Resolve<IMCCStateHook>()),
		messagesGUIWeak(dicon.Resolve<IMessagesGUI>()),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>()),
		getPlayerDatumWeak(resolveDependentCheat(GetPlayerDatum)),
		getObjectPhysicsWeak(resolveDependentCheat(GetObjectPhysics))
	{


		try
		{
			getPlayerViewAngleWeak = resolveDependentCheat(GetPlayerViewAngle);
		}
		catch (HCMInitException ex)
		{
			PLOG_ERROR << "Could not resolve getPlayerViewAngleWeak: " << ex.what();
		}

		//try
		//{
		//	unfreezeObjectPhysicsWeak = resolveDependentCheat(UnfreezeObjectPhysics);
		//}
		//catch (HCMInitException ex)
		//{
		//	PLOG_ERROR << "Could not resolve unfreezeObjectPhysicsWeak: " << ex.what();
		//}
	}

	void requestLaunchRelativeToPlayer(SimpleMath::Vector3 coords, Datum datumToLaunch); // throws HCMRuntimes
};




ForceLaunch::ForceLaunch(GameState gameImpl, IDIContainer& dicon)
{
	pimpl = std::make_unique<ForceLaunchSimple>(gameImpl, dicon);
}

ForceLaunch::~ForceLaunch() = default;




void ForceLaunchSimple::requestLaunchRelativeToPlayer(SimpleMath::Vector3 coords, Datum datumToLaunch) // throws HCMRuntimes
{
	lockOrThrow(settingsWeak, settings);
	if (!getPlayerViewAngleWeak.has_value()) throw HCMRuntimeException("could not resolve getPlayerViewAngleWeak");

	lockOrThrow(getPlayerViewAngleWeak.value(), getPlayerViewAngle);

	auto playerViewAngle = getPlayerViewAngle->getPlayerViewAngle();

	// now let's do some math to figure out what the added velocity should be
	SimpleMath::Vector3 normalisedLookDirForward =
	{
		std::cos(playerViewAngle.y) * std::cos(playerViewAngle.x),
		std::cos(playerViewAngle.y) * std::sin(playerViewAngle.x),
		std::sin(playerViewAngle.y) 
	};

	normalisedLookDirForward.Normalize();

	if (settings->forceLaunchForwardIgnoreZ->GetValue())
	{
		// need to renormalise the lookDir without the z value;
		float totalLookMagnitude = std::abs(normalisedLookDirForward.x) + std::abs(normalisedLookDirForward.y);
		float renormalisationFactor = 1 / totalLookMagnitude;
		normalisedLookDirForward.x *= renormalisationFactor;
		normalisedLookDirForward.y *= renormalisationFactor;
		normalisedLookDirForward.z = 0;
	}

	auto normalisedLookDirRight = SimpleMath::Vector3::Distance(SimpleMath::Vector3::UnitZ, normalisedLookDirForward) < 0.001 // gimbal lock check
		? SimpleMath::Vector3::UnitX // choose an arbitary xy angle as our right vec to avoid gimbal lock
		: normalisedLookDirForward.Cross(SimpleMath::Vector3::UnitZ);

	normalisedLookDirRight.Normalize();

	auto normalisedLookDirUp = normalisedLookDirRight.Cross(normalisedLookDirForward);

	normalisedLookDirUp.Normalize();

	SimpleMath::Vector3 addedVelocity = (normalisedLookDirForward * coords.x) // forward component of user input
		+ (normalisedLookDirRight * coords.y) // right component of user input
		+ (normalisedLookDirUp * coords.z); // up component of user input

	settings->syncedCommandRequestEvent->operator()(mGame, SyncedCommand::make(SyncedCommandType::launchBy, datumToLaunch, addedVelocity));
}
