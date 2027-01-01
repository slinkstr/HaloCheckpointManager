#pragma once
#include "BitBoolPointer.h"

// Reads a skull directly but only requests changes, because in co-op every player has to change it on the same tick.
class SkullSwitch
{
private:
	BitBoolPointer mpSkull;
	std::function<void(bool)> mRequestChange;
	std::shared_ptr<std::atomic<bool>> mIsLocked;
public:
	SkullSwitch(BitBoolPointer pSkull, std::function<void(bool)> requestChange, std::shared_ptr<std::atomic<bool>> isLocked) : mpSkull(pSkull), mRequestChange(requestChange), mIsLocked(isLocked) {}
	explicit operator bool const() { return mpSkull.operator const bool(); }
	bool isLocked() const { return *mIsLocked; }
	void set(bool newValue) { mRequestChange(newValue); }
};
