/**
 * @file of_blit.cpp
 *
 * [of] Scene drawing through the sprite blitter, see of_blit.hpp.
 */
#include "engine/render/of_blit.hpp"

#ifdef OPENFPGAOS

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdlib.h>
#include <cstring>
#include <iterator>

#include <SDL_endian.h>

#include "engine/backbuffer_state.hpp"
#include "engine/palette.h"
#include "engine/render/dun_render.hpp"
#include "levels/gendung.h"
#include "lighting.h"
#include "utils/attributes.h"

#include "of_cache.h"
#include "of_caps.h"

/* Feeds the audio ring (sdl/of_aulib.cpp). */
extern "C" void of_aulib_pump(void);

/* Feature bit of the core (HW_FEATURES bit 5, free until now). */
#ifndef OF_HW_BLIT2D
#define OF_HW_BLIT2D (1 << 5)
#endif

namespace devilution {

bool BlitSceneActive;

namespace {

/* ---- hardware interface ------------------------------------------------ */

struct BlitRegs {
	volatile uint32_t ctrl;  // write 1: reset
	volatile uint32_t ring;  // address of the ring of 2048 commands (64 KB aligned)
	volatile uint32_t tail;  // number of commands issued (16 bits)
	volatile uint32_t done;  // number of commands whose pixels are in memory (16 bits), bit 31: busy
	volatile uint32_t blend; // address of the 64 KB blend table (256-byte aligned)
};

struct Command {
	/* The blitter starts a command only when it reads the right tag. The write-back of a cache line can arrive later
	 * than the write to `tail`, and everything flushed before this line is in memory once the tag is. */
	uint32_t tag;
	uint32_t map;     // colour table (256-byte aligned) | flags
	uint32_t dst;     // address of the bottom left pixel of the sprite
	uint32_t columns; // width | first visible column << 10 | end of the visible columns << 20
	uint32_t rows;    // first visible row (from the bottom) | end of the visible rows << 10 | pitch << 20
	uint32_t length;  // bytes of run data
	uint32_t src;     // address of the first run
	uint32_t unused;
};
static_assert(sizeof(Command) == 32);

constexpr uint32_t FlagMap = 1;    // translate through the colour table
constexpr uint32_t FlagBlend = 2;  // then paletteTransparencyLookup[colour][pixel in memory]
constexpr uint32_t FlagTables = 4; // colour or blend tables have changed since the last command
constexpr uint32_t FlagHoles = 8;  // pixels of value 0 are not drawn
constexpr uint32_t TagMagic = 0xB2D50000;
constexpr uint32_t RingCommands = 2048;

BlitRegs *Regs;
Command *Ring;
uint32_t Head;   // commands issued
uint32_t Kicked; // commands the blitter knows about
uint32_t NextFlags;
bool Probed;

/* ---- scene ------------------------------------------------------------- */

uint32_t SceneBase;
int ScenePitch;
int SceneWidth;
int SceneHeight;
bool BlendTableDirty = true;
alignas(256) uint8_t BlackMap[256]; // tiles at the last light level are drawn black whatever the light table says

constexpr unsigned MaxMapCopies = 8;
alignas(256) uint8_t MapCopies[MaxMapCopies][256];
const uint8_t *MapCopySource[MaxMapCopies];
unsigned NumMapCopies;

constexpr unsigned NumOutlineMaps = 4;
alignas(256) uint8_t OutlineMaps[NumOutlineMaps][256]; // one colour each: every pixel gets the colour of the outline
unsigned OutlineMapsUsed;

/* ---- composed cells ---------------------------------------------------- */

constexpr int CellWidth = TILE_WIDTH;
constexpr int BlockSize = 32;
constexpr int MaxCellHeight = 8 * BlockSize;
constexpr int RowGroup = 8; // the run data can be entered at every 8th row
constexpr size_t OffsetEntries = MaxCellHeight / RowGroup;
constexpr size_t ArenaBytes = 3 * 1024 * 1024;

enum CellKind : uint8_t {
	Floor,       // DrawFloor: the first two tiles, solid
	Solid,       // DrawCell without transparency
	Transparent, // DrawCell with transparency
	NumCellKinds
};

/** One run-length sprite in the arena; the offsets of its row groups lie in front of the data. */
struct CellPart {
	uint32_t data; // arena offset, 0 = nothing to draw
	uint16_t size;
	uint16_t height;
};

struct CellEntry {
	CellPart opaque;
	CellPart blended;
};

CellEntry *Cells; // [levelPieceId * NumCellKinds + kind]; opaque.height == NotComposed until used
uint8_t *Arena;
size_t ArenaUsed;
const void *ArenaCels;
CellPart BlackDiamond;
constexpr uint16_t NotComposed = 0xFFFF;

/* ---- helpers ----------------------------------------------------------- */

DVL_ALWAYS_INLINE void FlushLine(const void *p)
{
	__asm__ volatile(".insn i 0x0F, 2, x0, %0, 2" ::"r"(p) : "memory"); // cbo.flush
}

void FlushRange(const void *p, size_t size)
{
	uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~static_cast<uintptr_t>(63);
	const uintptr_t end = reinterpret_cast<uintptr_t>(p) + size;
	for (; a < end; a += 64)
		FlushLine(reinterpret_cast<const void *>(a));
}

DVL_ALWAYS_INLINE uint32_t Address(const void *p)
{
	return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
}

void Kick()
{
	if (Kicked == Head)
		return;
	if ((Head & 1) != 0)
		FlushLine(&Ring[Head & (RingCommands - 1)]);
	Kicked = Head;
	Regs->tail = Head & 0xFFFF;
}

/** Waits until at most `left` commands are unfinished. Gives the blitter up for good if it does not answer. */
bool WaitFor(uint32_t left)
{
	Kick();
	for (uint32_t n = 0; n < 20000000; ++n) {
		if (((Head - Regs->done) & 0xFFFF) <= left)
			return true;
	}
	std::printf("[of] blitter: no answer (%u issued, %u done), back to software drawing\n",
	    static_cast<unsigned>(Head & 0xFFFF), static_cast<unsigned>(Regs->done));
	BlitSceneActive = false;
	Regs = nullptr;
	return false;
}

DVL_ATTRIBUTE_HOT void Emit(int x, int y, int width, int height, const uint8_t *src, uint32_t size, const uint8_t *map, uint32_t flags)
{
	const int y0 = std::max(0, y - SceneHeight + 1);
	const int y1 = std::min(height, y + 1);
	const int x0 = std::max(0, -x);
	/* Some monster sprites have pixel runs that pass the end of their row. ClxDraw writes these pixels unless the
	 * sprite is clipped at a side, so the visible columns end at the edge of the view, not at the width. */
	const bool clipped = x < 0 || x + width > SceneWidth;
	const int x1 = clipped ? std::min(width, SceneWidth - x) : std::min(1023, SceneWidth - x);
	if (y0 >= y1 || x0 >= x1)
		return;
	if ((Head & 63) == 0 && ((Head - Regs->done) & 0xFFFF) > RingCommands - 80 && !WaitFor(RingCommands / 2))
		return;
	Command &c = Ring[Head & (RingCommands - 1)];
	c.tag = TagMagic | (Head & 0xFFFF);
	c.map = Address(map) | flags | NextFlags;
	c.dst = SceneBase + static_cast<uint32_t>(y * ScenePitch + x);
	c.columns = static_cast<uint32_t>(width) | static_cast<uint32_t>(x0) << 10 | static_cast<uint32_t>(x1) << 20;
	c.rows = static_cast<uint32_t>(y0) | static_cast<uint32_t>(y1) << 10 | static_cast<uint32_t>(ScenePitch) << 20;
	c.length = size;
	c.src = Address(src);
	NextFlags = 0;
	++Head;
	if ((Head & 1) == 0) {
		FlushLine(&c);
		if ((Head & 7) == 0) {
			Kicked = Head;
			Regs->tail = Head & 0xFFFF;
		}
	}
}

/** Address of a colour table the blitter can use: light tables as they are, others through an aligned copy. */
const uint8_t *AlignedMap(const uint8_t *trn)
{
	const auto offset = static_cast<uintptr_t>(trn - LightTables[0].data());
	if (offset < sizeof(LightTables))
		return trn;
	for (unsigned i = 0; i < NumMapCopies; ++i) {
		if (MapCopySource[i] == trn)
			return MapCopies[i];
	}
	if (NumMapCopies == MaxMapCopies) {
		if (!WaitFor(0))
			return trn;
		NumMapCopies = 0;
		NextFlags |= FlagTables;
	}
	uint8_t *copy = MapCopies[NumMapCopies];
	std::memcpy(copy, trn, 256);
	FlushRange(copy, 256);
	MapCopySource[NumMapCopies++] = trn;
	return copy;
}

/* ---- composing --------------------------------------------------------- */

/* The sprite of a cell is written straight from the runs of its tiles. Dozens of new cells can come into view in one
 * picture while the player walks, so this has to be quick. */

/** Calls fn(row, x, count, pixels) for every run of a micro tile, rows counted from the bottom. */
template <typename Fn>
bool ForEachRun(TileType tile, const uint8_t *src, Fn &&fn)
{
	const auto lowerLeft = [&] {
		for (int i = 1; i <= 16; ++i) {
			src += 2 * (i & 1);
			fn(i - 1, BlockSize - 2 * i, 2 * i, src);
			src += 2 * i;
		}
	};
	const auto lowerRight = [&] {
		for (int i = 1; i <= 16; ++i) {
			fn(i - 1, 0, 2 * i, src);
			src += 2 * i + 2 * (i & 1);
		}
	};
	const auto fullRows = [&](int from) {
		for (int row = from; row < BlockSize; ++row, src += BlockSize)
			fn(row, 0, BlockSize, src);
	};
	switch (tile) {
	case TileType::Square:
		fullRows(0);
		return true;
	case TileType::TransparentSquare:
		for (int row = 0; row < BlockSize; ++row) {
			for (int x = 0; x < BlockSize;) {
				const auto v = static_cast<int8_t>(*src++);
				if (v > 0) {
					if (x + v > BlockSize)
						return false;
					fn(row, x, v, src);
					src += v;
					x += v;
				} else if (v < 0) {
					x -= v;
				} else {
					return false;
				}
			}
		}
		return true;
	case TileType::LeftTriangle:
		lowerLeft();
		for (int i = 1; i <= 15; ++i) {
			src += 2 * (i & 1);
			fn(15 + i, 2 * i, BlockSize - 2 * i, src);
			src += BlockSize - 2 * i;
		}
		return true;
	case TileType::RightTriangle:
		lowerRight();
		for (int i = 1; i <= 15; ++i) {
			fn(15 + i, 0, BlockSize - 2 * i, src);
			src += BlockSize - 2 * i + 2 * (i & 1);
		}
		return true;
	case TileType::LeftTrapezoid:
		lowerLeft();
		fullRows(16);
		return true;
	case TileType::RightTrapezoid:
		lowerRight();
		fullRows(16);
		return true;
	}
	return false;
}

struct CellTile {
	const uint8_t *src; // nullptr: nothing here
	TileType type;
	MaskType mask;
};

struct TileRun {
	const uint8_t *pixels;
	uint8_t row; // from the bottom of the tile
	uint8_t x;
	uint8_t count;
};

/* At most 32 runs in a row, one more where the mask starts, and the end mark. */
constexpr size_t MaxTileRuns = BlockSize * (BlockSize + 1) + 1;
TileRun LeftRuns[MaxTileRuns];
TileRun RightRuns[MaxTileRuns];

/** Lists the runs of a micro tile that belong to the opaque or to the blended part of the cell, bottom row first. */
void ListRuns(const CellTile &tile, bool blended, TileRun *out)
{
	// Columns before `edge` belong to one part and the others to the other one (see RenderLine in dun_render.cpp).
	int edge = 0;
	int slope = 0;
	bool before = false;
	bool visible = tile.src != nullptr;
	switch (tile.mask) {
	case MaskType::Solid: visible = visible && !blended; break;
	case MaskType::Transparent: visible = visible && blended; break;
	case MaskType::Left: edge = -32; slope = 2; before = blended; break;
	case MaskType::Right: edge = 64; slope = -2; before = !blended; break;
	case MaskType::LeftFoliage: edge = -32; slope = 2; before = true; visible = visible && !blended; break;
	case MaskType::RightFoliage: edge = 64; slope = -2; visible = visible && !blended; break;
	}
	if (visible) {
		ForEachRun(tile.type, tile.src, [&](int row, int x, int count, const uint8_t *pixels) {
			const int split = edge + slope * row;
			const int first = before ? x : std::max(x, split);
			const int end = before ? std::min(x + count, split) : x + count;
			if (first < end)
				*out++ = { pixels + (first - x), static_cast<uint8_t>(row), static_cast<uint8_t>(first), static_cast<uint8_t>(end - first) };
		});
	}
	out->row = BlockSize; // end mark
}

/** Copies a run of pixels word by word, whatever the alignment. Reads only words that hold pixels of the run. */
DVL_ALWAYS_INLINE uint8_t *CopyPixels(uint8_t *out, const uint8_t *src, unsigned count)
{
	typedef uint32_t __attribute__((may_alias)) Word;
	uint8_t *const end = out + count;
	if (count >= 8) {
		while ((reinterpret_cast<uintptr_t>(out) & 3) != 0)
			*out++ = *src++;
		auto *d = reinterpret_cast<Word *>(out);
		auto *const last = reinterpret_cast<Word *>(reinterpret_cast<uintptr_t>(end) & ~static_cast<uintptr_t>(3));
		const unsigned offset = reinterpret_cast<uintptr_t>(src) & 3;
		const auto *s = reinterpret_cast<const Word *>(src - offset);
		if (offset == 0) {
			do {
				*d++ = *s++;
			} while (d != last);
		} else {
			const unsigned right = 8 * offset;
			const unsigned left = 32 - right;
			uint32_t w = *s++;
			do {
				const uint32_t v = *s++;
				*d++ = w >> right | v << left;
				w = v;
			} while (d != last);
			--s;
		}
		src = reinterpret_cast<const uint8_t *>(s) + offset;
		out = reinterpret_cast<uint8_t *>(d);
	}
	while (out != end)
		*out++ = *src++;
	return out;
}

/** Writes run data: 1 to 127 = skipped pixels, larger values = 256 - length, then the pixels. */
class PartWriter {
public:
	PartWriter(uint8_t *data, uint16_t *offsets)
	    : begin_(data)
	    , out_(data)
	    , offsets_(offsets)
	{
	}

	DVL_ALWAYS_INLINE void Run(unsigned row, unsigned x, unsigned count, const uint8_t *pixels)
	{
		const unsigned at = row * CellWidth + x;
		if (at == pos_ && x != 0) {
			*head_ = static_cast<uint8_t>(*head_ - count); // goes on where the run of the other tile ended
		} else {
			while (row >= nextGroup_)
				StartGroup();
			SkipTo(at);
			head_ = out_;
			*out_++ = static_cast<uint8_t>(-count);
		}
		out_ = CopyPixels(out_, pixels, count);
		pos_ = at + count;
	}

	/** Returns the end of the data. */
	[[nodiscard]] const uint8_t *end() const
	{
		return out_;
	}

	/** Rows up to the last one with a pixel. */
	[[nodiscard]] unsigned height() const
	{
		return (pos_ + CellWidth - 1) / CellWidth;
	}

private:
	void SkipTo(unsigned at)
	{
		unsigned skip = at - pos_;
		for (; skip > 127; skip -= 127)
			*out_++ = 127;
		if (skip != 0)
			*out_++ = static_cast<uint8_t>(skip);
	}

	void StartGroup()
	{
		SkipTo(nextGroup_ * CellWidth);
		pos_ = nextGroup_ * CellWidth;
		offsets_[nextGroup_ / RowGroup] = static_cast<uint16_t>(out_ - begin_);
		nextGroup_ += RowGroup;
	}

	uint8_t *const begin_;
	uint8_t *out_;
	uint16_t *const offsets_;
	uint8_t *head_ = nullptr;
	unsigned pos_ = 0; // pixels from the bottom left corner to the end of the data
	unsigned nextGroup_ = 0;
};

constexpr size_t PartHeadBytes = (OffsetEntries * sizeof(uint16_t) + 63) & ~static_cast<size_t>(63);

void FinishPart(const uint8_t *data, const PartWriter &writer, CellPart &part)
{
	part = {};
	if (writer.height() == 0)
		return;
	part.data = static_cast<uint32_t>(data - Arena);
	part.size = static_cast<uint16_t>(writer.end() - data);
	part.height = static_cast<uint16_t>(writer.height());
	FlushRange(data, part.size);
	ArenaUsed = (static_cast<size_t>(writer.end() - Arena) + 63) & ~static_cast<size_t>(63);
}

void AddPart(const CellTile *cell, int tiles, bool blended, CellPart &part)
{
	uint8_t *data = Arena + ArenaUsed + PartHeadBytes;
	PartWriter writer(data, reinterpret_cast<uint16_t *>(Arena + ArenaUsed));
	for (int i = 0; i < tiles; i += 2) {
		if (cell[i].src == nullptr && cell[i + 1].src == nullptr)
			continue;
		ListRuns(cell[i], blended, LeftRuns);
		ListRuns(cell[i + 1], blended, RightRuns);
		const TileRun *left = LeftRuns;
		const TileRun *right = RightRuns;
		for (unsigned row = 0; row < BlockSize; ++row) {
			unsigned x = 0;
			const TileRun *run = left;
			for (;;) {
				if (run->row != row) {
					if (x != 0)
						break;
					left = run;
					x = BlockSize;
					run = right;
					continue;
				}
				writer.Run(i / 2 * BlockSize + row, x + run->x, run->count, run->pixels);
				++run;
			}
			right = run;
		}
	}
	FinishPart(data, writer, part);
}

void ForgetCells()
{
	ArenaUsed = 64;
	for (size_t i = 0; i < static_cast<size_t>(MAXTILES) * NumCellKinds; ++i)
		Cells[i].opaque.height = NotComposed;
	BlackDiamond = {};
}

bool ReserveCell()
{
	// Worst case of one cell: both parts, every pixel a run of its own.
	if (ArenaUsed + 2 * (2 * MaxCellHeight * CellWidth + 256) <= ArenaBytes)
		return true;
	if (!WaitFor(0))
		return false;
	ForgetCells();
	return true;
}

[[gnu::noinline]] void Compose(CellEntry &entry, uint16_t levelPieceId, CellKind kind)
{
	const MICROS &micros = DPieceMicros[levelPieceId];
	const auto *frames = reinterpret_cast<const uint32_t *>(pDungeonCels.get());
	const int tiles = kind == Floor ? 2 : MicroTileLen;
	const bool transparency = kind == Transparent;
	const bool foliage = kind != Floor && !TileHasAny(levelPieceId, TileProperties::Solid);
	CellTile cell[std::size(micros.mt)];
	bool blended = false;
	for (int i = 0; i < tiles; ++i) {
		cell[i] = {};
		const LevelCelBlock block { micros.mt[i] };
		if (!block.hasValue())
			continue;
		const TileType tile = block.type();
		const bool right = (i & 1) != 0;
		MaskType mask = transparency ? MaskType::Transparent : MaskType::Solid;
		if (i < 2 && kind != Floor) {
			if (transparency) {
				if (tile == (right ? TileType::RightTrapezoid : TileType::LeftTrapezoid) || tile == TileType::TransparentSquare) {
					if (TileHasAny(levelPieceId, right ? TileProperties::TransparentRight : TileProperties::TransparentLeft))
						mask = right ? MaskType::Right : MaskType::Left;
					else
						mask = MaskType::Solid;
				} else if (tile == (right ? TileType::RightTriangle : TileType::LeftTriangle)) {
					mask = MaskType::Solid;
				}
			} else if (foliage) {
				if (tile != TileType::TransparentSquare)
					continue;
				mask = right ? MaskType::RightFoliage : MaskType::LeftFoliage;
			}
		}
		cell[i] = { reinterpret_cast<const uint8_t *>(&pDungeonCels[SDL_SwapLE32(frames[block.frame()])]), tile, mask };
		blended = blended || mask == MaskType::Transparent || mask == MaskType::Left || mask == MaskType::Right;
	}
	AddPart(cell, tiles, false, entry.opaque);
	if (blended)
		AddPart(cell, tiles, true, entry.blended);
	else
		entry.blended = {};
}

void DrawPart(const CellPart &part, Point position, const uint8_t *map, uint32_t flags)
{
	if (part.height == 0)
		return;
	const uint8_t *data = Arena + part.data;
	uint32_t size = part.size;
	int height = part.height;
	int y = position.y;
	const int below = y - SceneHeight + 1;
	if (below >= RowGroup) {
		const int group = below / RowGroup;
		if (group * RowGroup >= height)
			return;
		const uint32_t offset = reinterpret_cast<const uint16_t *>(data - 64)[group];
		data += offset;
		size -= offset;
		y -= group * RowGroup;
		height -= group * RowGroup;
	}
	Emit(position.x, y, CellWidth, height, data, size, map, flags);
}

DVL_ATTRIBUTE_HOT void DrawEntry(Point position, uint16_t levelPieceId, CellKind kind, unsigned light)
{
	CellEntry &entry = Cells[levelPieceId * NumCellKinds + kind];
	if (entry.opaque.height == NotComposed) {
		if (!ReserveCell())
			return;
		Compose(entry, levelPieceId, kind);
	}
	const uint8_t *map = nullptr;
	uint32_t flags = 0;
	if (light != 0) {
		map = light >= LightsMax ? BlackMap : LightTables[light].data();
		flags = FlagMap;
	}
	DrawPart(entry.opaque, position, map, flags);
	DrawPart(entry.blended, position, map, flags | FlagBlend);
}

bool Probe()
{
	Probed = true;
	const of_capabilities *caps = of_get_caps();
	if (caps == nullptr || caps->gpu_base == 0 || (caps->hw_features & OF_HW_BLIT2D) == 0)
		return false;
	Ring = static_cast<Command *>(::aligned_alloc(RingCommands * sizeof(Command), RingCommands * sizeof(Command)));
	if (Ring == nullptr)
		return false;
	std::memset(static_cast<void *>(Ring), 0, RingCommands * sizeof(Command));
	FlushRange(Ring, RingCommands * sizeof(Command));
	FlushRange(BlackMap, sizeof(BlackMap));
	Regs = reinterpret_cast<BlitRegs *>(static_cast<uintptr_t>(caps->gpu_base) + 0x40);
	Regs->ctrl = 1;
	Regs->ring = Address(Ring) & 0x03FF0000;
	Regs->blend = Address(paletteTransparencyLookup) & 0x03FFFFFF;
	Head = Kicked = 0;
	std::printf("[of] blitter: scene drawing in hardware\n");
	return true;
}

bool PrepareCells()
{
	if (Arena == nullptr) {
		Arena = static_cast<uint8_t *>(::aligned_alloc(64, ArenaBytes));
		Cells = static_cast<CellEntry *>(std::malloc(static_cast<size_t>(MAXTILES) * NumCellKinds * sizeof(CellEntry)));
		if (Arena == nullptr || Cells == nullptr) {
			std::free(Arena);
			std::free(Cells);
			Arena = nullptr;
			Cells = nullptr;
			return false;
		}
		ArenaCels = nullptr;
	}
	if (ArenaCels != pDungeonCels.get()) {
		ForgetCells();
		ArenaCels = pDungeonCels.get();
	}
	return true;
}

} // namespace

void BlitBeginScene(const Surface &out)
{
	if (!Probed)
		Probe();
	if (Regs == nullptr || !PrepareCells())
		return;
	uint8_t *view = out.begin();
	SceneBase = Address(view);
	ScenePitch = out.pitch();
	SceneWidth = out.w();
	SceneHeight = out.h();
	// UndrawCursor() has just written here; every other line of this buffer was written back when it was shown.
	const Rectangle &cursor = GetDrawnCursor().rect;
	for (int y = std::max(0, cursor.position.y); y < std::min(SceneHeight, cursor.position.y + cursor.size.height); ++y)
		FlushRange(view + y * ScenePitch + cursor.position.x, cursor.size.width);
	FlushRange(LightTables.data(), sizeof(LightTables));
	if (BlendTableDirty) {
		FlushRange(paletteTransparencyLookup, sizeof(paletteTransparencyLookup));
		BlendTableDirty = false;
	}
	NumMapCopies = 0;
	NextFlags = FlagTables;
	BlitSceneActive = true;
}

void BlitEndScene()
{
	if (!BlitSceneActive)
		return;
	Kick();
	/* The lines of the view that are still in the cache are clean and hold the previous picture: drop them. */
	of_cache_inval_range(reinterpret_cast<void *>(static_cast<uintptr_t>(SceneBase)), static_cast<uint32_t>(ScenePitch * SceneHeight));
	/* The blitter still draws: time for work that does not touch the picture. */
	of_aulib_pump();
	WaitFor(0);
	BlitSceneActive = false;
}

void BlitClx(Point position, ClxSprite clx, const uint8_t *trn, bool blended)
{
	const uint8_t *data = clx.pixelData();
	const uint32_t size = clx.pixelDataSize();
	if (position.y < 0 || position.y - static_cast<int>(clx.height()) + 1 >= SceneHeight)
		return;
	FlushRange(data, size);
	const uint8_t *map = trn != nullptr ? AlignedMap(trn) : nullptr;
	Emit(position.x, position.y, clx.width(), clx.height(), data, size, map, (trn != nullptr ? FlagMap : 0) | (blended ? FlagBlend : 0));
}

void BlitOutline(Point position, ClxSprite clx, uint8_t color, bool skipColorIndexZero)
{
	unsigned i = 0;
	while (i < OutlineMapsUsed && OutlineMaps[i][0] != color)
		++i;
	if (i == OutlineMapsUsed) {
		if (OutlineMapsUsed == NumOutlineMaps) {
			if (!WaitFor(0))
				return;
			NextFlags |= FlagTables;
			OutlineMapsUsed = 0;
			i = 0;
		}
		std::memset(OutlineMaps[i], color, sizeof(OutlineMaps[i]));
		FlushRange(OutlineMaps[i], sizeof(OutlineMaps[i]));
		++OutlineMapsUsed;
	}
	// The outline is every pixel next to one of the sprite: the sprite in one colour, moved by one in each direction.
	const uint8_t *data = clx.pixelData();
	const uint32_t size = clx.pixelDataSize();
	const uint32_t flags = FlagMap | (skipColorIndexZero ? FlagHoles : 0);
	FlushRange(data, size);
	for (const Displacement d : { Displacement { 0, 1 }, Displacement { -1, 0 }, Displacement { 1, 0 }, Displacement { 0, -1 } })
		Emit(position.x + d.deltaX, position.y + d.deltaY, clx.width(), clx.height(), data, size, OutlineMaps[i], flags);
}

void BlitFloor(Point position, uint16_t levelPieceId, unsigned light)
{
	DrawEntry(position, levelPieceId, Floor, light);
}

void BlitCell(Point position, uint16_t levelPieceId, bool transparency, unsigned light)
{
	DrawEntry(position, levelPieceId, transparency ? Transparent : Solid, light);
}

void BlitBlackTile(Point position)
{
	if (BlackDiamond.height == 0) {
		if (!ReserveCell())
			return;
		uint8_t *data = Arena + ArenaUsed + PartHeadBytes;
		PartWriter writer(data, reinterpret_cast<uint16_t *>(Arena + ArenaUsed));
		for (unsigned row = 0; row < 31; ++row) {
			const unsigned half = row < 16 ? 2 * (row + 1) : 2 * (31 - row);
			writer.Run(row, BlockSize - half, 2 * half, BlackMap);
		}
		FinishPart(data, writer, BlackDiamond);
	}
	DrawPart(BlackDiamond, position, nullptr, 0);
}

void BlitLevelEnd()
{
	if (Arena == nullptr)
		return;
	std::free(Arena);
	std::free(Cells);
	Arena = nullptr;
	Cells = nullptr;
	ArenaCels = nullptr;
}

void BlitBlendTableChanged()
{
	BlendTableDirty = true;
}

} // namespace devilution

#endif // OPENFPGAOS
