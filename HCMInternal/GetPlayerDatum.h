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

	// In co-op this is the host's player on every PC.
	Datum getPlayerDatum() { return pimpl->getPlayerDatum(); }

	// Every living player, the same on every PC. Only getPlayerDatum() in games without a known player record layout.
	std::vector<Datum> getAllPlayerDatums() { return pimpl->getAllPlayerDatums(); } // throws HCMRuntimes

	virtual std::string_view getName() override { return nameof(GetPlayerDatum); }
};

