#pragma once
#include "GameState.h"
#include "Datum.h"
#include <charconv>

// Text form of the values that co-op sync sends to other players.
namespace WireValue
{
	inline std::string toText(bool value)               { return value ? "1" : "0"; }
	inline std::string toText(int value)                { return std::format("{}", value); }
	inline std::string toText(float value)              { return std::format("{}", value); }
	inline std::string toText(double value)             { return std::format("{}", value); }
	inline std::string toText(Datum value)              { return std::format("{:08X}", (uint32_t)value); }
	inline std::string toText(const std::string& value) { return value; }

	template<typename T>
	std::optional<T> fromText(const std::string& text)
	{
		if constexpr (std::is_same_v<T, bool>)
		{
			if (text != "0" && text != "1") { return std::nullopt; }
			return text == "1";
		}
		else if constexpr (std::is_same_v<T, std::string>)
		{
			return text;
		}
		else if constexpr (std::is_same_v<T, Datum>)
		{
			uint32_t value = 0;
			auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
			if (error != std::errc() || end != text.data() + text.size()) { return std::nullopt; }
			return Datum(value);
		}
		else
		{
			T value{};
			auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
			if (error != std::errc() || end != text.data() + text.size()) { return std::nullopt; }
			if constexpr (std::is_floating_point_v<T>)
			{
				if (!std::isfinite(value)) { return std::nullopt; }
			}
			return value;
		}
	}
}

// The names are sent to other players as they are written here.
enum class SyncedCommandType
{
	teleport,         // object, position
	teleportBy,       // object, player it is relative to, offset
	launch,           // object, velocity
	launchBy,         // object, added velocity
	health,           // object, health, shields
	skull,            // SkullEnum name, on or off
	bsp,              // index
	bspSet,           // bits of the BSPs to load
	bspLoad,          // index
	bspUnload,        // index
	dumpCheckpoint,   // co-op checkpoint id, UTC time, force a checkpoint first or not
	injectCheckpoint, // co-op checkpoint id, force a revert afterwards or not
};

// A cheat whose target and values were worked out by the player who triggered it.
// Cheats fire syncedCommandRequestEvent and change the game only in response to syncedCommandEvent,
// which every player receives on the same tick.
struct SyncedCommand
{
	SyncedCommandType type;
	std::vector<std::string> args;

	template<typename... T>
	static SyncedCommand make(SyncedCommandType type, const T&... values)
	{
		return { type, { WireValue::toText(values)... } };
	}

	static SyncedCommand make(SyncedCommandType type, Datum object, SimpleMath::Vector3 vector)
	{
		return make(type, object, vector.x, vector.y, vector.z);
	}

	static std::optional<SyncedCommand> fromText(const std::string& text)
	{
		std::vector<std::string> parts;
		std::stringstream stream(text);
		std::string part;
		while (std::getline(stream, part, '|')) { parts.push_back(part); }
		if (parts.empty()) { return std::nullopt; }

		auto type = magic_enum::enum_cast<SyncedCommandType>(parts.front());
		if (!type) { return std::nullopt; }
		parts.erase(parts.begin());
		return SyncedCommand{ *type, parts };
	}

	std::string getName() const { return std::string(magic_enum::enum_name(type)); }

	std::string toText() const
	{
		std::string text = getName();
		for (const auto& arg : args) { text += "|" + arg; }
		return text;
	}

	template<typename T>
	T getArg(size_t index) const
	{
		if (index >= args.size()) { throw HCMRuntimeException(std::format("{} is missing a value", getName())); }
		auto value = WireValue::fromText<T>(args[index]);
		if (!value) { throw HCMRuntimeException(std::format("{} has a bad value: {}", getName(), args[index])); }
		return *value;
	}

	SimpleMath::Vector3 getVector3(size_t firstIndex) const
	{
		return { getArg<float>(firstIndex), getArg<float>(firstIndex + 1), getArg<float>(firstIndex + 2) };
	}
};

using SyncedCommandRequestEvent = eventpp::CallbackList<void(GameState, const SyncedCommand&)>;
using SyncedCommandEvent        = eventpp::CallbackList<void(GameState, const SyncedCommand&, bool& isHandled)>;
using PrepareSyncedCommandEvent = eventpp::CallbackList<void(GameState, const SyncedCommand&, bool& isReady)>;
