#pragma once
#include "pch.h"
#include "PointerDataStore.h"

// Sends and receives packets over the connections that MCC's games use for co-op.
// Only for one thread. Its calls into MCC can take a while, so never hold a lock that a hook needs.
class PacketChannel
{
public:
	static constexpr size_t kMaxPacketSize = 1196; // MCC's network library silently drops anything larger

	struct Packet
	{
		uint64_t peerId; // from MCC, the sender cannot choose it
		std::string text;
	};

	struct SessionMembers
	{
		uint64_t ownPeerId = 0;
		std::vector<uint64_t> otherPeerIds;
	};

private:
	class PacketChannelImpl;
	std::unique_ptr<PacketChannelImpl> pimpl;

public:
	PacketChannel(std::shared_ptr<PointerDataStore> ptr); // throws HCMInitExceptions
	~PacketChannel();

	bool isConnectable() const; // false until MCC has started its network code
	void send(uint64_t peerId, const std::string& text);
	std::optional<Packet> receive(); // nullopt when nothing is waiting. The text is empty if the packet was not a valid one

	SessionMembers getSessionMembers() const; // empty outside a session
	std::map<uint64_t, uint32_t> getPlayerTags() const; // peer id -> low half of the chat id, only filled during a mission
};
