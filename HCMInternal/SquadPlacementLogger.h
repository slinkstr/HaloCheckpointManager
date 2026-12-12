#pragma once
#include "pch.h"
#include "IOptionalCheat.h"
#include "GameState.h"
#include "DIContainer.h"

class SquadPlacementLoggerImplUntemplated { public: virtual ~SquadPlacementLoggerImplUntemplated() = default; };
class SquadPlacementLogger : public IOptionalCheat
{
private:
	std::unique_ptr<SquadPlacementLoggerImplUntemplated> pimpl;

public:
	SquadPlacementLogger(GameState gameImpl, IDIContainer& dicon);
	~SquadPlacementLogger();

	std::string_view getName() override { return nameof(SquadPlacementLogger); }
};
