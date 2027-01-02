#pragma once
#include "pch.h"
#include "PointerDataStore.h"
#include "IMessagesGUI.h"
#include "SettingsStateAndEvents.h"
#include "IMCCStateHook.h"
#include "GameTickEventHook.h"

// Syncs HCM commands between co-op players over the connections of MCC's games.
// Commands carry a target game tick so every peer applies them on the same tick.
// Always owns the *RequestEvent routing: without peers, or when sync is unavailable
// for this MCC version, requests are applied locally right away.
class FeatureSync
{
public:
	using GameTickEventHooks = std::map<GameState::Value, std::shared_ptr<GameTickEventHook>>;

private:
	class FeatureSyncImpl;
	std::unique_ptr<FeatureSyncImpl> pimpl;
	std::vector<std::unique_ptr<ScopedCallback<ActionEvent>>> requestCallbacks;
	std::unique_ptr<ScopedCallback<SyncedCommandRequestEvent>> commandRequestCallback;

	void routeRequest(std::shared_ptr<ActionEvent> requestEvent, std::shared_ptr<ActionEvent> applyEvent, std::string applyEventName);
	static void applySyncedCommand(SettingsStateAndEvents& settings, GameState game, const SyncedCommand& command); // throws HCMRuntimes

public:
	FeatureSync(std::shared_ptr<PointerDataStore> ptr, std::shared_ptr<IMessagesGUI> mes, std::shared_ptr<SettingsStateAndEvents> settings, std::shared_ptr<IMCCStateHook> mccStateHook, const GameTickEventHooks& gameTickEventHooks);
	~FeatureSync();
};
