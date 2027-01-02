#pragma once
#include "IOptionalCheat.h"
#include "DIContainer.h"
#include "GameState.h"
#include "Datum.h"
class GetPlayerDatum : public IOptionalCheat
{
public:
	class IGetPlayerDatumImpl {
	public:
		virtual Datum getPlayerDatum() = 0;
		virtual std::vector<Datum> getAllPlayerDatums() = 0;
	};

private:
	std::unique_ptr<IGetPlayerDatumImpl> pimpl;

public:
	GetPlayerDatum(GameState game, IDIContainer& dicon);
	~GetPlayerDatum();

	// The player of this PC, so a different one on every PC in co-op. Without a known player record layout it can be the host's.
	// Null if it cannot be told. Never throws, because a trigger check hook that fails changes the game's result and desyncs co-op.
	Datum getPlayerDatum() { return pimpl->getPlayerDatum(); }

	// Every living player, the same on every PC. Only one player in games without a known player record layout.
	std::vector<Datum> getAllPlayerDatums() { return pimpl->getAllPlayerDatums(); } // throws HCMRuntimes

	virtual std::string_view getName() override { return nameof(GetPlayerDatum); }
};

