#pragma once
#include <algorithm>
#include <deque>
#include <set>
#include <utility>
#include "SyncMessage.h"
#include "TickLateness.h"

enum class SyncPlayerStatus { synced, loading, atMenu, waitingForMission, interrupted, noHcm, otherVersion };

// What is known about another player in the session. Like SyncMessage.h without any dependency on the game or MCC.
class SyncPlayer
{
private:
	static constexpr uint64_t kInterruptedAfterMs = 500;
	static constexpr uint64_t kForgetHcmAfterMs   = 10000;
	static constexpr size_t   kRoundTripSamples   = 50;
	static constexpr uint64_t kSeqWindow          = 256;

	std::optional<uint32_t> rosterTag;
	std::optional<uint32_t> messageTag;
	bool hasOtherVersion   = false;
	bool wasInMission      = false;
	bool hasLeft           = false;
	uint64_t lastMessageMs = 0;

	SyncPlayerState state    = SyncPlayerState::off;
	uint64_t lastPingSeq     = 0;
	uint64_t lastPingMs      = 0;
	uint64_t lastAnsweredSeq = 0;
	std::deque<uint64_t> roundTripsMs;

	uint32_t lastPingTick = 0;
	TickLateness lateness;                     // of this player's pings
	std::optional<uint32_t> reportedLateTicks; // of this PC's pings at this player

	uint64_t highestSeq = 0;
	std::set<uint64_t> recentSequences;

public:
	uint64_t newestAskSeq = 0;
	std::optional<bool> askAnswer; // of this HCM to the newest ASK, empty while it still prepares

	void setRosterTag(uint32_t tag) { rosterTag = tag; }

	// Anyone can send a wrong tag, so the one from MCC's roster is preferred.
	std::optional<uint32_t> getTag() const { return rosterTag ? rosterTag : messageTag; }

	void onMessage(uint32_t tag, uint64_t now)
	{
		messageTag      = tag;
		lastMessageMs   = now;
		hasOtherVersion = false;
	}

	// Returns whether that is new.
	bool onOtherVersion() { return !std::exchange(hasOtherVersion, true); }

	// Returns false for a ping that is older than the newest one.
	bool onPing(SyncPlayerState newState, uint64_t seq, uint64_t now, bool isSelfInMission)
	{
		if (seq <= lastPingSeq) { return false; }
		lastPingSeq = seq;
		lastPingMs  = now;
		state       = newState;

		if (state == SyncPlayerState::mission && isSelfInMission) { wasInMission = true; }
		if (state == SyncPlayerState::mission || state == SyncPlayerState::loading) { hasLeft = false; }
		// Only believed from players seen in this mission: anyone else may still be loading into it.
		if (state == SyncPlayerState::menu && wasInMission) { hasLeft = true; }
		return true;
	}

	// For the tick of a ping that onPing accepted. Not while this PC is paused: everyone stands on the same tick then.
	void measureLateness(uint32_t pingTick, uint32_t ownTick, bool isRunning, uint64_t now, uint64_t runningMs)
	{
		bool hasJumped = pingTick < lastPingTick || lastPingTick == 0;
		lastPingTick   = pingTick;
		if (hasJumped) { lateness.discard(now); }
		if (pingTick == 0 || ownTick == 0 || !isRunning) { return; }
		lateness.add(ownTick, pingTick, now, runningMs);
	}

	void discardLateness(uint64_t now)
	{
		lateness.discard(now);
		reportedLateTicks.reset();
	}

	std::optional<uint32_t> getReportedLateTicks() const { return reportedLateTicks; }

	void onPingAnswer(uint64_t seq, uint64_t roundTripMs, std::optional<uint32_t> lateTicks)
	{
		reportedLateTicks = lateTicks;
		if (seq <= lastAnsweredSeq) { return; }
		lastAnsweredSeq = seq;
		roundTripsMs.push_back(roundTripMs);
		if (roundTripsMs.size() > kRoundTripSamples) { roundTripsMs.pop_front(); }
	}

	// Commands are sent many times with the same number. Returns whether this is the first copy.
	bool markSequenceSeen(uint64_t seq)
	{
		if (highestSeq >= kSeqWindow && seq <= highestSeq - kSeqWindow) { return false; }
		if (!recentSequences.insert(seq).second) { return false; }

		highestSeq = std::max(highestSeq, seq);
		if (highestSeq >= kSeqWindow) { recentSequences.erase(recentSequences.begin(), recentSequences.upper_bound(highestSeq - kSeqWindow)); }
		return true;
	}

	void onMissionEnded()
	{
		wasInMission = false;
		hasLeft      = false;
	}

	bool hasLeftMission() const { return hasLeft; }

	// A player without HCM never reads the packets, so they pile up there and have to stay few.
	bool isHcmKnown(uint64_t now) const { return lastMessageMs != 0 && now < lastMessageMs + kForgetHcmAfterMs; }

	std::optional<SyncPing::Answer> makePingAnswer(uint64_t peerId, uint64_t now, uint64_t runningMs) const
	{
		if (lastPingMs == 0) { return std::nullopt; }
		return SyncPing::Answer{ peerId, lastPingSeq, (uint32_t)(now - lastPingMs), lateness.getWorst(runningMs) };
	}

	std::optional<uint64_t> getRoundTripMs() const
	{
		if (roundTripsMs.empty()) { return std::nullopt; }
		return *std::max_element(roundTripsMs.begin(), roundTripsMs.end());
	}

	SyncPlayerStatus getStatus(uint64_t now) const
	{
		if (hasOtherVersion)                                 { return SyncPlayerStatus::otherVersion; }
		if (hasLeft)                                         { return SyncPlayerStatus::atMenu; }
		if (lastPingMs == 0 || state == SyncPlayerState::off) { return SyncPlayerStatus::noHcm; }
		if (now >= lastPingMs + kInterruptedAfterMs)         { return SyncPlayerStatus::interrupted; }
		if (state == SyncPlayerState::mission)               { return SyncPlayerStatus::synced; }
		if (state == SyncPlayerState::loading)               { return SyncPlayerStatus::loading; }
		return SyncPlayerStatus::waitingForMission;
	}
};
