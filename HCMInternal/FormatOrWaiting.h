#pragma once
#include "pch.h"
#include "CustomExceptions.h"

inline std::string formatOrWaiting(const std::ostream& formatFrom, bool available, const std::function<void(std::ostream&)>& writeValue)
{
	if (!available) return "<waiting>";

	std::ostringstream value;
	value.copyfmt(formatFrom);
	try
	{
		writeValue(value);
	}
	catch (const HCMRuntimeException&)
	{
		return "<waiting>";
	}
	return value.str();
}
