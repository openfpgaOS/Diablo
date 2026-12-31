#pragma once

/**
 * @file dvlnet/udp_net.h
 *
 * Multiplayer over the UDP of openfpgaOS (a ChisLink on the link port).
 *
 * One console has the game and passes on what the players send each other, as
 * tcp_server does. It is a player itself. The others are consoles, or PCs
 * behind tools/diablo_bridge.py. A console can also join a PC's game, through
 * the same bridge.
 */

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "dvlnet/base.h"
#include "dvlnet/udp_link.h"

namespace devilution {
namespace net {

class udp_net : public base {
public:
	int create(std::string addrstr) override;
	int join(std::string addrstr) override;

	void poll() override;
	void send(packet &pkt) override;
	void DisconnectNet(plr_t plr) override;

	bool SNetLeaveGame(int type) override;

	std::string make_default_gamename() override;
	bool send_info_request() override;
	void clear_gamelist() override;
	std::vector<GameInfo> get_gamelist() override;

	udp_net() = default;
	~udp_net() override;

protected:
	bool IsGameHost() override;

private:
	struct address {
		uint32_t ip = 0;
		uint16_t port = 0;
	};

	/** Another console, or the bridge to a PC. */
	struct peer {
		peer(address at, uint32_t connection, uint32_t now)
		    : at(at)
		    , link(connection, now)
		{
		}
		address at;
		udp_link link;
		std::vector<uint8_t> stream; // received, less than a frame
		plr_t plr = PLR_BROADCAST;   // host only: until it has joined
		bool closed = false;
	};

	struct found_game {
		address at;
		uint32_t heard;
		GameInfo info;
	};

	bool OpenSocket(uint16_t port);
	void CloseSocket();
	/** @return Whether there is a socket. Opens a new one after the ChisLink restarted. */
	bool KeepSocket();
	void SendRaw(address to, udp_packet_type type, uint32_t connection, const std::vector<uint8_t> &data = {});

	void ReceivePackets();
	void HandleData(address from, uint32_t connection, const uint8_t *packet, size_t size);
	void HandleInfo(address from, const uint8_t *data, size_t size);
	void SendInfo(address to);
	void Announce();

	bool HandleFrames(peer &from);
	void HandleJoinRequest(peer &from, packet &pkt);
	void Relay(peer &from, packet &pkt);
	void ReceiveLocally(packet &pkt);
	static void WritePacket(peer &to, packet &pkt);
	void Close(peer &p);
	void LoseEveryone();
	plr_t NextFree() const;

	bool hosting_ = false;
	int socket_ = 0;
	uint16_t port_ = 0;
	uint32_t losses_ = 0;
	uint32_t lastOpened_ = 0;
	uint32_t lastAnnounced_ = 0;
	bool polling_ = false;
	std::vector<std::unique_ptr<peer>> peers_; // as a client only the host
	std::vector<uint32_t> closedConnections_;
	std::vector<found_game> games_;
};

} // namespace net
} // namespace devilution
