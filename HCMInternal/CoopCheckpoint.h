#pragma once
#include "GameState.h"
#include "SyncedCommand.h"
#include <random>

// A checkpoint that every player of a co-op session dumped on the same tick.
// The files differ between PCs, so each carries the same id for the players to find their own file by.
// The last 32 bytes of the file are the id and a field for the MCC version, which uses only its last 10 bytes.
namespace CoopCheckpoint
{
	static constexpr size_t kIdLength           = 16;
	static constexpr size_t kVersionFieldLength = 16;
	static constexpr size_t kTimeLength         = 14;

	inline bool isValidId(const std::string& id)
	{
		return id.size() == kIdLength
			&& std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
	}

	inline std::string makeId()
	{
		std::random_device random;
		return std::format("{:08x}{:08x}", random(), random());
	}

	inline size_t getIdOffset(const std::vector<byte>& checkpointData)
	{
		if (checkpointData.size() < kIdLength + kVersionFieldLength) { throw HCMRuntimeException("Checkpoint is too small to hold an id"); }
		return checkpointData.size() - kVersionFieldLength - kIdLength;
	}

	inline std::optional<std::string> readId(const std::vector<byte>& checkpointData)
	{
		auto start = checkpointData.begin() + getIdOffset(checkpointData);
		std::string id(start, start + kIdLength);
		if (!isValidId(id)) { return std::nullopt; }
		return id;
	}

	inline bool tryWriteId(std::vector<byte>& checkpointData, const std::string& id)
	{
		auto start = checkpointData.begin() + getIdOffset(checkpointData);
		if (std::any_of(start, start + kIdLength, [](byte b) { return b != 0; })) { return false; }
		std::copy(id.begin(), id.end(), start);
		return true;
	}

	inline void clearId(std::vector<byte>& checkpointData)
	{
		if (!readId(checkpointData)) { return; }
		std::fill_n(checkpointData.begin() + getIdOffset(checkpointData), kIdLength, (byte)0);
	}

	inline std::string timeToText(const SYSTEMTIME& time)
	{
		return std::format("{:04}{:02}{:02}{:02}{:02}{:02}", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
	}

	inline std::optional<SYSTEMTIME> timeFromText(const std::string& text)
	{
		if (text.size() != kTimeLength) { return std::nullopt; }
		if (!std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) { return std::nullopt; }

		auto readNumber = [&](size_t start, size_t length) { return (WORD)std::stoi(text.substr(start, length)); };
		SYSTEMTIME time{};
		time.wYear   = readNumber(0 , 4);
		time.wMonth  = readNumber(4 , 2);
		time.wDay    = readNumber(6 , 2);
		time.wHour   = readNumber(8 , 2);
		time.wMinute = readNumber(10, 2);
		time.wSecond = readNumber(12, 2);

		FILETIME converted;
		if (!SystemTimeToFileTime(&time, &converted)) { return std::nullopt; } // refuses dates that do not exist
		return time;
	}

	struct DumpCommand
	{
		std::string id;
		SYSTEMTIME time;
		bool forcesCheckpoint;

		SyncedCommand toSyncedCommand() const { return SyncedCommand::make(SyncedCommandType::dumpCheckpoint, id, timeToText(time), forcesCheckpoint); }

		static std::optional<DumpCommand> fromSyncedCommand(const SyncedCommand& command)
		{
			if (command.type != SyncedCommandType::dumpCheckpoint || command.args.size() != 3) { return std::nullopt; }
			auto time             = timeFromText(command.args[1]);
			auto forcesCheckpoint = WireValue::fromText<bool>(command.args[2]);
			if (!isValidId(command.args[0]) || !time || !forcesCheckpoint) { return std::nullopt; }
			return DumpCommand{ command.args[0], *time, *forcesCheckpoint };
		}
	};

	inline std::string getSaveFolderName(GameState game)
	{
		switch (game)
		{
		case GameState::Value::Halo1:     return "Halo 1";
		case GameState::Value::Halo2:     return "Halo 2";
		case GameState::Value::Halo3:     return "Halo 3";
		case GameState::Value::Halo3ODST: return "Halo 3 ODST";
		case GameState::Value::HaloReach: return "Halo Reach";
		case GameState::Value::Halo4:     return "Halo 4";
		default: throw HCMRuntimeException(std::format("{} has no save folder", game.toString()));
		}
	}
}
