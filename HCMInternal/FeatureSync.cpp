#include "pch.h"
#include "FeatureSync.h"

FeatureSync::FeatureSync(std::shared_ptr<SettingsStateAndEvents> settings)
{
	routeRequest(settings->forceCheckpointRequestEvent    , settings->forceCheckpointEvent);
	routeRequest(settings->forceRevertRequestEvent        , settings->forceRevertEvent);
	routeRequest(settings->forceDoubleRevertRequestEvent  , settings->forceDoubleRevertEvent);
	routeRequest(settings->forceMissionRestartRequestEvent, settings->forceMissionRestartEvent);

	commandRequestCallback = std::make_unique<ScopedCallback<SyncedCommandRequestEvent>>(settings->syncedCommandRequestEvent, [settings](GameState game, const SyncedCommand& command)
		{
			applySyncedCommand(*settings, game, command);
		});
}

void FeatureSync::applySyncedCommand(SettingsStateAndEvents& settings, GameState game, const SyncedCommand& command)
{
	bool isHandled = false;
	settings.syncedCommandEvent->operator()(game, command, isHandled);
	if (!isHandled) { throw HCMRuntimeException(std::format("{} is not available in {}", command.getName(), game.toString())); }
}

void FeatureSync::routeRequest(std::shared_ptr<ActionEvent> requestEvent, std::shared_ptr<ActionEvent> applyEvent)
{
	requestCallbacks.push_back(std::make_unique<ScopedCallback<ActionEvent>>(requestEvent, [applyEvent]() { applyEvent->operator()(); }));
}

FeatureSync::~FeatureSync() = default;
