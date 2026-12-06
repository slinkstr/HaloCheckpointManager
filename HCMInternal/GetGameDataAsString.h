#pragma once
#include "pch.h"
#include "GameState.h"
#include "GetAggroData.h"
#include "GetNextObjectDatum.h"
#include "GetCurrentRNG.h"
#include "GetCurrentBSP.h"
#include "GetCurrentBSPSet.h"
#include "FormatOrWaiting.h"

template <GameState::Value gameT>
class GetGameDataAsString
{
public:
	// setup stringstream formatting flags and preallocate some memory
	std::ostringstream ss = (static_cast<std::ostringstream&&>(std::ostringstream{} << std::setprecision(6) << std::fixed << std::showpos << std::string(200, '\0')));
	std::string buildDataString(int gameTick)
	{
		ss.str("");


		if (showGameTick)
		{
			ss << std::noshowpos << std::dec << "Gametick: " << gameTick << std::showpos << std::hex << std::endl;
		}

		if (getAggroDataOptionalWeak.has_value())
		{
			constexpr float gameTickRate = gameT == GameState::Value::Halo1 ? 30.f : 60.f;

			ss << "Aggro Level: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getAggroDataOptionalWeak.value(), getAggroData);
				o << getAggroData->getAggroData().aggroLevel;
			}) << std::endl;
			ss << "Aggro Decay Timer: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getAggroDataOptionalWeak.value(), getAggroData);
				const auto currentAggroData = getAggroData->getAggroData();
				o << std::format("{:.2f}", currentAggroData.aggroDecayTimer == 0 ? 0.f : ((float)currentAggroData.aggroDecayTimer / gameTickRate)) << "s";
			}) << std::endl;
			ss << "Player Has Aggro: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getAggroDataOptionalWeak.value(), getAggroData);
				o << (getAggroData->getAggroData().playerHasAggro ? "True" : "False");
			}) << std::endl;
		}

		if (getCurrentBSPOptionalWeak.has_value())
		{
			ss << "BSP Index: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getCurrentBSPOptionalWeak.value(), getCurrentBSP);
				o << getCurrentBSP->getCurrentBSP();
			}) << std::endl;
		}

		if (getCurrentBSPSetOptionalWeak.has_value())
		{


			ss << "BSP Set: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getCurrentBSPSetOptionalWeak.value(), getCurrentBSPSet);
				const auto currentBSPSet = getCurrentBSPSet->getCurrentBSPSet();
				o << currentBSPSet.to_string().substr(currentBSPSet.to_string().find('1'));
			}) << std::endl;

		}

		if (getNextObjectDatumOptionalWeak.has_value())
		{
			ss << "Next Object Datum: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getNextObjectDatumOptionalWeak.value(), getNextObjectDatum);
				o << getNextObjectDatum->getNextObjectDatum();
			}) << std::endl;

		}

		if (getCurrentRNGSeedOptionalWeak.has_value() || getCurrentRNGOptionalWeak.has_value() || getRNGStepsOptionalWeak.has_value() || getCurrentNonSimRNGOptionalWeak.has_value())
		{
			ss << "RNG Data: " << std::endl;
		}

		if (getCurrentRNGSeedOptionalWeak.has_value())
		{
			ss << " Seed: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getCurrentRNGSeedOptionalWeak.value(), getCurrentRNG);
				o << std::format("0x{:08X}", getCurrentRNG->getCurrentRNGSeed());
			}) << std::endl;
		}

		if (getCurrentRNGOptionalWeak.has_value())
		{
			ss << " Value: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getCurrentRNGOptionalWeak.value(), getCurrentRNG);
				o << std::format("0x{:08X}", getCurrentRNG->getCurrentRNG());
			}) << std::endl;
		}

		if (getRNGStepsOptionalWeak.has_value())
		{
			ss << " Steps: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getRNGStepsOptionalWeak.value(), getCurrentRNG);
				const uint32_t rngSteps = getCurrentRNG->getRNGStepsSinceSeed();
				const bool previousTickKnown = lastRNGStepsTick.has_value() && lastRNGStepsTick.value() + 1 == gameTick;
				const std::string stepsLastTick = previousTickKnown ? std::format("+{}", rngSteps - lastRNGSteps) : "+?";
				o << std::format("{} ({})", rngSteps, stepsLastTick);
				lastRNGSteps     = rngSteps;
				lastRNGStepsTick = gameTick;
			}) << std::endl;
		}

		if (getCurrentNonSimRNGOptionalWeak.has_value())
		{
			ss << " Non-sim Value: " << formatOrWaiting(ss, true, [&](std::ostream& o) {
				lockOrThrow(getCurrentNonSimRNGOptionalWeak.value(), getCurrentRNG);
				o << std::format("0x{:08X}", getCurrentRNG->getCurrentNonSimRNG());
			}) << std::endl;
		}

		return ss.str();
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



