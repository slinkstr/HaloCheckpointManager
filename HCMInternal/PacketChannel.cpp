#include "pch.h"
#include "PacketChannel.h"
#include "MultilevelPointer.h"

static constexpr int       kChannel           = 0x48434D02; // not used by MCC or the games
static constexpr int       kMaxSessionMembers = 17;
static constexpr int       kMaxRosterPlayers  = 16;
static constexpr uintptr_t kRosterOffset      = 0x348 + 0x150;

#pragma pack(push, 1)
struct RosterPlayer
{
	uint64_t chatId;
	uint64_t peerId;
	uint8_t  unknown10[0x10];
};

struct Roster
{
	RosterPlayer players[kMaxRosterPlayers];
	uint32_t     playerCount;
};
#pragma pack(pop)
static_assert(sizeof(RosterPlayer) == 0x20);
static_assert(offsetof(Roster, playerCount) == 0x200);

class PacketChannel::PacketChannelImpl
{
private:
	using SendFn              = int(*)(void* manager, uint64_t peerId, const void* buffer, int size, int isReliable, int channel);
	using ReceiveFn           = int(*)(void* manager, void* buffer, int size, uint64_t* peerId, int channel);
	using GetSessionMembersFn = bool(*)(int* ownIndex, int* unknown10, int* unknownC, int* memberCount, uint64_t* memberMask, uint64_t* memberIds, int* playerCount, uint64_t* playerMask);

	uintptr_t managerSlot                 = 0;
	uintptr_t coopContextSlot             = 0;
	uintptr_t getSessionMembersImportSlot = 0;
	SendFn    sendFn                      = nullptr;
	ReceiveFn receiveFn                   = nullptr;

	// One byte more than allowed, because MCC cuts longer packets to the buffer size without an error.
	std::array<char, kMaxPacketSize + 1> receiveBuffer{};

	// The targets are freed by MCC at any time, so a plain read could crash.
	template<typename T>
	static std::optional<T> tryRead(uintptr_t address)
	{
		T value;
		SIZE_T readSize = 0;
		if (!ReadProcessMemory(GetCurrentProcess(), (void*)address, &value, sizeof(T), &readSize)) { return std::nullopt; }
		if (readSize != sizeof(T)) { return std::nullopt; }
		return value;
	}

	static uintptr_t resolveOrThrow(const std::shared_ptr<PointerDataStore>& ptr, const std::string& name)
	{
		auto pointer = ptr->getData<std::shared_ptr<MultilevelPointer>>(name);
		uintptr_t address;
		if (!pointer->resolve(&address)) { throw HCMInitException(std::format("{} unresolved: {}", name, MultilevelPointer::GetLastError())); }
		return address;
	}

public:
	PacketChannelImpl(std::shared_ptr<PointerDataStore> ptr)
	{
		managerSlot                 = resolveOrThrow(ptr, "networkManagerGlobal");
		coopContextSlot             = resolveOrThrow(ptr, "coopContextGlobal");
		getSessionMembersImportSlot = resolveOrThrow(ptr, "getSessionMembersImport");
		sendFn                      = (SendFn)   resolveOrThrow(ptr, "networkSendFunction");
		receiveFn                   = (ReceiveFn)resolveOrThrow(ptr, "networkReceiveFunction");
	}

	// MCC's own getter would create the manager too early.
	void* getManager() const { return *(void**)managerSlot; }

	void send(uint64_t peerId, const std::string& text)
	{
		void* manager = getManager();
		if (!manager) { return; }
		if (text.size() > kMaxPacketSize) { PLOG_ERROR << "[Co-op sync] message too long, dropped: " << text; return; }
		sendFn(manager, peerId, text.data(), (int)text.size(), false, kChannel);
	}

	std::optional<Packet> receive()
	{
		void* manager = getManager();
		if (!manager) { return std::nullopt; }

		uint64_t peerId = 0;
		int size = receiveFn(manager, receiveBuffer.data(), (int)receiveBuffer.size(), &peerId, kChannel);
		if (size <= 0) { return std::nullopt; }
		if (size > (int)kMaxPacketSize) { return Packet{ peerId, {} }; }
		return Packet{ peerId, std::string(receiveBuffer.data(), size) };
	}

	SessionMembers getSessionMembers() const
	{
		auto getSessionMembersFn = *(GetSessionMembersFn*)getSessionMembersImportSlot;
		if (!getManager() || !getSessionMembersFn) { return {}; }

		int      ownIndex    = -1;
		int      unknown10   = -1;
		int      unknownC    = -1;
		int      memberCount = 0;
		int      playerCount = 0;
		uint64_t memberMask  = 0;
		uint64_t playerMask  = 0;
		uint64_t memberIds[kMaxSessionMembers] = {};
		if (!getSessionMembersFn(&ownIndex, &unknown10, &unknownC, &memberCount, &memberMask, memberIds, &playerCount, &playerMask)) { return {}; }

		SessionMembers members;
		for (int i = 0; i < kMaxSessionMembers; i++)
		{
			if (!(memberMask >> i & 1) || memberIds[i] == 0) { continue; }
			if (i == ownIndex) { members.ownPeerId = memberIds[i]; continue; }
			members.otherPeerIds.push_back(memberIds[i]);
		}
		return members;
	}

	std::map<uint64_t, uint32_t> getPlayerTags() const
	{
		auto context = tryRead<uintptr_t>(coopContextSlot);
		if (!context || !*context) { return {}; }
		auto roster = tryRead<Roster>(*context + kRosterOffset);
		if (!roster || roster->playerCount > kMaxRosterPlayers) { return {}; }

		std::map<uint64_t, uint32_t> tags;
		for (uint32_t i = 0; i < roster->playerCount; i++) { tags.try_emplace(roster->players[i].peerId, (uint32_t)roster->players[i].chatId); }
		return tags;
	}
};

PacketChannel::PacketChannel(std::shared_ptr<PointerDataStore> ptr) : pimpl(std::make_unique<PacketChannelImpl>(ptr)) {}
PacketChannel::~PacketChannel() = default;

bool PacketChannel::isConnectable() const { return pimpl->getManager() != nullptr; }
void PacketChannel::send(uint64_t peerId, const std::string& text) { pimpl->send(peerId, text); }
std::optional<PacketChannel::Packet> PacketChannel::receive() { return pimpl->receive(); }
PacketChannel::SessionMembers PacketChannel::getSessionMembers() const { return pimpl->getSessionMembers(); }
std::map<uint64_t, uint32_t> PacketChannel::getPlayerTags() const { return pimpl->getPlayerTags(); }
