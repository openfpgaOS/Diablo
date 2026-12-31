// udp_link_test: two links with a bad network between them. Everything must
// arrive, once and in order. Time is simulated. Exits with 0 if it did.
//   S=src/diablo/devilutionx/Source
//   c++ -std=gnu++20 -I $S tools/tests/udp_link_test.cpp $S/dvlnet/udp_link.cpp -o /tmp/t && /tmp/t
#include <cstdio>
#include <random>

#include "dvlnet/udp_link.h"

using namespace devilution::net;

struct Flying {
	uint32_t at;
	std::vector<uint8_t> packet;
};

static bool Run(int loss, int duplicates, uint32_t delay, uint32_t jitter, unsigned seed)
{
	std::mt19937 random(seed);
	uint32_t now = 0xFFFFF000; // the clock wraps around on the way
	udp_link link[2] = { { 7, now }, { 7, now } };
	std::vector<Flying> flying[2];
	std::vector<uint8_t> written[2], read[2];
	uint32_t packets = 0, steps = 0;
	constexpr size_t Total = 300000;
	for (; steps < 3000000; steps++, now++) {
		for (int i = 0; i < 2; i++) {
			if (steps % 50 == 0 && written[i].size() < Total) { // turns, and at times a level
				std::vector<uint8_t> data(random() % 40 == 0 ? 20000 : 30 + random() % 100);
				for (uint8_t &b : data)
					b = random();
				link[i].Write(data.data(), data.size());
				written[i].insert(written[i].end(), data.begin(), data.end());
			}
			link[i].Poll(now, [&](const uint8_t *packet, size_t size) {
				packets++;
				if (random() % 50 == 0)
					return false; // the OS had no room
				for (int n = static_cast<int>(random() % 100) < duplicates ? 2 : 1; n > 0; n--) {
					if (static_cast<int>(random() % 100) >= loss)
						flying[i].push_back({ now + delay + static_cast<uint32_t>(jitter ? random() % jitter : 0), { packet, packet + size } });
				}
				return true;
			});
			for (size_t f = 0; f < flying[i].size();) {
				if (static_cast<int32_t>(now - flying[i][f].at) < 0) {
					f++;
					continue;
				}
				const Flying arrived = std::move(flying[i][f]);
				flying[i].erase(flying[i].begin() + f);
				link[1 - i].Receive(arrived.packet.data(), arrived.packet.size(), now, read[1 - i]);
			}
		}
		if (written[0].size() >= Total && written[1].size() >= Total && link[0].IsIdle() && link[1].IsIdle())
			break;
	}
	const bool ok = read[0] == written[1] && read[1] == written[0] && !read[0].empty();
	std::printf("%s loss %d%% duplicates %d%% delay %u+%u ms: %.1f s, %u packets\n", ok ? "ok  " : "FAIL", loss, duplicates, delay, jitter,
	    steps / 1000.0, packets);
	return ok;
}

int main()
{
	bool ok = true;
	unsigned seed = 1;
	for (int loss : { 0, 5, 20, 40 }) {
		ok &= Run(loss, 0, 5, 0, seed++);
		ok &= Run(loss, 10, 20, 30, seed++);
		ok &= Run(loss, 5, 100, 200, seed++);
	}
	return ok ? 0 : 1;
}
