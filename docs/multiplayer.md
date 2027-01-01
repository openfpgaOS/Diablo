# Multiplayer

Up to four players, over the link port. One player has the game, the others join it. There is no server.

| What is in the link port | Players | |
|---|---|---|
| ChisLink | up to 4 | over Wi-Fi, also with a PC |
| Game Boy Advance link cable | 2 | between two Pockets |
| Game Boy Advance Wireless Adapter | 2 to 4 | one on every Pocket |

With a ChisLink:

- **Pocket and Pocket**: directly, nothing else is needed.
- **Pocket and PC**: the PC runs [DevilutionX 1.5.5](https://github.com/diasurgical/devilutionX/releases/tag/1.5.5) and `tools/diablo_bridge.py`. Either can have the game.

All Pockets need the same version of the game. All players need the same kind of game data: Diablo, Hellfire or the shareware version. DevilutionX plays only with its own version number, so a newer one on the PC does not work.

## On the Pocket

Main menu, Multi Player, then **ChisLink (Wi-Fi)**, **Link cable** or **Wireless adapter**. The menu starts on what was found in the link port. Choose the same on every Pocket, and plug the cable or adapter in first.

Turning the Wi-Fi on takes up to a minute. A Bluetooth controller is gone for that time and comes back. It needs the ChisLink, so it does not work together with a cable or an adapter.

If the cable or adapter comes loose during a game, plug it back in: the others wait 45 seconds for you.

- **Create Public Game** starts a game. Others see it in their list when they are in the same network.
- **Public Games** lists the games over the cable or the adapters, or in the ChisLink's own network, and the one at the address that was joined last.
- **Join Game** takes an address; only the ChisLink needs it. On the pad, up and down change the last character, right adds one, left removes one. A game in another network is only found this way, once: it is in the list from then on.

Everyone in the network can join. There are no passwords, and nothing is encrypted.

Multiplayer heroes are not single-player heroes. There are ten, and they are saved in the same file as the stash. A stash from an older version of the game stays as it is. An older version ignores the heroes, but do not save with it: it was not tested whether it keeps them.

## The PC has the game

1. `python3 tools/diablo_bridge.py`
2. In DevilutionX: Multi Player, Client-Server (TCP), Create **Public** Game.
3. On the Pocket, choose the PC in the list or type its address.

The PC's firewall must let UDP port 6112 in.

## A Pocket has the game

1. Create the game on the Pocket.
2. On the PC: `python3 tools/diablo_bridge.py --join ADDRESS`, with the Pocket's address. Without it the bridge looks for a Pocket in its own network.
3. In DevilutionX: Multi Player, Client-Server (TCP), Join Game, address `127.0.0.1`, empty password.

If the PC cannot reach the Pocket's network (a router in between that translates addresses), enter the PC's address once on the Pocket with Join Game. It fails, but a Pocket with a game then announces itself to that address every three seconds, and the bridge answers there. Start the bridge without an address in this case.

## Packets

UDP, port 6112 of the player who has the game. All numbers are little-endian. Every packet starts with eight bytes:

| Bytes | |
|---|---|
| 0-1 | `DX` |
| 2 | Protocol version, 1 |
| 3 | Type |
| 4-7 | Number of the connection, chosen by the player who joins. 0 in types 1 and 2 |

| Type | |
|---|---|
| 1 QUERY | Is there a game? |
| 2 INFO | The answer, and the announcement. 1 byte: 1 if the rest is known, 0 if only the computer's name is; 3 unused; 32 bytes name of the computer; 24 bytes `GameData`; 4 names of players, 32 bytes each |
| 3 DATA | Three 32-bit numbers: number of this segment; number of the next segment that is expected; bitmap of the segments that came after that one (bit 0 is the expected one + 1). Then up to 1200 bytes of the stream |
| 4 CLOSE | The connection does not exist, or not any more |

The segments make a stream of bytes in each direction, in which nothing is lost, doubled or out of order. The stream is exactly what DevilutionX 1.5.5 sends over TCP without a password, so the bridge copies it without looking at it.

A segment is sent again after twice the round trip and 50 ms (100 ms to 2 s, doubled with each attempt), or when two later ones have arrived. At most six are under way. A side with nothing to say sends an empty DATA packet every second, and a connection that is silent for 30 seconds is over.

## In the source

- `dvlnet/udp_link.cpp`: the stream. `tools/tests/udp_link_test.cpp` tests it with a bad network.
- `dvlnet/udp_net.cpp`: games and players. The player who has the game does what `tcp_server.cpp` does on a PC.
- `nthread_pump()`: the others drop a player who is silent for too long (45 seconds), and a level can take a while to load. On a PC a thread answers meanwhile. Here loading calls this function after every block it reads.
