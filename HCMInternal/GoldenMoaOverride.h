#pragma once
#include "pch.h"
#include "GameState.h"
#include "IOptionalCheat.h"
#include "DIContainer.h"

class GoldenMoaOverride : public IOptionalCheat
{
public:
	GoldenMoaOverride(GameState game, IDIContainer& dicon);
	~GoldenMoaOverride();

	virtual std::string_view getName() override { return nameof(GoldenMoaOverride); }
};
