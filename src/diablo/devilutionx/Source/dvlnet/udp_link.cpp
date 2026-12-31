/**
 * @file dvlnet/udp_link.cpp
 *
 * A reliable, ordered stream of bytes over UDP packets.
 */
#include "dvlnet/udp_link.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace devilution {
namespace net {

namespace {

constexpr uint8_t ProtocolVersion = 1;

void Write32(uint8_t *out, uint32_t value)
{
	out[0] = static_cast<uint8_t>(value);
	out[1] = static_cast<uint8_t>(value >> 8);
	out[2] = static_cast<uint8_t>(value >> 16);
	out[3] = static_cast<uint8_t>(value >> 24);
}

uint32_t Read32(const uint8_t *in)
{
	return in[0] | in[1] << 8 | in[2] << 16 | static_cast<uint32_t>(in[3]) << 24;
}

} // namespace

void UdpWriteHeader(uint8_t *packet, udp_packet_type type, uint32_t connection)
{
	packet[0] = 'D';
	packet[1] = 'X';
	packet[2] = ProtocolVersion;
	packet[3] = type;
	Write32(packet + 4, connection);
}

uint8_t UdpReadHeader(const uint8_t *packet, size_t size, uint32_t &connection)
{
	if (size < UdpHeaderSize || packet[0] != 'D' || packet[1] != 'X' || packet[2] != ProtocolVersion)
		return 0;
	connection = Read32(packet + 4);
	return packet[3];
}

void udp_link::Write(const uint8_t *data, size_t size)
{
	pending_.insert(pending_.end(), data, data + size);
}

void udp_link::Acknowledge(uint32_t next, uint32_t later, uint32_t now)
{
	const uint32_t count = next - firstSegment_;
	if (count > segments_.size())
		return; // an old packet, or nonsense

	const auto arrived = [&](segment &s) {
		if (s.arrived)
			return;
		s.arrived = true;
		if (s.tries != 1)
			return; // it is not known which one arrived
		const uint32_t trip = now - s.sentAt;
		roundTrip_ = roundTrip_ == 0 ? trip : (roundTrip_ * 7 + trip) / 8;
		timeout_ = std::clamp(roundTrip_ * 2 + 50, MinTimeout, MaxTimeout);
	};

	for (uint32_t i = 0; i < count; i++) {
		arrived(segments_.front());
		segments_.pop_front();
	}
	firstSegment_ = next;

	int laterOnes = 0;
	for (int i = static_cast<int>(std::min<size_t>(segments_.size(), 33)) - 1; i >= 0; i--) {
		segment &s = segments_[i];
		if (i > 0 && (later >> (i - 1) & 1) != 0)
			arrived(s);
		if (s.arrived)
			laterOnes++;
		else if (laterOnes >= 2 && s.tries == 1)
			s.missing = true; // no need to wait for the timeout, once
	}
}

void udp_link::Receive(const uint8_t *packet, size_t size, uint32_t now, std::vector<uint8_t> &out)
{
	if (size < DataHeaderSize)
		return;
	lastHeard_ = now;
	Acknowledge(Read32(packet + 12), Read32(packet + 16), now);

	const uint8_t *data = packet + DataHeaderSize;
	size -= DataHeaderSize;
	if (size == 0)
		return;

	acknowledge_ = true;
	const uint32_t ahead = Read32(packet + 8) - nextIncoming_;
	if (ahead > 32)
		return; // had it already
	if (ahead != 0) {
		std::vector<uint8_t> &slot = early_[ahead - 1];
		if (slot.empty())
			slot.assign(data, data + size);
		return;
	}

	out.insert(out.end(), data, data + size);
	for (;;) {
		nextIncoming_++;
		std::vector<uint8_t> next = std::move(early_[0]);
		std::move(std::begin(early_) + 1, std::end(early_), std::begin(early_));
		early_[31].clear();
		if (next.empty())
			break;
		out.insert(out.end(), next.begin(), next.end());
	}
}

size_t udp_link::Prepare(uint8_t *packet, uint32_t now)
{
	while (!pending_.empty() && segments_.size() < Window) {
		const size_t size = std::min(pending_.size(), UdpMaxPayload);
		segment s;
		s.data.assign(pending_.begin(), pending_.begin() + size);
		pending_.erase(pending_.begin(), pending_.begin() + size);
		segments_.push_back(std::move(s));
	}

	prepared_ = -1;
	for (size_t i = 0; i < segments_.size(); i++) {
		const segment &s = segments_[i];
		if (s.arrived)
			continue;
		const uint32_t timeout = std::min(timeout_ << std::min(s.tries > 0 ? s.tries - 1 : 0, 4), MaxTimeout);
		if (s.tries == 0 || s.missing || now - s.sentAt >= timeout) {
			prepared_ = static_cast<int>(i);
			break;
		}
	}
	if (prepared_ < 0 && !acknowledge_ && now - lastSent_ < KeepAlive)
		return 0;

	uint32_t later = 0;
	for (int i = 0; i < 32; i++) {
		if (!early_[i].empty())
			later |= 1U << i;
	}
	UdpWriteHeader(packet, UDP_DATA, connection_);
	Write32(packet + 8, firstSegment_ + (prepared_ < 0 ? 0 : prepared_));
	Write32(packet + 12, nextIncoming_);
	Write32(packet + 16, later);
	if (prepared_ < 0)
		return DataHeaderSize;
	const std::vector<uint8_t> &data = segments_[prepared_].data;
	std::memcpy(packet + DataHeaderSize, data.data(), data.size());
	return DataHeaderSize + data.size();
}

void udp_link::Sent(uint32_t now)
{
	acknowledge_ = false;
	lastSent_ = now;
	if (prepared_ < 0)
		return;
	segment &s = segments_[prepared_];
	s.sentAt = now;
	s.missing = false;
	if (s.tries < 255)
		s.tries++;
}

} // namespace net
} // namespace devilution
