/*
 *  bunzip.c -- fast decompression of one bzip2 sector
 *
 *  Nearly every graphics file in devilutionx.mpq and fonts.mpq is stored as
 *  one small bzip2 stream per 4 KB sector.  The bzip2 library reads such a
 *  stream bit by bit through a state machine that can stop anywhere, and
 *  needs a buffer of up to 3.6 MB.  Here the whole sector is in memory, so
 *  this version keeps the bit buffer in a register and decodes a Huffman code
 *  with one table look-up.
 *
 *  Returns the number of bytes written, or -1 for everything that is not one
 *  complete, valid block with correct check sums.  The caller then uses the
 *  library, so results are the same in every case.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "extract.h"

#define BUNZIP_LOOKUP    9  /* bits of the look-up tables */
#define BUNZIP_MAX_CODE  16 /* longest code handled here; the format allows 20 */
#define BUNZIP_GROUPS    6
#define BUNZIP_SELECTORS 1024

struct bunzip_code {
	uint16_t lookup[1u << BUNZIP_LOOKUP];  /* symbol << 4 | bits, 0 for longer codes */
	uint32_t limit[BUNZIP_MAX_CODE + 1];   /* first code that is not of this length, 32 bits left aligned */
	int32_t  offset[BUNZIP_MAX_CODE + 1];  /* from the code to its place in `symbol` */
	uint16_t symbol[258];
};

static struct bunzip_code bunzip_codes[BUNZIP_GROUPS];
static uint32_t *bunzip_links;
static uint32_t bunzip_links_size;

extern unsigned int BZ2_crc32Table[256];

/* Returns 0 if the lengths don't make a valid code. */
static int bunzip_make_code(struct bunzip_code *c, const uint8_t *len, uint32_t symbols) {
	uint32_t count[BUNZIP_MAX_CODE + 1] = { 0 }, first[BUNZIP_MAX_CODE + 1], place[BUNZIP_MAX_CODE + 1];
	uint32_t i, n, code = 0, sum = 0;

	for (i = 0; i < symbols; i++) {
		count[len[i]]++;
	}
	for (n = 1; n <= BUNZIP_MAX_CODE; n++) {
		code <<= 1;
		first[n]     = code;
		place[n]     = sum;
		c->offset[n] = (int32_t)sum - (int32_t)code;
		code += count[n];
		sum  += count[n];
		if (code > 1u << n) {
			return 0;
		}
		/* all ones if the codes end here, so nothing is left for the longer ones */
		c->limit[n] = code == 1u << n ? 0xFFFFFFFFu : code << (32 - n);
	}
	memset(c->lookup, 0, sizeof c->lookup);
	for (i = 0; i < symbols; i++) {
		n = len[i];
		c->symbol[place[n]++] = (uint16_t)i;
		if (n <= BUNZIP_LOOKUP) {
			uint32_t entries = 1u << (BUNZIP_LOOKUP - n), entry = i << 4 | n;
			uint16_t *l = &c->lookup[first[n]++ << (BUNZIP_LOOKUP - n)];
			do {
				*l++ = (uint16_t)entry;
			} while (--entries != 0);
		}
	}
	return 1;
}

int32_t libmpq__bunzip_fast(const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t out_size) {
	const uint8_t *p = in, *const end = in + in_size, *const last = end - 1;
	uint32_t buf = 0, bits = 0, over = 0, v;
	uint32_t block_crc, crc, origin, groups, selectors, symbols, used = 0, size = 0, room, i, j;
	uint8_t list[256], length[258], selector[BUNZIP_SELECTORS], order[BUNZIP_GROUPS];
	uint32_t count[256];
	uint32_t *links;
	uint8_t *o = out, *const out_end = out + out_size;

/* At least 16 valid bits, left aligned in `buf`.  Behind the end of the input
 * the bits are zero, and `over` counts them. */
#define NEED16()                                                            \
	do {                                                                \
		if (bits < 16) {                                            \
			if (p < last) {                                     \
				buf |= ((uint32_t)p[0] << 8 | p[1]) << (16 - bits); \
				p += 2;                                     \
			} else {                                            \
				if (p < end) {                              \
					buf |= ((uint32_t)*p++ << 8) << (16 - bits); \
					over += 8;                          \
				} else {                                    \
					over += 16;                         \
				}                                           \
				if (over > 64) {                            \
					return -1;                          \
				}                                           \
			}                                                   \
			bits += 16;                                         \
		}                                                           \
	} while (0)
#define SKIP(n)                                                             \
	do {                                                                \
		buf <<= (n);                                                \
		bits -= (n);                                                \
	} while (0)
/* 1 to 16 bits */
#define GET(var, n)                                                         \
	do {                                                                \
		NEED16();                                                   \
		var = buf >> (32 - (n));                                    \
		SKIP(n);                                                    \
	} while (0)
#define EXPECT(value, n)                                                    \
	do {                                                                \
		GET(v, n);                                                  \
		if (v != (value)) {                                         \
			return -1;                                          \
		}                                                           \
	} while (0)

	/* "BZh1" to "BZh9", start of a block, check sum, not "randomised" */
	EXPECT(0x425Au, 16);
	EXPECT(0x68u, 8);
	GET(v, 8);
	if (v < '1' || v > '9' || out_size > 65536) {
		return -1;
	}
	EXPECT(0x3141u, 16);
	EXPECT(0x5926u, 16);
	EXPECT(0x5359u, 16);
	GET(block_crc, 16);
	GET(v, 16);
	block_crc = block_crc << 16 | v;
	EXPECT(0u, 1);
	GET(origin, 8);
	GET(v, 16);
	origin = origin << 16 | v;

	/* the byte values in use */
	{
		uint32_t rows, row;
		GET(rows, 16);
		for (i = 0; i < 16; i++) {
			if (rows & 0x8000u >> i) {
				GET(row, 16);
				for (j = 0; j < 16; j++) {
					if (row & 0x8000u >> j) {
						list[used++] = (uint8_t)(i << 4 | j);
					}
				}
			}
		}
	}
	if (used == 0) {
		return -1;
	}
	symbols = used + 2;

	/* which code is used for each 50 symbols */
	GET(groups, 3);
	GET(selectors, 15);
	if (groups < 2 || groups > BUNZIP_GROUPS || selectors < 1 || selectors > BUNZIP_SELECTORS) {
		return -1;
	}
	for (i = 0; i < groups; i++) {
		order[i] = (uint8_t)i;
	}
	for (i = 0; i < selectors; i++) {
		uint8_t g;
		NEED16();
		for (j = 0; buf & 0x80000000u; j++) {
			if (j + 1 >= groups) {
				return -1;
			}
			SKIP(1);
		}
		SKIP(1);
		g = order[j];
		for (; j != 0; j--) {
			order[j] = order[j - 1];
		}
		order[0] = selector[i] = g;
	}

	/* the codes */
	for (i = 0; i < groups; i++) {
		uint32_t n;
		GET(n, 5);
		for (j = 0; j < symbols; j++) {
			for (;;) {
				if (n < 1 || n > BUNZIP_MAX_CODE) {
					return -1;
				}
				NEED16();
				if (!(buf & 0x80000000u)) {
					SKIP(1);
					break;
				}
				n += buf & 0x40000000u ? -1u : 1u;
				SKIP(2);
			}
			length[j] = (uint8_t)n;
		}
		if (!bunzip_make_code(&bunzip_codes[i], length, symbols)) {
			return -1;
		}
	}

	/* 4 equal bytes are followed by a repeat count, so there can be 5 for 4 */
	room = out_size + out_size / 4 + 1;
	if (bunzip_links_size < room) {
		free(bunzip_links);
		bunzip_links_size = 0;
		if ((bunzip_links = malloc(room * sizeof *bunzip_links)) == NULL) {
			return -1;
		}
		bunzip_links_size = room;
	}
	links = bunzip_links;
	memset(count, 0, sizeof count);

	/* Huffman codes, "move to front" list, runs of the first byte in the list */
	{
		const struct bunzip_code *code = NULL;
		const uint8_t *next_selector = selector, *const selector_end = selector + selectors;
		const uint32_t end_symbol = used + 1;
		uint32_t left = 0, run = 0, weight = 1;

		for (;;) {
			uint32_t entry, n, symbol;

			if (left == 0) {
				if (next_selector == selector_end) {
					return -1;
				}
				code = &bunzip_codes[*next_selector++];
				left = 50;
			}
			left--;

			NEED16();
			entry = code->lookup[buf >> (32 - BUNZIP_LOOKUP)];
			if (entry != 0) {
				n      = entry & 15;
				symbol = entry >> 4;
			} else {
				for (n = BUNZIP_LOOKUP + 1; buf >= code->limit[n] && code->limit[n] != 0xFFFFFFFFu; n++) {
					if (n == BUNZIP_MAX_CODE) {
						return -1;
					}
				}
				symbol = code->symbol[(int32_t)(buf >> (32 - n)) + code->offset[n]];
			}
			SKIP(n);

			if (symbol < 2) {
				run += weight << symbol;
				weight <<= 1;
				if (weight > 1u << 20) {
					return -1;
				}
				continue;
			}
			if (run != 0) {
				uint32_t c = list[0], *stop;
				if (run > room - size) {
					return -1;
				}
				count[c] += run;
				stop = links + size + run;
				for (uint32_t *l = links + size; l != stop; l++) {
					*l = c;
				}
				size  += run;
				run    = 0;
				weight = 1;
			}
			if (symbol == end_symbol) {
				break;
			}
			if (size == room) {
				return -1;
			}
			{
				uint8_t *l = list + symbol - 1;
				uint32_t c = *l;
				while (l - list >= 4) {
					uint8_t b0 = l[-1], b1 = l[-2], b2 = l[-3], b3 = l[-4];
					l[0]  = b0;
					l[-1] = b1;
					l[-2] = b2;
					l[-3] = b3;
					l -= 4;
				}
				for (; l != list; l--) {
					*l = l[-1];
				}
				*l = (uint8_t)c;
				count[c]++;
				links[size++] = c;
			}
		}
	}
	if (origin >= size) {
		return -1;
	}

	/* end of the stream: only one block, and the same check sum again */
	EXPECT(0x1772u, 16);
	EXPECT(0x4538u, 16);
	EXPECT(0x5090u, 16);
	EXPECT(block_crc >> 16, 16);
	EXPECT(block_crc & 0xFFFFu, 16);
	if (over > bits) {
		return -1;
	}
#undef NEED16
#undef SKIP
#undef GET
#undef EXPECT

	/* undo the Burrows-Wheeler transform: each byte gets the place of the one after it */
	for (i = 0, j = 0; i < 256; i++) {
		v        = count[i];
		count[i] = j;
		j       += v;
	}
	for (i = 0; i < size; i++) {
		links[count[links[i] & 0xFF]++] |= i << 8;
	}

	/* output with the repeat counts, and the check sum */
	{
		uint32_t link = links[origin] >> 8, equal = 0, previous = 256;

		crc = 0xFFFFFFFFu;
		for (i = size; i != 0; i--) {
			uint32_t c;
			link = links[link];
			c    = link & 0xFF;
			link >>= 8;
			if (equal == 4) {
				if (c > (uint32_t)(out_end - o)) {
					return -1;
				}
				for (; c != 0; c--) {
					*o++ = (uint8_t)previous;
					crc  = crc << 8 ^ BZ2_crc32Table[crc >> 24 ^ previous];
				}
				equal    = 0;
				previous = 256;
				continue;
			}
			if (o == out_end) {
				return -1;
			}
			*o++ = (uint8_t)c;
			crc  = crc << 8 ^ BZ2_crc32Table[crc >> 24 ^ c];
			if (c == previous) {
				equal++;
			} else {
				equal    = 1;
				previous = c;
			}
		}
		if (equal == 4 || ~crc != block_crc) {
			return -1;
		}
	}
	return (int32_t)(o - out);
}
