#pragma once
#include "pch.h"
#include "GameState.h"
#include "GetAggroData.h"
#include "GetNextObjectDatum.h"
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

		return ss.str();
	}

	// optional injected services

	std::optional<std::weak_ptr<GetAggroData>> getAggroDataOptionalWeak;
	std::optional<std::weak_ptr<GetNextObjectDatum>> getNextObjectDatumOptionalWeak;
	std::optional<std::weak_ptr<GetCurrentBSP>> getCurrentBSPOptionalWeak = std::nullopt;
	std::optional<std::weak_ptr<GetCurrentBSPSet>> getCurrentBSPSetOptionalWeak = std::nullopt;
	bool showGameTick = false;
};



