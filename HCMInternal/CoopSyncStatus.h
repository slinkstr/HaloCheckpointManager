#pragma once
#include "pch.h"

struct CoopSyncPlayer
{
	std::string name;
	std::string status;
	std::optional<uint64_t> roundTripMs;
};

struct CoopSyncStatus
{
	std::string summary;
	std::string delay;
	std::vector<CoopSyncPlayer> players;
};

// Written by FeatureSync on the game thread, read by the GUI on the render thread.
class SharedCoopSyncStatus
{
private:
	std::mutex mutex;
	CoopSyncStatus status;

public:
	CoopSyncStatus get()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return status;
	}

	void set(CoopSyncStatus newStatus)
	{
		std::lock_guard<std::mutex> lock(mutex);
		status = std::move(newStatus);
	}
};
