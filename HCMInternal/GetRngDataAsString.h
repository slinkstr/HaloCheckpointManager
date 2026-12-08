#pragma once
#include "pch.h"
#include "GetCurrentRNG.h"
#include "FormatOrWaiting.h"

class GetRngDataAsString
{
public:
	std::ostringstream ss;
	std::string buildDataString(int gameTick)
	{
		ss.str("");

		ss << "RNG Data: " << std::endl;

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
/**/			PLOG_INFO << std::format("DEBUG-RNGTICK tick {} value 0x{:08X} steps {} delta {} nonsim 0x{:08X}", gameTick, getCurrentRNG->getCurrentRNG(), rngSteps, stepsLastTick, getCurrentRNG->getCurrentNonSimRNG());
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

	std::optional<std::weak_ptr<GetCurrentRNG>> getCurrentRNGOptionalWeak         = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentRNG>> getCurrentRNGSeedOptionalWeak     = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentRNG>> getCurrentNonSimRNGOptionalWeak   = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentRNG>> getRNGStepsOptionalWeak           = std::nullopt;
	uint32_t lastRNGSteps                                                         = 0;
	std::optional<int> lastRNGStepsTick                                           = std::nullopt;
};
