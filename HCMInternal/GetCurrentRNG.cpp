#include "pch.h"
#include "GetCurrentRNG.h"
#include "MultilevelPointer.h"
#include "PointerDataStore.h"
class GetCurrentRNG::GetCurrentRNGImpl
{
private:
	//data
	std::shared_ptr<MultilevelPointer> currentRNG;
	std::shared_ptr<MultilevelPointer> currentRNGSeed;
	std::shared_ptr<MultilevelPointer> currentNonSimRNG;

	static std::shared_ptr<MultilevelPointer> getOptionalPointer(std::shared_ptr<PointerDataStore> ptr, std::string name, GameState game)
	{
		try
		{
			return ptr->getData<std::shared_ptr<MultilevelPointer>>(name, game);
		}
		catch (HCMInitException ex)
		{
			PLOG_ERROR << "GetCurrentRNG: no pointer data for " << name << ": " << ex.what();
			return nullptr;
		}
	}

	static DWORD readPointer(const std::shared_ptr<MultilevelPointer>& pointer, std::string_view name)
	{
		if (!pointer)
		{
			throw HCMRuntimeException(std::format("{} is not supported on this game version", name));
		}
		DWORD value;
		if (!pointer->readData(&value))
		{
			throw HCMRuntimeException(std::format("Could not read {}: {}", name, MultilevelPointer::GetLastError()));
		}
		return value;
	}

public:
	GetCurrentRNGImpl(GameState game, IDIContainer& dicon)
	{
		auto ptr         = dicon.Resolve<PointerDataStore>().lock();
		currentRNG       = ptr->getData<std::shared_ptr<MultilevelPointer>>(nameof(currentRNG), game);
		currentRNGSeed   = getOptionalPointer(ptr, nameof(currentRNGSeed), game);
		currentNonSimRNG = getOptionalPointer(ptr, nameof(currentNonSimRNG), game);
	}

	DWORD getCurrentRNG()       { return readPointer(currentRNG, nameof(currentRNG)); }
	DWORD getCurrentRNGSeed()   { return readPointer(currentRNGSeed, nameof(currentRNGSeed)); }
	DWORD getCurrentNonSimRNG() { return readPointer(currentNonSimRNG, nameof(currentNonSimRNG)); }

	// The LCG has full period mod 2^32, so state mod 2^(k+1) depends only on the step count mod 2^(k+1):
	// the step count is recovered one bit at a time by jumping 2^k steps whenever bit k of the states differs.
	static uint32_t stepsBetween(uint32_t from, uint32_t to)
	{
		uint32_t steps          = 0;
		uint32_t state          = from;
		uint32_t jumpMultiplier = 0x19660D;
		uint32_t jumpIncrement  = 0x3C6EF35F;
		for (int bitIndex = 0; bitIndex < 32; bitIndex++)
		{
			const uint32_t bit = 1u << bitIndex;
			if ((state ^ to) & bit)
			{
				state = state * jumpMultiplier + jumpIncrement;
				steps |= bit;
			}
			jumpIncrement  = jumpIncrement * (jumpMultiplier + 1);
			jumpMultiplier = jumpMultiplier * jumpMultiplier;
		}
		return steps;
	}

	uint32_t getRNGStepsSinceSeed() { return stepsBetween(getCurrentRNGSeed(), getCurrentRNG()); }

	~GetCurrentRNGImpl()
	{
		PLOG_DEBUG << "~GetCurrentRNGImpl";
	}
};

GetCurrentRNG::GetCurrentRNG(GameState game, IDIContainer& dicon) : pimpl(std::make_unique<GetCurrentRNG::GetCurrentRNGImpl>(game, dicon)) {}
GetCurrentRNG::~GetCurrentRNG() { PLOG_DEBUG << "~" << getName(); }
DWORD GetCurrentRNG::getCurrentRNG()       { return pimpl->getCurrentRNG(); }
DWORD GetCurrentRNG::getCurrentRNGSeed()   { return pimpl->getCurrentRNGSeed(); }
DWORD GetCurrentRNG::getCurrentNonSimRNG() { return pimpl->getCurrentNonSimRNG(); }
uint32_t GetCurrentRNG::getRNGStepsSinceSeed() { return pimpl->getRNGStepsSinceSeed(); }
