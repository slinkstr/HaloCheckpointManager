#pragma once
#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Text of the packets that co-op sync sends. Everything here reads text from other players,
// so it has no dependency on the game or MCC and can be tested on its own.
//
// HCM|v2|s<tag8>|q<seq>|t<tick>|<kind>|<args..>
//   HI|<state>[|<peer id>:<seq>:<ms>:<late ticks>..]  ping. Answers the newest ping of each player: its seq, how long ago it
//                                                     arrived, and how late that player's pings arrive at worst (- if unknown)
//   EXEC|<command>                                    runs a command at the tick of the message
//   ASK|<command>                                     asks a player to prepare for a command, which is sent once everyone is ready
//   READY|<seq of the ASK>|<0/1>                      answers an ASK

template<typename T>
std::optional<T> parseNumber(std::string_view text, int base = 10)
{
	T value{};
	auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
	if (error != std::errc() || end != text.data() + text.size()) { return std::nullopt; }
	return value;
}

inline std::vector<std::string> splitText(std::string_view text, char separator)
{
	std::vector<std::string> parts;
	while (true)
	{
		size_t end = text.find(separator);
		parts.emplace_back(text.substr(0, end));
		if (end == std::string_view::npos) { return parts; }
		text.remove_prefix(end + 1);
	}
}

struct SyncMessage
{
	static constexpr std::string_view kMagic   = "HCM|";
	static constexpr std::string_view kVersion = "v2";

	uint32_t senderTag = 0; // only good for showing a name, the sender can write anything here
	uint64_t seq       = 0;
	uint32_t tick      = 0;
	std::string kind;
	std::string args;

	std::string toText() const
	{
		return std::format("{}{}|s{:08x}|q{}|t{}|{}|{}", kMagic, kVersion, senderTag, seq, tick, kind, args);
	}

	static bool isFromOtherVersion(std::string_view text)
	{
		if (!text.starts_with(kMagic)) { return false; }
		text.remove_prefix(kMagic.size());
		return text.starts_with('v') && text.substr(0, text.find('|')) != kVersion;
	}

	static std::optional<SyncMessage> fromText(std::string_view text)
	{
		if (!text.starts_with(kMagic)) { return std::nullopt; }
		text.remove_prefix(kMagic.size());

		auto version = takeField(text);
		auto tag     = takeField(text);
		auto seq     = takeField(text);
		auto tick    = takeField(text);
		auto kind    = takeField(text);
		if (!version || !tag || !seq || !tick || !kind)                                { return std::nullopt; }
		if (*version != kVersion)                                                     { return std::nullopt; }
		if (!tag->starts_with('s') || !seq->starts_with('q') || !tick->starts_with('t')) { return std::nullopt; }

		auto tagValue  = parseNumber<uint32_t>(tag ->substr(1), 16);
		auto seqValue  = parseNumber<uint64_t>(seq ->substr(1));
		auto tickValue = parseNumber<uint32_t>(tick->substr(1));
		if (!tagValue || !seqValue || !tickValue) { return std::nullopt; }
		return SyncMessage{ *tagValue, *seqValue, *tickValue, std::string(*kind), std::string(text) };
	}

private:
	static std::optional<std::string_view> takeField(std::string_view& text)
	{
		size_t end = text.find('|');
		if (end == std::string_view::npos) { return std::nullopt; }
		std::string_view field = text.substr(0, end);
		text.remove_prefix(end + 1);
		return field;
	}
};

enum class SyncPlayerState { off, menu, loading, mission };

struct SyncPing
{
	struct Answer
	{
		uint64_t peerId = 0;
		uint64_t seq    = 0;
		uint32_t heldMs = 0;
		std::optional<uint32_t> lateTicks;
	};

	SyncPlayerState state = SyncPlayerState::off;
	std::vector<Answer> answers;

	static std::string_view toText(SyncPlayerState state)
	{
		switch (state)
		{
		case SyncPlayerState::mission: return "mission";
		case SyncPlayerState::loading: return "loading";
		case SyncPlayerState::menu:    return "menu";
		default:                       return "off";
		}
	}

	std::string toArgs() const
	{
		std::string args(toText(state));
		for (const auto& answer : answers)
		{
			std::string lateTicks = answer.lateTicks ? std::to_string(*answer.lateTicks) : std::string(kUnknown);
			args += std::format("|{:016x}:{}:{}:{}", answer.peerId, answer.seq, answer.heldMs, lateTicks);
		}
		return args;
	}

	static std::optional<SyncPing> fromArgs(std::string_view args)
	{
		auto parts = splitText(args, '|');
		auto state = parseState(parts.front());
		if (!state) { return std::nullopt; }

		SyncPing ping{ *state };
		for (size_t i = 1; i < parts.size(); i++)
		{
			auto answer = parseAnswer(parts[i]);
			if (!answer) { return std::nullopt; }
			ping.answers.push_back(*answer);
		}
		return ping;
	}

private:
	static constexpr std::string_view kUnknown = "-";

	static std::optional<SyncPlayerState> parseState(std::string_view text)
	{
		for (auto state : { SyncPlayerState::off, SyncPlayerState::menu, SyncPlayerState::loading, SyncPlayerState::mission })
		{
			if (text == toText(state)) { return state; }
		}
		return std::nullopt;
	}

	static std::optional<Answer> parseAnswer(std::string_view text)
	{
		auto fields = splitText(text, ':');
		if (fields.size() != 4) { return std::nullopt; }
		auto peerId    = parseNumber<uint64_t>(fields[0], 16);
		auto seq       = parseNumber<uint64_t>(fields[1]);
		auto heldMs    = parseNumber<uint32_t>(fields[2]);
		auto lateTicks = parseNumber<uint32_t>(fields[3]);
		if (!peerId || !seq || !heldMs)           { return std::nullopt; }
		if (!lateTicks && fields[3] != kUnknown) { return std::nullopt; }
		return Answer{ *peerId, *seq, *heldMs, lateTicks };
	}
};

struct SyncReadyAnswer
{
	uint64_t askSeq  = 0;
	bool     isReady = false;

	std::string toArgs() const { return std::format("{}|{}", askSeq, isReady ? 1 : 0); }

	static std::optional<SyncReadyAnswer> fromArgs(std::string_view args)
	{
		auto parts = splitText(args, '|');
		if (parts.size() != 2 || (parts[1] != "0" && parts[1] != "1")) { return std::nullopt; }
		auto askSeq = parseNumber<uint64_t>(parts[0]);
		if (!askSeq) { return std::nullopt; }
		return SyncReadyAnswer{ *askSeq, parts[1] == "1" };
	}
};
