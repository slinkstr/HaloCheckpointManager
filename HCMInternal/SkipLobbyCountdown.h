#pragma once
#include "pch.h"
#include "IOptionalCheat.h"
#include "GameState.h"
#include "DIContainer.h"
#include "PointerDataStore.h"
#include "MultilevelPointer.h"
#include "ModuleHook.h"
#include "SettingsStateAndEvents.h"
#include "RuntimeExceptionHandler.h"

class SkipLobbyCountdownImpl
{
private:
	std::shared_ptr<MultilevelPointer>       matchStartingTimer;
	std::unique_ptr<ModulePatch>             matchStartingTimerStorePatch;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;
	std::shared_ptr<BinarySetting<bool>>     skipLobbyCountdownToggle;
	ScopedCallback<ToggleEvent>              toggleCallback;
	std::optional<float>                     originalDuration;

	void writeDuration(float duration)
	{
		if (!matchStartingTimer->writeData(&duration)) throw HCMRuntimeException(std::format("Could not write matchStartingTimer: {}", MultilevelPointer::GetLastError()));
	}

	void enable()
	{
		matchStartingTimerStorePatch->setWantsToBeAttached(true);
		if (!matchStartingTimerStorePatch->isHookInstalled()) throw HCMRuntimeException("Could not patch matchStartingTimerStore");

		float currentDuration;
		if (!matchStartingTimer->readData(&currentDuration)) throw HCMRuntimeException(std::format("Could not read matchStartingTimer: {}", MultilevelPointer::GetLastError()));
		originalDuration = currentDuration;
		writeDuration(0.f);
	}

	void disable()
	{
		if (originalDuration.has_value())
		{
			writeDuration(originalDuration.value());
			originalDuration.reset();
		}
		matchStartingTimerStorePatch->setWantsToBeAttached(false);
	}

	void onToggle(bool& newValue)
	{
		try
		{
			if (newValue)
			{
				enable();
			}
			else
			{
				disable();
			}
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
			if (newValue)
			{
				matchStartingTimerStorePatch->setWantsToBeAttached(false);
				originalDuration.reset();
				// Set directly: UpdateValueWithInput would re-fire this callback while its non-recursive mutex is held.
				skipLobbyCountdownToggle->GetValueDisplay() = false;
				skipLobbyCountdownToggle->GetValue()        = false;
			}
		}
	}

public:
	SkipLobbyCountdownImpl(IDIContainer& dicon)
		: runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>().lock()),
		skipLobbyCountdownToggle(dicon.Resolve<SettingsStateAndEvents>().lock()->skipLobbyCountdownToggle),
		toggleCallback(skipLobbyCountdownToggle->valueChangedEvent, [this](bool& n) { onToggle(n); })
	{
		auto ptr = dicon.Resolve<PointerDataStore>().lock();
		matchStartingTimer = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(matchStartingTimer));
		auto matchStartingTimerStore = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(matchStartingTimerStore));
		matchStartingTimerStorePatch = ModulePatch::make(L"main", matchStartingTimerStore, std::vector<byte>(8, 0x90));

		if (skipLobbyCountdownToggle->GetValue())
		{
			bool enabled = true;
			onToggle(enabled);
		}
	}

	~SkipLobbyCountdownImpl()
	{
		if (originalDuration.has_value())
		{
			float duration = originalDuration.value();
			matchStartingTimer->writeData(&duration);
		}
	}
};

class SkipLobbyCountdown : public IOptionalCheat
{
private:
	static inline std::unique_ptr<SkipLobbyCountdownImpl> impl;
	static inline std::mutex implConstructionCheck;

public:
	SkipLobbyCountdown(GameState game, IDIContainer& dicon)
	{
		std::lock_guard<std::mutex> lock(implConstructionCheck);
		if (!impl)
		{
			impl = std::make_unique<SkipLobbyCountdownImpl>(dicon);
		}
	}

	~SkipLobbyCountdown()
	{
		impl.reset();
	}

	std::string_view getName() override { return nameof(SkipLobbyCountdown); }
};
