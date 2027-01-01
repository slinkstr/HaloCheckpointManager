#pragma once
#include "pch.h"
#include "SettingsStateAndEvents.h"

// Routes the *RequestEvents fired by the GUI, hotkeys and cheats to the events that apply them.
class FeatureSync
{
private:
	std::vector<std::unique_ptr<ScopedCallback<ActionEvent>>> requestCallbacks;
	std::unique_ptr<ScopedCallback<SyncedCommandRequestEvent>> commandRequestCallback;

	void routeRequest(std::shared_ptr<ActionEvent> requestEvent, std::shared_ptr<ActionEvent> applyEvent);
	static void applySyncedCommand(SettingsStateAndEvents& settings, GameState game, const SyncedCommand& command); // throws HCMRuntimes

public:
	explicit FeatureSync(std::shared_ptr<SettingsStateAndEvents> settings);
	~FeatureSync();
};
