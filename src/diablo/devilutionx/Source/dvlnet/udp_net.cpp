/**
 * @file dvlnet/udp_net.cpp
 *
 * Multiplayer over the UDP of openfpgaOS (a ChisLink on the link port).
 */
#include "dvlnet/udp_net.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <SDL.h>
#include <fmt/format.h>

#include "of_udp.h"

#include "dvlnet/frame_queue.h"
#include "options.h"
#include "player.h"
#include "utils/endian_read.hpp"
#include "utils/language.h"
#include "utils/log.hpp"
#include "utils/utf8.hpp"

namespace devilution {
namespace net {

namespace {

constexpr uint32_t Broadcast = 0xFFFFFFFF;
/** A player nobody has heard of for this long is gone. The game itself drops
 * players that stand still for ten seconds. */
constexpr uint32_t PeerTimeout = 30000;
constexpr uint32_t JoinTimeout = 8000;
constexpr uint32_t GameTimeout = 10000;
constexpr uint32_t AnnounceInterval = 3000;
constexpr uint32_t ReopenInterval = 5000;
constexpr size_t MaxPeers = 8;
constexpr size_t MaxFrame = 0xFFFF;

/** What a game says about itself: this, then the names of its players. */
struct GameDescription {
	uint8_t known;       // 0: only `computer` is
	uint8_t reserved[3];
	char computer[32];
	uint8_t gameData[sizeof(GameData)]; // little-endian
	char players[MAX_PLRS][PlayerNameLength];
};

std::string AddressToString(uint32_t ip, uint16_t port)
{
	std::string text = fmt::format("{}.{}.{}.{}", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
	if (port != *sgOptions.Network.port)
		text += fmt::format(":{}", port);
	return text;
}

/** "1.2.3.4", "1.2.3.4:6112" or a name. A name can take five seconds. */
bool ParseAddress(const std::string &text, uint32_t &ip, uint16_t &port)
{
	std::string host = text;
	port = *sgOptions.Network.port;
	const size_t colon = host.find(':');
	if (colon != std::string::npos) {
		const int number = std::atoi(host.c_str() + colon + 1);
		if (number < 1 || number > 65535)
			return false;
		port = static_cast<uint16_t>(number);
		host.resize(colon);
	}
	if (host.empty())
		return false;

	unsigned part[4];
	int end = 0;
	if (std::sscanf(host.c_str(), "%3u.%3u.%3u.%3u%n", &part[0], &part[1], &part[2], &part[3], &end) == 4
	    && static_cast<size_t>(end) == host.size()) {
		if (part[0] > 255 || part[1] > 255 || part[2] > 255 || part[3] > 255)
			return false;
		ip = part[0] << 24 | part[1] << 16 | part[2] << 8 | part[3];
		return true;
	}
	return of_resolve(host.c_str(), &ip) == 0;
}

/**
 * Whether the packet can be given to the packet classes. Without exceptions
 * they end the program when a packet is wrong, and this one is from the network.
 */
bool IsValid(const uint8_t *data, size_t size)
{
	if (size < 3)
		return false;
	const uint8_t source = data[1];
	const uint8_t destination = data[2];
	if (destination >= MAX_PLRS && destination != PLR_BROADCAST && destination != PLR_MASTER)
		return false;
	size -= 3;
	switch (data[0]) {
	case PT_MESSAGE:
		return source < MAX_PLRS;
	case PT_TURN:
		return source < MAX_PLRS && size == 5;
	case PT_ECHO_REQUEST:
	case PT_ECHO_REPLY:
		return source < MAX_PLRS && size == 4;
	case PT_JOIN_REQUEST:
		return size >= 4;
	case PT_JOIN_ACCEPT:
		return size == 5 + sizeof(GameData) && data[7] < MAX_PLRS;
	case PT_CONNECT:
		return size >= 1 && data[3] < MAX_PLRS;
	case PT_DISCONNECT:
		return size == 5 && data[3] < MAX_PLRS;
	default:
		return false;
	}
}

} // namespace

// ---------------------------------------------------------------------------
// The socket

bool udp_net::OpenSocket(uint16_t port)
{
	CloseSocket();
	of_wifi_info_t wifi;
	if (of_wifi(1, &wifi) != OF_WIFI_ON) {
		SDL_SetError("%s", _("The Wi-Fi is not on").data());
		return false;
	}
	port_ = port;
	lastOpened_ = SDL_GetTicks();
	losses_ = wifi.losses;
	socket_ = std::max(of_udp_open(port), 0);
	if (socket_ == 0) {
		SDL_SetError("%s", _("The ChisLink did not open a connection").data());
		return false;
	}
	return true;
}

void udp_net::CloseSocket()
{
	if (socket_ != 0)
		of_udp_close(socket_);
	socket_ = 0;
}

bool udp_net::KeepSocket()
{
	of_wifi_info_t wifi;
	if (of_wifi(1, &wifi) != OF_WIFI_ON)
		return false;
	if (socket_ != 0 && wifi.losses == losses_)
		return true;
	if (SDL_GetTicks() - lastOpened_ < ReopenInterval)
		return false;
	return OpenSocket(port_);
}

void udp_net::SendRaw(address to, udp_packet_type type, uint32_t connection, const std::vector<uint8_t> &data)
{
	std::vector<uint8_t> packet(UdpHeaderSize);
	UdpWriteHeader(packet.data(), type, connection);
	packet.insert(packet.end(), data.begin(), data.end());
	of_udp_send(socket_, to.ip, to.port, packet.data(), packet.size());
}

// ---------------------------------------------------------------------------
// Finding games

bool udp_net::send_info_request()
{
	if (socket_ == 0 && !OpenSocket(0))
		return false;
	SendRaw({ Broadcast, *sgOptions.Network.port }, UDP_QUERY, 0);

	// Broadcasts stay in the ChisLink's network. The last address that was
	// joined is asked, wherever it is. A name that nobody knows is looked up once.
	static std::string asked;
	static address at;
	if (asked != sgOptions.Network.szPreviousHost) {
		asked = sgOptions.Network.szPreviousHost;
		if (!ParseAddress(asked, at.ip, at.port))
			at = {};
	}
	if (at.ip != 0)
		SendRaw(at, UDP_QUERY, 0);
	return true;
}

void udp_net::SendInfo(address to)
{
	GameDescription description = {};
	description.known = 1;
	std::memcpy(description.gameData, game_init_info.data(), std::min(game_init_info.size(), sizeof(GameData)));
	for (size_t i = 0; i < Players.size() && i < MAX_PLRS; i++) {
		if (Players[i].plractive)
			CopyUtf8(description.players[i], Players[i]._pName, PlayerNameLength);
	}
	const auto *bytes = reinterpret_cast<const uint8_t *>(&description);
	SendRaw(to, UDP_INFO, 0, std::vector<uint8_t>(bytes, bytes + sizeof(description)));
}

/** Tells the last address that was joined of our game: a bridge there may wait for one, and not reach us first. */
void udp_net::Announce()
{
	const uint32_t now = SDL_GetTicks();
	if (now - lastAnnounced_ < AnnounceInterval)
		return;
	lastAnnounced_ = now;
	address to;
	unsigned part[4];
	// Numbers only. The game would stand still while a name is looked up.
	if (std::sscanf(sgOptions.Network.szPreviousHost, "%3u.%3u.%3u.%3u", &part[0], &part[1], &part[2], &part[3]) == 4
	    && ParseAddress(sgOptions.Network.szPreviousHost, to.ip, to.port))
		SendInfo(to);
}

void udp_net::HandleInfo(address from, const uint8_t *data, size_t size)
{
	GameDescription description;
	if (size < sizeof(description))
		return;
	std::memcpy(&description, data, sizeof(description));

	GameInfo info;
	info.name = AddressToString(from.ip, from.port);
	if (description.known != 0) {
		std::memcpy(&info.gameData, description.gameData, sizeof(GameData));
		info.gameData.swapLE();
		if (info.gameData.size != sizeof(GameData))
			return;
		for (auto &player : description.players) {
			player[PlayerNameLength - 1] = '\0';
			if (player[0] != '\0')
				info.players.emplace_back(player);
		}
	} else {
		info.detailsKnown = false;
		description.computer[sizeof(description.computer) - 1] = '\0';
		info.players.emplace_back(description.computer);
	}

	for (found_game &game : games_) {
		if (game.info.name == info.name) {
			game.info = std::move(info);
			game.heard = SDL_GetTicks();
			return;
		}
	}
	if (games_.size() < 16)
		games_.push_back({ from, SDL_GetTicks(), std::move(info) });
}

void udp_net::clear_gamelist()
{
	games_.clear();
}

std::vector<GameInfo> udp_net::get_gamelist()
{
	poll();
	const uint32_t now = SDL_GetTicks();
	games_.erase(std::remove_if(games_.begin(), games_.end(),
	                 [now](const found_game &game) { return now - game.heard > GameTimeout; }),
	    games_.end());
	std::vector<GameInfo> list;
	for (const found_game &game : games_)
		list.push_back(game.info);
	return list;
}

std::string udp_net::make_default_gamename()
{
	of_wifi_info_t wifi;
	of_wifi(1, &wifi);
	return AddressToString(wifi.ip, *sgOptions.Network.port);
}

// ---------------------------------------------------------------------------
// Beginning and end

int udp_net::create(std::string /*addrstr*/)
{
	if (!OpenSocket(*sgOptions.Network.port))
		return -1;
	hosting_ = true;
	plr_self = 0;
	Connect(plr_self);
	return plr_self;
}

int udp_net::join(std::string addrstr)
{
	address host;
	if (!OpenSocket(0))
		return -1;
	if (!ParseAddress(addrstr, host.ip, host.port)) {
		SDL_SetError("%s", fmt::format(fmt::runtime(_("Unknown address: {:s}")), addrstr).c_str());
		return -1;
	}

	of_wifi_info_t wifi;
	of_wifi(1, &wifi);
	cookie_self = packet_out::GenerateCookie();
	const uint32_t connection = cookie_self * 31 ^ SDL_GetTicks() * 0x9E3779B1U ^ wifi.ip;
	const uint32_t start = SDL_GetTicks();
	peers_.push_back(std::make_unique<peer>(host, connection, start));
	auto pkt = pktfty->make_packet<PT_JOIN_REQUEST>(PLR_BROADCAST, PLR_MASTER, cookie_self, game_init_info);
	send(*pkt);

	while (plr_self == PLR_BROADCAST) {
		poll();
		if (peers_.empty()) {
			SDL_SetError("%s", _("There is no game, or it is full").data());
			return -1;
		}
		if (SDL_GetTicks() - start > JoinTimeout) {
			SDL_SetError("%s", _("Unable to connect").data());
			return -1;
		}
		if (plr_self == PLR_BROADCAST)
			SDL_Delay(10);
	}
	return plr_self;
}

bool udp_net::IsGameHost()
{
	return hosting_;
}

bool udp_net::SNetLeaveGame(int type)
{
	const bool result = base::SNetLeaveGame(type);
	const uint32_t start = SDL_GetTicks();
	const auto isIdle = [](const std::unique_ptr<peer> &p) { return p->link.IsIdle(); };
	do {
		poll();
		if (std::all_of(peers_.begin(), peers_.end(), isIdle))
			break;
		SDL_Delay(5);
	} while (SDL_GetTicks() - start < 1000);
	for (auto &p : peers_)
		Close(*p);
	peers_.clear();
	hosting_ = false;
	CloseSocket();
	return result;
}

udp_net::~udp_net()
{
	for (auto &p : peers_)
		Close(*p);
	CloseSocket();
}

// ---------------------------------------------------------------------------
// Packets

void udp_net::poll()
{
	if (polling_ || lastOpened_ == 0)
		return;
	polling_ = true;

	const bool open = KeepSocket();
	if (open)
		ReceivePackets();

	const uint32_t now = SDL_GetTicks();
	const bool wasClient = !hosting_ && !peers_.empty();
	for (size_t i = 0; i < peers_.size(); i++) {
		peer &p = *peers_[i];
		if (!p.closed && now - p.link.LastHeard() > PeerTimeout) {
			LogError("Network: {} does not answer", AddressToString(p.at.ip, p.at.port));
			Close(p);
		}
		if (!p.closed && open) {
			p.link.Poll(now, [&](const uint8_t *packet, size_t size) {
				return of_udp_send(socket_, p.at.ip, p.at.port, packet, size) > 0;
			});
		}
	}

	for (size_t i = 0; i < peers_.size();) {
		if (!peers_[i]->closed) {
			i++;
			continue;
		}
		const plr_t plr = peers_[i]->plr;
		peers_.erase(peers_.begin() + i);
		if (hosting_ && plr != PLR_BROADCAST) {
			auto pkt = pktfty->make_packet<PT_DISCONNECT>(PLR_MASTER, PLR_BROADCAST, plr, static_cast<leaveinfo_t>(LEAVE_DROP));
			send(*pkt);
			ReceiveLocally(*pkt);
		}
	}
	if (wasClient && peers_.empty())
		LoseEveryone();

	if (hosting_ && open)
		Announce();
	polling_ = false;
}

void udp_net::ReceivePackets()
{
	static uint8_t packet[OF_UDP_MAX];
	for (int i = 0; i < 64; i++) {
		address from;
		const int size = of_udp_recv(socket_, &from.ip, &from.port, packet, sizeof(packet));
		if (size <= 0)
			return;
		uint32_t connection;
		switch (UdpReadHeader(packet, size, connection)) {
		case UDP_QUERY:
			if (hosting_)
				SendInfo(from);
			break;
		case UDP_INFO:
			if (!hosting_)
				HandleInfo(from, packet + UdpHeaderSize, size - UdpHeaderSize);
			break;
		case UDP_DATA:
			HandleData(from, connection, packet, size);
			break;
		case UDP_CLOSE:
			for (auto &p : peers_) {
				if (p->link.Connection() == connection && p->at.ip == from.ip)
					p->closed = true;
			}
			break;
		default:
			break;
		}
	}
}

void udp_net::HandleData(address from, uint32_t connection, const uint8_t *packet, size_t size)
{
	auto it = std::find_if(peers_.begin(), peers_.end(), [&](const std::unique_ptr<peer> &p) {
		return p->link.Connection() == connection && p->at.ip == from.ip;
	});
	if (it == peers_.end()) {
		const bool isNew = hosting_ && size > UdpHeaderSize + 12 && LoadLE32(packet + 8) == 0
		    && std::find(closedConnections_.begin(), closedConnections_.end(), connection) == closedConnections_.end();
		if (!isNew || peers_.size() >= MaxPeers) {
			SendRaw(from, UDP_CLOSE, connection);
			return;
		}
		it = peers_.insert(peers_.end(), std::make_unique<peer>(from, connection, SDL_GetTicks()));
	}

	peer &p = **it;
	if (p.closed)
		return;
	p.at.port = from.port; // another one after its ChisLink restarted
	p.link.Receive(packet, size, SDL_GetTicks(), p.stream);
	if (!HandleFrames(p)) {
		LogError("Network: nonsense from {}", AddressToString(from.ip, from.port));
		Close(p);
	}
}

bool udp_net::HandleFrames(peer &from)
{
	size_t used = 0;
	while (!from.closed && from.stream.size() - used >= 4) {
		const uint32_t size = LoadLE32(from.stream.data() + used);
		if (size == 0 || size > MaxFrame)
			return false;
		if (from.stream.size() - used - 4 < size)
			break;
		const uint8_t *data = from.stream.data() + used + 4;
		used += 4 + size;
		if (!IsValid(data, size))
			return false;
		auto pkt = pktfty->make_packet(buffer_t(data, data + size));
		if (!hosting_)
			ReceiveLocally(*pkt);
		else if (from.plr != PLR_BROADCAST)
			Relay(from, *pkt);
		else if (pkt->Type() == PT_JOIN_REQUEST)
			HandleJoinRequest(from, *pkt);
		else
			return false;
	}
	from.stream.erase(from.stream.begin(), from.stream.begin() + used);
	return true;
}

plr_t udp_net::NextFree() const
{
	for (plr_t plr = 0; plr < Players.size(); plr++) {
		if (plr != plr_self && std::none_of(peers_.begin(), peers_.end(), [plr](const std::unique_ptr<peer> &p) { return p->plr == plr; }))
			return plr;
	}
	return PLR_BROADCAST;
}

/** As tcp_server::HandleReceiveNewPlayer, but one of the players is here. */
void udp_net::HandleJoinRequest(peer &from, packet &pkt)
{
	const plr_t newPlayer = NextFree();
	if (newPlayer == PLR_BROADCAST || plr_self == PLR_BROADCAST) {
		Close(from);
		return;
	}
	auto toOthers = pktfty->make_packet<PT_CONNECT>(PLR_MASTER, PLR_BROADCAST, newPlayer);
	for (auto &p : peers_) {
		if (p->plr == PLR_BROADCAST || p->closed)
			continue;
		WritePacket(*p, *toOthers);
		auto toNew = pktfty->make_packet<PT_CONNECT>(PLR_MASTER, PLR_BROADCAST, p->plr);
		WritePacket(from, *toNew);
	}
	auto self = pktfty->make_packet<PT_CONNECT>(PLR_MASTER, PLR_BROADCAST, plr_self);
	WritePacket(from, *self);
	auto accept = pktfty->make_packet<PT_JOIN_ACCEPT>(PLR_MASTER, PLR_BROADCAST, pkt.Cookie(), newPlayer, game_init_info);
	WritePacket(from, *accept);
	from.plr = newPlayer;
	ReceiveLocally(*toOthers);
}

/** As tcp_server::SendPacket. */
void udp_net::Relay(peer &from, packet &pkt)
{
	if (pkt.Source() != from.plr || pkt.Type() == PT_JOIN_REQUEST || pkt.Type() == PT_JOIN_ACCEPT || pkt.Type() == PT_CONNECT)
		return;

	plr_t dropped = PLR_BROADCAST;
	if (pkt.Type() == PT_DISCONNECT && pkt.NewPlayer() != from.plr)
		dropped = pkt.NewPlayer(); // it does not like to hear that itself

	for (auto &p : peers_) {
		if (p.get() == &from || p->closed || p->plr == PLR_BROADCAST)
			continue;
		if (p->plr == dropped)
			Close(*p);
		else if (pkt.Destination() == PLR_BROADCAST || pkt.Destination() == p->plr)
			WritePacket(*p, pkt);
	}
	if (pkt.Destination() == PLR_BROADCAST || pkt.Destination() == plr_self)
		ReceiveLocally(pkt);
}

void udp_net::ReceiveLocally(packet &pkt)
{
	if (plr_self == PLR_BROADCAST && pkt.Type() == PT_DISCONNECT)
		return; // we have left already
	if (pkt.Type() == PT_DISCONNECT && pkt.NewPlayer() == plr_self) {
		// Another player waited too long for us. base ends the program then.
		for (auto &p : peers_)
			Close(*p);
		if (hosting_)
			return;
		LoseEveryone();
		return;
	}
	RecvLocal(pkt);
}

/** The game goes on without the others. */
void udp_net::LoseEveryone()
{
	if (plr_self == PLR_BROADCAST)
		return;
	for (plr_t plr = 0; plr < Players.size(); plr++) {
		if (plr == plr_self || !IsConnected(plr))
			continue;
		auto pkt = pktfty->make_packet<PT_DISCONNECT>(PLR_MASTER, PLR_BROADCAST, plr, static_cast<leaveinfo_t>(LEAVE_DROP));
		RecvLocal(*pkt);
	}
}

void udp_net::WritePacket(peer &to, packet &pkt)
{
	const buffer_t frame = frame_queue::MakeFrame(pkt.Data());
	to.link.Write(frame.data(), frame.size());
}

void udp_net::send(packet &pkt)
{
	for (auto &p : peers_) {
		if (p->closed)
			continue;
		if (!hosting_) {
			WritePacket(*p, pkt);
			continue;
		}
		if (p->plr != PLR_BROADCAST && (pkt.Destination() == PLR_BROADCAST || pkt.Destination() == p->plr))
			WritePacket(*p, pkt);
	}
}

void udp_net::Close(peer &p)
{
	if (p.closed)
		return;
	p.closed = true;
	if (closedConnections_.size() >= 16)
		closedConnections_.erase(closedConnections_.begin());
	closedConnections_.push_back(p.link.Connection());
	for (int i = 0; i < 2 && socket_ != 0; i++)
		SendRaw(p.at, UDP_CLOSE, p.link.Connection());
}

void udp_net::DisconnectNet(plr_t plr)
{
	if (!hosting_)
		return;
	for (auto &p : peers_) {
		if (p->plr == plr)
			Close(*p);
	}
}

} // namespace net
} // namespace devilution
