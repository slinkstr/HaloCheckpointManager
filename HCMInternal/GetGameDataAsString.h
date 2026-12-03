#pragma once
#include "pch.h"
#include "GameState.h"
#include "GetAggroData.h"
#include "GetNextObjectDatum.h"
#include "GetCurrentRNG.h"
#include "GetCurrentBSP.h"
#include "GetCurrentBSPSet.h"

template <GameState::Value gameT>
class GetGameDataAsString
{
private:
	std::string dataStringA = "I have a big butt and my butt smells and I like to kiss my own butt";
	std::string dataStringB = "";

public:
	std::string_view getDataString(bool useDataStringA) { return useDataStringA ? dataStringA : dataStringB; }

	// setup stringstream formatting flags and preallocate some memory
	std::ostringstream ss = (static_cast<std::ostringstream&&>(std::ostringstream{} << std::setprecision(6) << std::fixed << std::showpos << std::string(200, '\0')));
	void updateGameData(bool useDataStringA, int gameTick)
	{
		ss.str("");


		if (showGameTick)
		{
			ss << std::noshowpos << std::dec << "Gametick: " << gameTick << std::showpos << std::hex << std::endl;
		}

		if (getAggroDataOptionalWeak.has_value())
		{
			lockOrThrow(getAggroDataOptionalWeak.value(), getAggroData);
			const auto currentAggroData = getAggroData->getAggroData();


			constexpr float gameTickRate = gameT == GameState::Value::Halo1 ? 30.f : 60.f;

			float decayTimerInSeconds = currentAggroData.aggroDecayTimer == 0 ? 0.f : ((float)currentAggroData.aggroDecayTimer / gameTickRate);

			ss << "Aggro Level: " << currentAggroData.aggroLevel << std::endl;
			ss << "Aggro Decay Timer: " << std::format("{:.2f}", decayTimerInSeconds) << "s" << std::endl;
			ss << "Player Has Aggro: " << (currentAggroData.playerHasAggro ? "True" : "False") << std::endl;
				 
		}

		if (getCurrentBSPOptionalWeak.has_value())
		{
			lockOrThrow(getCurrentBSPOptionalWeak.value(), getCurrentBSP);
			const auto currentBSP = getCurrentBSP->getCurrentBSP();
			ss << "BSP Index: " << currentBSP << std::endl;
		}

		if (getCurrentBSPSetOptionalWeak.has_value())
		{
			lockOrThrow(getCurrentBSPSetOptionalWeak.value(), getCurrentBSPSet);
			const auto currentBSPSet = getCurrentBSPSet->getCurrentBSPSet();


			ss << "BSP Set: " << currentBSPSet.to_string().substr(currentBSPSet.to_string().find('1')) << std::endl;

		}

		if (getNextObjectDatumOptionalWeak.has_value())
		{
			lockOrThrow(getNextObjectDatumOptionalWeak.value(), getNextObjectDatum);
			ss << "Next Object Datum: " << getNextObjectDatum->getNextObjectDatum() << std::endl;

		}

		if (getCurrentRNGSeedOptionalWeak.has_value() || getCurrentRNGOptionalWeak.has_value() || getRNGStepsOptionalWeak.has_value() || getCurrentNonSimRNGOptionalWeak.has_value())
		{
			ss << "RNG Data: " << std::endl;
		}

		if (getCurrentRNGSeedOptionalWeak.has_value())
		{
			lockOrThrow(getCurrentRNGSeedOptionalWeak.value(), getCurrentRNG);
			ss << std::format(" Seed: 0x{:08X}", getCurrentRNG->getCurrentRNGSeed()) << std::endl;
		}

		if (getCurrentRNGOptionalWeak.has_value())
		{
			lockOrThrow(getCurrentRNGOptionalWeak.value(), getCurrentRNG);
			ss << std::format(" Value: 0x{:08X}", getCurrentRNG->getCurrentRNG()) << std::endl;
		}

		if (getRNGStepsOptionalWeak.has_value())
		{
			lockOrThrow(getRNGStepsOptionalWeak.value(), getCurrentRNG);
			const uint32_t rngSteps = getCurrentRNG->getRNGStepsSinceSeed();
			const bool previousTickKnown = lastRNGStepsTick.has_value() && lastRNGStepsTick.value() + 1 == gameTick;
			const std::string stepsLastTick = previousTickKnown ? std::format("+{}", rngSteps - lastRNGSteps) : "+?";
			ss << std::format(" Steps: {} ({})", rngSteps, stepsLastTick) << std::endl;
			lastRNGSteps     = rngSteps;
			lastRNGStepsTick = gameTick;
		}

		if (getCurrentNonSimRNGOptionalWeak.has_value())
		{
			lockOrThrow(getCurrentNonSimRNGOptionalWeak.value(), getCurrentRNG);
			ss << std::format(" Non-sim Value: 0x{:08X}", getCurrentRNG->getCurrentNonSimRNG()) << std::endl;
		}




		if (useDataStringA)
		{
			dataStringA = ss.str();
		}
		else
		{
			dataStringB = ss.str();
		}
	}

	// optional injected services

	std::optional<std::weak_ptr<GetAggroData>> getAggroDataOptionalWeak;
	std::optional<std::weak_ptr<GetNextObjectDatum>> getNextObjectDatumOptionalWeak;
	std::optional<std::weak_ptr<GetCurrentRNG>> getCurrentRNGOptionalWeak = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentRNG>> getCurrentRNGSeedOptionalWeak = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentRNG>> getCurrentNonSimRNGOptionalWeak = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentRNG>> getRNGStepsOptionalWeak = std::nullopt;
	uint32_t lastRNGSteps = 0;
	std::optional<int> lastRNGStepsTick = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentBSP>> getCurrentBSPOptionalWeak = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentBSPSet>> getCurrentBSPSetOptionalWeak = std::nullopt;
	bool showGameTick = false;
};



