#pragma once

/**
 * @file dvlnet/udp_link.h
 *
 * A reliable, ordered stream of bytes over UDP packets, for consoles whose OS
 * has UDP but no TCP. It carries what DevilutionX sends over TCP, so that
 * tools/diablo_bridge.py can join it to the TCP of a game on a PC.
 * docs/multiplayer.md describes the packets.
 */

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace devilution {
namespace net {

constexpr size_t UdpHeaderSize = 8;
/** Bytes of the stream in one packet: with the headers, no network has to split it. */
constexpr size_t UdpMaxPayload = 1200;

enum udp_packet_type : uint8_t {
	UDP_QUERY = 1, // Is there a game?
	UDP_INFO = 2,  // Yes, this one.
	UDP_DATA = 3,  // Part of a stream and/or what has arrived of the other one.
	UDP_CLOSE = 4, // This connection does not exist (any more).
};

/** Writes the header that all packets start with. */
void UdpWriteHeader(uint8_t *packet, udp_packet_type type, uint32_t connection);
/** @return The packet's type, or 0 if it is not one of ours. */
uint8_t UdpReadHeader(const uint8_t *packet, size_t size, uint32_t &connection);

class udp_link {
public:
	udp_link(uint32_t connection, uint32_t now)
	    : connection_(connection)
	    , lastHeard_(now)
	    , lastSent_(now)
	{
	}

	[[nodiscard]] uint32_t Connection() const
	{
		return connection_;
	}

	/** Appends to the outgoing stream. */
	void Write(const uint8_t *data, size_t size);

	/** Takes a UDP_DATA packet and appends what the stream gained to `out`. */
	void Receive(const uint8_t *packet, size_t size, uint32_t now, std::vector<uint8_t> &out);

	/**
	 * Sends what is due. `send` returns false if the packet could not be sent now.
	 * Call it often: everything that happens later than now happens here.
	 */
	template <typename SendFn>
	void Poll(uint32_t now, SendFn &&send)
	{
		uint8_t packet[MaxPacket];
		size_t size;
		while ((size = Prepare(packet, now)) != 0) {
			if (!send(packet, size))
				return;
			Sent(now);
		}
	}

	/** The other side has everything. */
	[[nodiscard]] bool IsIdle() const
	{
		return pending_.empty() && segments_.empty();
	}

	[[nodiscard]] uint32_t LastHeard() const
	{
		return lastHeard_;
	}

private:
	static constexpr size_t DataHeaderSize = UdpHeaderSize + 12;
	static constexpr size_t MaxPacket = DataHeaderSize + UdpMaxPayload;
	/** Packets under way. The OS of the console has room for eight. */
	static constexpr uint32_t Window = 6;
	static constexpr uint32_t KeepAlive = 1000;
	static constexpr uint32_t MinTimeout = 100;
	static constexpr uint32_t MaxTimeout = 2000;

	struct segment {
		std::vector<uint8_t> data;
		uint32_t sentAt = 0;
		uint8_t tries = 0;
		bool arrived = false;
		bool missing = false; // later ones arrived
	};

	size_t Prepare(uint8_t *packet, uint32_t now);
	void Sent(uint32_t now);
	void Acknowledge(uint32_t next, uint32_t later, uint32_t now);

	uint32_t connection_;

	// Outgoing: segments_[0] has number firstSegment_.
	std::vector<uint8_t> pending_;
	std::deque<segment> segments_;
	uint32_t firstSegment_ = 0;
	int prepared_ = -1; // index in segments_, or -1 for a packet without data
	uint32_t roundTrip_ = 0;
	uint32_t timeout_ = 300;

	// Incoming
	uint32_t nextIncoming_ = 0;
	std::vector<uint8_t> early_[32]; // early_[i] is number nextIncoming_ + 1 + i
	bool acknowledge_ = false;

	uint32_t lastHeard_;
	uint32_t lastSent_;
};

} // namespace net
} // namespace devilution
