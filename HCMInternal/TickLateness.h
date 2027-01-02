#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>

// How many ticks behind this PC another player's messages arrive: the lead that a command from that player needs.
class TickLateness
{
private:
	static constexpr uint64_t kKeptMs   = 5000;
	static constexpr uint64_t kSettleMs = 1000; // around a mission start or a revert the PCs are far apart for a moment

	struct Sample
	{
		uint64_t measuredMs;
		uint32_t lateTicks;
	};

	std::deque<Sample> samples;
	uint64_t settledMs = 0;

public:
	void discard(uint64_t now)
	{
		samples.clear();
		settledMs = now + kSettleMs;
	}

	// runningMs: time that only passes while the game runs, so that a pause does not use up the measurements
	void add(uint32_t ownTick, uint32_t senderTick, uint64_t now, uint64_t runningMs)
	{
		if (now < settledMs) { return; }
		std::erase_if(samples, [runningMs](const Sample& sample) { return runningMs > sample.measuredMs + kKeptMs; });
		samples.push_back({ runningMs, ownTick > senderTick ? ownTick - senderTick : 0 });
	}

	std::optional<uint32_t> getWorst(uint64_t runningMs) const
	{
		std::optional<uint32_t> worst;
		for (const auto& sample : samples)
		{
			if (runningMs <= sample.measuredMs + kKeptMs) { worst = std::max(worst.value_or(0), sample.lateTicks); }
		}
		return worst;
	}
};

// lateTicks: how late this PC's messages arrive at a player, nullopt while that is not known
inline uint32_t getCommandLeadTicks(std::optional<uint32_t> lateTicks, double ticksPerRealSecond)
{
	static constexpr double kBufferSeconds  = 0.08; // covers packets that are later than any measured one, and is the minimum
	static constexpr double kUnknownSeconds = 1;
	double leadTicks = lateTicks ? *lateTicks + kBufferSeconds * ticksPerRealSecond : kUnknownSeconds * ticksPerRealSecond;
	return (uint32_t)std::min(std::ceil(leadTicks), (double)UINT32_MAX); // lateTicks can be anything, it comes from another player
}
