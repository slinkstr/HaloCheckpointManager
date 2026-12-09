#pragma once
#include "pch.h"
#include "IOptionalCheat.h"
#include "GameState.h"
#include "DIContainer.h"


class InjectRngSeedImplUntemplated { public: virtual ~InjectRngSeedImplUntemplated() = default; };
class InjectRngSeed : public IOptionalCheat
{
private:
	std::unique_ptr<InjectRngSeedImplUntemplated> pimpl;

public:
	InjectRngSeed(GameState gameImpl, IDIContainer& dicon);
	~InjectRngSeed();

	std::string_view getName() override { return nameof(InjectRngSeed); }
};
