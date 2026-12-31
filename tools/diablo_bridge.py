#!/usr/bin/env python3
"""Lets Diablo on the Analogue Pocket play with DevilutionX on a PC.

The Pocket has UDP but no TCP, and DevilutionX on a PC plays over TCP. This
program carries the one in the other. Run it on the PC, with nothing but Python
3.8 or later. The PC needs DevilutionX 1.5.5, the version of the Pocket's game.

The PC has the game (start the bridge at any time):
    python3 diablo_bridge.py
  In DevilutionX: Multi Player, Client-Server (TCP), Create Public Game.
  On the Pocket the PC's address is in the list, or is typed in.

A Pocket has the game:
    python3 diablo_bridge.py --join 192.168.1.50
  In DevilutionX: Multi Player, Client-Server (TCP), Join Game, address 127.0.0.1, no password.
  Without an address the bridge looks for the Pocket in its own network.

docs/multiplayer.md describes the packets.
"""
import argparse
import os
import select
import socket
import struct
import sys
import time

PORT = 6112
QUERY, INFO, DATA, CLOSE = 1, 2, 3, 4
VERSION = 1
MAX_PAYLOAD = 1200
WINDOW = 6
KEEP_ALIVE = 1.0
PEER_TIMEOUT = 30.0
DESCRIPTION = struct.Struct("<B3x32s24s128s")
DATA_HEADER = struct.Struct("<III")
MASK = 0xFFFFFFFF


def header(kind, connection):
    return b"DX" + bytes([VERSION, kind]) + struct.pack("<I", connection)


def read_header(packet):
    if len(packet) < 8 or packet[:2] != b"DX" or packet[2] != VERSION:
        return 0, 0
    return packet[3], struct.unpack_from("<I", packet, 4)[0]


class Segment:
    def __init__(self, data):
        self.data = data
        self.sent_at = 0.0
        self.tries = 0
        self.arrived = False
        self.missing = False


class Link:
    """A reliable, ordered stream of bytes over UDP packets: udp_link.cpp in Python."""

    def __init__(self, connection, now):
        self.connection = connection
        self.pending = bytearray()
        self.segments = []
        self.first = 0
        self.round_trip = None
        self.timeout = 0.3
        self.next = 0
        self.early = {}
        self.acknowledge = False
        self.last_heard = now
        self.last_sent = now

    def idle(self):
        return not self.pending and not self.segments

    def _arrived(self, segment, now):
        if segment.arrived:
            return
        segment.arrived = True
        if segment.tries == 1:
            trip = now - segment.sent_at
            self.round_trip = trip if self.round_trip is None else (self.round_trip * 7 + trip) / 8
            self.timeout = min(max(self.round_trip * 2 + 0.05, 0.1), 2.0)

    def receive(self, packet, now):
        """Takes a DATA packet. Returns what the stream gained."""
        if len(packet) < 8 + DATA_HEADER.size:
            return b""
        self.last_heard = now
        number, following, later = DATA_HEADER.unpack_from(packet, 8)
        count = (following - self.first) & MASK
        if count <= len(self.segments):
            for segment in self.segments[:count]:
                self._arrived(segment, now)
            del self.segments[:count]
            self.first = following
            later_ones = 0
            for i in range(min(len(self.segments), 33) - 1, -1, -1):
                segment = self.segments[i]
                if i > 0 and later >> (i - 1) & 1:
                    self._arrived(segment, now)
                if segment.arrived:
                    later_ones += 1
                elif later_ones >= 2 and segment.tries == 1:
                    segment.missing = True

        data = packet[8 + DATA_HEADER.size:]
        if not data:
            return b""
        self.acknowledge = True
        ahead = (number - self.next) & MASK
        if ahead > 32:
            return b""
        self.early.setdefault(number, data)
        out = []
        while self.next in self.early:
            out.append(self.early.pop(self.next))
            self.next = (self.next + 1) & MASK
        return b"".join(out)

    def poll(self, now):
        """Yields the packets that are due."""
        while self.pending and len(self.segments) < WINDOW:
            self.segments.append(Segment(bytes(self.pending[:MAX_PAYLOAD])))
            del self.pending[:MAX_PAYLOAD]
        for i, segment in enumerate(self.segments):
            if segment.arrived:
                continue
            timeout = min(self.timeout * 2 ** min(max(segment.tries - 1, 0), 4), 2.0)
            if segment.tries == 0 or segment.missing or now - segment.sent_at >= timeout:
                segment.sent_at = now
                segment.missing = False
                segment.tries += 1
                yield self._packet((self.first + i) & MASK, segment.data, now)
        if self.acknowledge or now - self.last_sent >= KEEP_ALIVE:
            yield self._packet(self.first, b"", now)

    def _packet(self, number, data, now):
        self.acknowledge = False
        self.last_sent = now
        later = 0
        for early in self.early:
            later |= 1 << ((early - self.next - 1) & MASK)
        return header(DATA, self.connection) + DATA_HEADER.pack(number, self.next, later) + data


class Peer:
    def __init__(self, address, connection, tcp, now):
        self.address = address
        self.link = Link(connection, now)
        self.tcp = tcp
        self.to_tcp = bytearray()
        self.tcp_closed = False


class Bridge:
    def __init__(self, args):
        self.args = args
        self.peers = {}
        self.closed = []
        self.checked = -10.0
        self.running = False
        self.found = {}  # Pockets with a game: address -> (time, names of the players)
        self.waiting = []  # PCs that want to join, until a Pocket is found: (tcp, since)
        self.asked = -10.0
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.udp.setblocking(False)
        self.udp.bind((args.address, args.udp_port))
        self.listener = None
        if args.join is not None:
            self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            if os.name != "nt":
                self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.listener.bind(("127.0.0.1", args.tcp_port))
            self.listener.listen(4)
            self.listener.setblocking(False)

    def send(self, packet, address):
        try:
            self.udp.sendto(packet, address)
        except OSError:
            pass  # as good as lost

    # The PC has the game

    def connect_game(self):
        try:
            return socket.create_connection((self.args.game, self.args.tcp_port), timeout=1)
        except OSError:
            return None

    def game_runs(self, now):
        if now - self.checked > 3:
            self.checked = now
            tcp = self.connect_game()
            if tcp:
                tcp.close()
            if self.running != bool(tcp):
                self.running = bool(tcp)
                print("The game is there." if tcp else "There is no game.", flush=True)
        return self.running

    # A Pocket has the game

    def look_for_pocket(self, now):
        if self.waiting and now - self.asked > 1:
            self.asked = now
            self.send(header(QUERY, 0), (self.args.join or "255.255.255.255", self.args.udp_port))
        for tcp, since in list(self.waiting):
            games = [a for a, (heard, _) in self.found.items() if now - heard < 10]
            if games:
                self.waiting.remove((tcp, since))
                address = max(games, key=lambda a: self.found[a][0])
                print(f"Joining the game at {address[0]} ({self.found[address][1]}).", flush=True)
                self.add(address, struct.unpack("<I", os.urandom(4))[0], tcp, now)
            elif now - since > 8:
                self.waiting.remove((tcp, since))
                tcp.close()
                print("No Pocket with a game answers. If it is in another network, give its address"
                      " (the Pocket shows it), or enter this PC's address on it once.", flush=True)

    # Both

    def add(self, address, connection, tcp, now):
        tcp.setblocking(False)
        tcp.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.peers[connection] = Peer(address, connection, tcp, now)
        return self.peers[connection]

    def close(self, peer, why):
        print(f"{peer.address[0]}: {why}", flush=True)
        peer.tcp.close()
        for _ in range(2):
            self.send(header(CLOSE, peer.link.connection), peer.address)
        self.closed = self.closed[-15:] + [peer.link.connection]
        self.peers.pop(peer.link.connection, None)

    def handle(self, packet, address, now):
        kind, connection = read_header(packet)
        if kind == QUERY and self.listener is None:
            if self.game_runs(now):
                name = socket.gethostname().encode("utf-8", "replace")[:31]
                self.send(header(INFO, 0) + DESCRIPTION.pack(0, name, b"", b""), address)
        elif kind == INFO and self.listener is not None and len(packet) >= 8 + DESCRIPTION.size:
            _, _, _, players = DESCRIPTION.unpack_from(packet, 8)
            names = [players[i:i + 32].split(b"\0")[0].decode("utf-8", "replace") for i in range(0, 128, 32)]
            if not self.args.join or address[0] == self.args.join:
                self.found[address] = (now, ", ".join(filter(None, names)))
        elif kind == DATA:
            peer = self.peers.get(connection)
            if peer and peer.address[0] != address[0]:
                return
            if peer is None:
                new = (self.listener is None and len(packet) > 20 and connection not in self.closed
                       and packet[8:12] == b"\0\0\0\0" and len(self.peers) < 8)
                tcp = self.connect_game() if new else None
                if tcp is None:
                    self.send(header(CLOSE, connection), address)
                    return
                print(f"{address[0]}: joins.", flush=True)
                peer = self.add(address, connection, tcp, now)
            peer.address = address
            peer.to_tcp += peer.link.receive(packet, now)
        elif kind == CLOSE:
            peer = self.peers.get(connection)
            if peer and peer.address[0] == address[0]:
                self.flush_tcp(peer)
                self.close(peer, "has left.")

    @staticmethod
    def flush_tcp(peer):
        """Returns False when the connection is broken."""
        try:
            while peer.to_tcp:
                del peer.to_tcp[:peer.tcp.send(peer.to_tcp)]
        except BlockingIOError:
            pass
        except OSError:
            return False
        return True

    def step(self):
        peers = list(self.peers.values())
        # Until the Pocket has what was read so far, the rest can wait in the PC.
        read = [self.udp] + [p.tcp for p in peers if not p.tcp_closed and len(p.link.pending) < 65536]
        if self.listener:
            read.append(self.listener)
        busy = any(not p.link.idle() for p in peers)
        ready, _, _ = select.select(read, [p.tcp for p in peers if p.to_tcp], [], 0.01 if busy else 0.1)
        now = time.monotonic()

        if self.udp in ready:
            for _ in range(64):
                try:
                    packet, address = self.udp.recvfrom(2048)
                except BlockingIOError:
                    break
                except OSError:
                    continue  # Windows: an earlier packet did not arrive
                self.handle(packet, address, now)
        if self.listener and self.listener in ready:
            try:
                self.waiting.append((self.listener.accept()[0], now))
            except OSError:
                pass
        if self.listener:
            self.look_for_pocket(now)

        for peer in list(self.peers.values()):
            if peer.tcp in ready:
                try:
                    data = peer.tcp.recv(65536)
                except BlockingIOError:
                    data = None
                except OSError:
                    data = b""
                if data:
                    peer.link.pending += data
                elif data is not None:
                    peer.tcp_closed = True
            for packet in peer.link.poll(now):
                self.send(packet, peer.address)
            if not self.flush_tcp(peer):
                peer.tcp_closed = True
            if peer.tcp_closed and peer.link.idle():
                self.close(peer, "the PC has closed the connection.")
            elif now - peer.link.last_heard > PEER_TIMEOUT:
                self.close(peer, "does not answer any more.")

    def run(self):
        while True:
            self.step()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--join", metavar="POCKET", nargs="?", const="",
                        help="the PC joins the game of the Pocket with this address (default: look for one)")
    parser.add_argument("--game", metavar="PC", default="127.0.0.1",
                        help="the computer with the game, if it is not this one")
    parser.add_argument("--address", default="", help="use only the network in which this PC has this address")
    parser.add_argument("--udp-port", type=int, default=PORT, help=f"port of the Pocket's game ({PORT})")
    parser.add_argument("--tcp-port", type=int, default=PORT, help=f"port of the PC's game ({PORT})")
    args = parser.parse_args()
    if args.join:
        args.join = socket.gethostbyname(args.join)
    try:
        bridge = Bridge(args)
    except OSError as error:
        hint = " End the game that DevilutionX has, then start the bridge again." if args.join is not None else ""
        sys.exit(f"Cannot use UDP port {args.udp_port}{hint and f' or TCP port {args.tcp_port}'}: {error}.{hint}")
    if args.join is None:
        print(f"Waiting for Pockets on UDP port {args.udp_port}. The game is at {args.game}:{args.tcp_port}.", flush=True)
    else:
        print("Join 127.0.0.1 in DevilutionX to play with the Pocket.", flush=True)
    try:
        bridge.run()
    except KeyboardInterrupt:
        for peer in list(bridge.peers.values()):
            bridge.close(peer, "the bridge ends.")


if __name__ == "__main__":
    main()
