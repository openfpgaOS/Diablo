/**
 * @file palette.cpp
 *
 * Implementation of functions for handling the engines color palette.
 */
#include "engine/palette.h"
#ifdef OPENFPGAOS
#include "engine/render/of_blit.hpp"
#endif

#include <cstdint>

#include <fmt/core.h>

#include "engine/backbuffer_state.hpp"
#include "engine/demomode.h"
#include "engine/dx.h"
#include "engine/load_file.hpp"
#include "engine/palette_gamma.hpp"
#include "engine/random.hpp"
#include "hwcursor.hpp"
#include "options.h"
#include "utils/display.h"
#include "utils/sdl_compat.h"

#if defined(OPENFPGAOS) && defined(OF_DIABLO_GPU)
extern "C" void of_gpub_upload_translucency(const uint8_t *table);
#endif

namespace devilution {

std::array<SDL_Color, 256> logical_palette;
std::array<SDL_Color, 256> system_palette;
std::array<SDL_Color, 256> orig_palette;

/**
 * @brief Lookup table for the average of two colors in `logical_palette`.
 */
alignas(256) uint8_t paletteTransparencyLookup[256][256];

#if DEVILUTIONX_PALETTE_TRANSPARENCY_BLACK_16_LUT
uint16_t paletteTransparencyLookupBlack16[65536];
#endif

namespace {

/** Specifies whether the palette has max brightness. */
bool sgbFadedIn = true;

void LoadGamma()
{
	int gammaValue = *sgOptions.Graphics.gammaCorrection;
	gammaValue = clamp(gammaValue, 30, 100);
	sgOptions.Graphics.gammaCorrection.SetValue(gammaValue - gammaValue % 5);
}

/**
 * @brief Finds the palette color closest to a given one (the first one if several are equally close).
 *
 * The colors are sorted by r + g + b. Two colors whose sums differ by d have a squared distance of
 * at least d * d / 3, so the search walks away from the wanted sum in both directions and stops when
 * nothing closer can follow. The result is the same as that of a comparison with every color.
 */
class NearestColor {
public:
	/** Colors from skipFrom to skipTo are never returned. */
	NearestColor(const std::array<SDL_Color, 256> &palette, int skipFrom, int skipTo)
	{
		for (int i = 0; i < 256; i++) {
			if (i < skipFrom || i > skipTo)
				++begin_[Sum(palette[i])];
		}
		unsigned total = 0;
		for (uint16_t &count : begin_) {
			total += count;
			count = total;
		}
		for (int i = 255; i >= 0; i--) {
			if (i < skipFrom || i > skipTo) {
				const SDL_Color &color = palette[i];
				colors_[1 + --begin_[Sum(color)]] = Entry { static_cast<int16_t>(Sum(color)), color.r, color.g, color.b, static_cast<uint8_t>(i) };
			}
		}
		// Sums that are farther away than any color end the search.
		colors_[0] = Entry { -2000, 0, 0, 0, 0 };
		colors_[total + 1] = Entry { 4000, 0, 0, 0, 0 };
		last_ = &colors_[1];
	}

	uint8_t Find(int r, int g, int b)
	{
		const int sum = r + g + b;
		// Neighbors in the palette are similar: the previous result is a good first guess.
		const Entry *best = last_;
		uint32_t bestKey = Key(*best, r, g, b);
		int limit = 3 * (bestKey >> 8);
		const Entry *const start = &colors_[1 + begin_[sum]];
		for (const Entry *entry = start;; ++entry) {
			const int d = entry->sum - sum;
			if (d * d > limit)
				break;
			const uint32_t key = Key(*entry, r, g, b);
			if (key < bestKey) {
				bestKey = key;
				best = entry;
				limit = 3 * (key >> 8);
			}
		}
		for (const Entry *entry = start - 1;; --entry) {
			const int d = sum - entry->sum;
			if (d * d > limit)
				break;
			const uint32_t key = Key(*entry, r, g, b);
			if (key < bestKey) {
				bestKey = key;
				best = entry;
				limit = 3 * (key >> 8);
			}
		}
		last_ = best;
		return best->index;
	}

private:
	struct Entry {
		int16_t sum;
		uint8_t r, g, b, index;
	};

	static unsigned Sum(const SDL_Color &color)
	{
		return static_cast<unsigned>(color.r) + color.g + color.b;
	}

	/** Squared distance, then palette index. */
	static uint32_t Key(const Entry &entry, int r, int g, int b)
	{
		r -= entry.r;
		g -= entry.g;
		b -= entry.b;
		return (static_cast<uint32_t>(r * r + g * g + b * b) << 8) | entry.index;
	}

	/** begin_[s]: number of colors with a sum below s. */
	std::array<uint16_t, 3 * 255 + 1> begin_ {};
	std::array<Entry, 256 + 2> colors_;
	const Entry *last_;
};

/**
 * @brief Generate lookup table for transparency
 *
 * This is based of the same technique found in Quake2.
 *
 * To mimic 50% transparency we figure out what colors in the existing palette are the best match for the combination of any 2 colors.
 * We save this into a lookup table for use during rendering.
 *
 * @param palette The colors to operate on
 * @param skipFrom Do not use colors between this index and skipTo
 * @param skipTo Do not use colors between skipFrom and this index
 * @param toUpdate Only update the first n colors
 */
void GenerateBlendedLookupTable(std::array<SDL_Color, 256> &palette, int skipFrom, int skipTo, int toUpdate = 256)
{
#ifdef OPENFPGAOS
	BlitBlendTableChanged();
#endif
	NearestColor nearest { palette, skipFrom, skipTo };
	for (int i = 0; i < 256; i++) {
		paletteTransparencyLookup[i][i] = i; // No need to calculate transparency between 2 identical colors
		for (int j = i + 1; j < 256; j++) {
			if (i > toUpdate && j > toUpdate) {
				continue;
			}

			const uint8_t best = nearest.Find(
			    (palette[i].r + palette[j].r) / 2,
			    (palette[i].g + palette[j].g) / 2,
			    (palette[i].b + palette[j].b) / 2);
			// Half the blends are mirror identical ([i][j] is the same as [j][i]).
			paletteTransparencyLookup[i][j] = best;
			paletteTransparencyLookup[j][i] = best;
		}
	}

#if DEVILUTIONX_PALETTE_TRANSPARENCY_BLACK_16_LUT
	for (unsigned i = 0; i < 256; ++i) {
		for (unsigned j = 0; j < 256; ++j) {
			const std::uint16_t index = i | (j << 8);
			paletteTransparencyLookupBlack16[index] = paletteTransparencyLookup[0][i] | (paletteTransparencyLookup[0][j] << 8);
		}
	}
#endif

#if defined(OPENFPGAOS) && defined(OF_DIABLO_GPU)
	// [of] Mirror the blend table into GPU translucency RAM. Color cycling
	// rotates the CPU copy per tick without re-uploading; that only matters
	// once translucent surfaces render on the GPU.
	of_gpub_upload_translucency(&paletteTransparencyLookup[0][0]);
#endif
}

/**
 * @brief Cycle the given range of colors in the palette
 * @param from First color index of the range
 * @param to First color index of the range
 */
void CycleColors(int from, int to)
{
#ifdef OPENFPGAOS
	BlitBlendTableChanged();
#endif
	std::rotate(system_palette.begin() + from, system_palette.begin() + from + 1, system_palette.begin() + to + 1);

	for (auto &palette : paletteTransparencyLookup) {
		std::rotate(std::begin(palette) + from, std::begin(palette) + from + 1, std::begin(palette) + to + 1);
	}

	std::rotate(&paletteTransparencyLookup[from][0], &paletteTransparencyLookup[from + 1][0], &paletteTransparencyLookup[to + 1][0]);
}

/**
 * @brief Cycle the given range of colors in the palette in reverse direction
 * @param from First color index of the range
 * @param to Last color index of the range
 */
void CycleColorsReverse(int from, int to)
{
#ifdef OPENFPGAOS
	BlitBlendTableChanged();
#endif
	std::rotate(system_palette.begin() + from, system_palette.begin() + to, system_palette.begin() + to + 1);

	for (auto &palette : paletteTransparencyLookup) {
		std::rotate(std::begin(palette) + from, std::begin(palette) + to, std::begin(palette) + to + 1);
	}

	std::rotate(&paletteTransparencyLookup[from][0], &paletteTransparencyLookup[to][0], &paletteTransparencyLookup[to + 1][0]);
}

} // namespace

void palette_update(int first, int ncolor)
{
	if (HeadlessMode)
		return;

	assert(Palette);
	if (SDLC_SetSurfaceAndPaletteColors(PalSurface, Palette.get(), system_palette.data(), first, ncolor) < 0) {
		ErrSdl();
	}
	pal_surface_palette_version++;
}

void ApplyGamma(std::array<SDL_Color, 256> &dst, const std::array<SDL_Color, 256> &src, int n)
{
	static PaletteGamma gamma;
	gamma.Apply(dst, src, n, *sgOptions.Graphics.gammaCorrection);
	RedrawEverything();
}

void palette_init()
{
	LoadGamma();
	system_palette = orig_palette;
	InitPalette();
}

void LoadPalette(const char *pszFileName, bool blend /*= true*/)
{
	assert(pszFileName);

	if (HeadlessMode)
		return;

	struct Color {
		uint8_t r;
		uint8_t g;
		uint8_t b;
	};

	std::array<Color, 256> palData;

	LoadFileInMem(pszFileName, palData);

	for (unsigned i = 0; i < palData.size(); i++) {
		orig_palette[i].r = palData[i].r;
		orig_palette[i].g = palData[i].g;
		orig_palette[i].b = palData[i].b;
#ifndef USE_SDL1
		orig_palette[i].a = SDL_ALPHA_OPAQUE;
#endif
	}

	if (blend) {
		if (leveltype == DTYPE_CAVES || leveltype == DTYPE_CRYPT) {
			GenerateBlendedLookupTable(orig_palette, 1, 31);
		} else if (leveltype == DTYPE_NEST) {
			GenerateBlendedLookupTable(orig_palette, 1, 15);
		} else {
			GenerateBlendedLookupTable(orig_palette, -1, -1);
		}
	}
}

void LoadRndLvlPal(dungeon_type l)
{
	if (HeadlessMode)
		return;

	if (l == DTYPE_TOWN) {
		LoadPalette("levels\\towndata\\town.pal");
		return;
	}

	int rv = GenerateRnd(4) + 1;
	if (l == DTYPE_CRYPT) {
		LoadPalette("nlevels\\l5data\\l5base.pal");
		return;
	}

	char szFileName[27];
	if (l == DTYPE_NEST) {
		if (!*sgOptions.Graphics.alternateNestArt) {
			rv++;
		}
		*fmt::format_to(szFileName, R"(nlevels\l{0}data\l{0}base{1}.pal)", 6, rv) = '\0';
	} else {
		*fmt::format_to(szFileName, R"(levels\l{0}data\l{0}_{1}.pal)", static_cast<int>(l), rv) = '\0';
	}
	LoadPalette(szFileName);
}

void IncreaseGamma()
{
	int gammaValue = *sgOptions.Graphics.gammaCorrection;
	if (gammaValue < 100) {
		sgOptions.Graphics.gammaCorrection.SetValue(std::min(gammaValue + 5, 100));
		ApplyGamma(system_palette, logical_palette, 256);
		palette_update();
	}
}

void DecreaseGamma()
{
	int gammaValue = *sgOptions.Graphics.gammaCorrection;
	if (gammaValue > 30) {
		sgOptions.Graphics.gammaCorrection.SetValue(std::max(gammaValue - 5, 30));
		ApplyGamma(system_palette, logical_palette, 256);
		palette_update();
	}
}

int UpdateGamma(int gamma)
{
	if (gamma > 0) {
		sgOptions.Graphics.gammaCorrection.SetValue(130 - gamma);
		ApplyGamma(system_palette, logical_palette, 256);
		palette_update();
	}
	return 130 - *sgOptions.Graphics.gammaCorrection;
}

void SetFadeLevel(int fadeval, bool updateHardwareCursor)
{
	if (HeadlessMode)
		return;

	for (int i = 0; i < 256; i++) {
		system_palette[i].r = (fadeval * logical_palette[i].r) / 256;
		system_palette[i].g = (fadeval * logical_palette[i].g) / 256;
		system_palette[i].b = (fadeval * logical_palette[i].b) / 256;
	}
	palette_update();
	if (updateHardwareCursor && IsHardwareCursor()) {
		ReinitializeHardwareCursor();
	}
}

void BlackPalette()
{
	// With fade level 0 updating the hardware cursor may be redundant
	// since everything is black. The caller should update the cursor
	// when needed instead.
	SetFadeLevel(0, /*updateHardwareCursor=*/false);
}

void PaletteFadeIn(int fr)
{
	if (HeadlessMode)
		return;
	if (demo::IsRunning())
		fr = 0;

	ApplyGamma(logical_palette, orig_palette, 256);

	if (fr > 0) {
		const uint32_t tc = SDL_GetTicks();
		fr *= 3;
		uint32_t prevFadeValue = 255;
		for (uint32_t i = 0; i < 256; i = fr * (SDL_GetTicks() - tc) / 50) {
			if (i != prevFadeValue) {
				// We can skip hardware cursor update for fade level 0 (everything is black).
				SetFadeLevel(i, /*updateHardwareCursor=*/i != 0u);
				prevFadeValue = i;
			}
			BltFast(nullptr, nullptr);
			RenderPresent();
		}
		SetFadeLevel(256);
	} else {
		SetFadeLevel(256);
		BltFast(nullptr, nullptr);
		RenderPresent();
	}

	logical_palette = orig_palette;

	sgbFadedIn = true;
}

void PaletteFadeOut(int fr)
{
	if (!sgbFadedIn || HeadlessMode)
		return;
	if (demo::IsRunning())
		fr = 0;

	if (fr > 0) {
		const uint32_t tc = SDL_GetTicks();
		fr *= 3;
		uint32_t prevFadeValue = 0;
		for (uint32_t i = 0; i < 256; i = fr * (SDL_GetTicks() - tc) / 50) {
			if (i != prevFadeValue) {
				SetFadeLevel(256 - i);
				prevFadeValue = i;
			}
			BltFast(nullptr, nullptr);
			RenderPresent();
		}
		SetFadeLevel(0);
	} else {
		SetFadeLevel(0);
		BltFast(nullptr, nullptr);
		RenderPresent();
	}

	sgbFadedIn = false;
}

void palette_update_caves()
{
	CycleColors(1, 31);
	palette_update(0, 31);
}

/**
 * @brief Cycle the lava every other frame, and glow every frame
 * Lava has 15 colors and the glow 16, so the full animation has 240 frames before it loops
 */
void palette_update_crypt()
{
	static bool delayLava = false;

	if (!delayLava) {
		CycleColorsReverse(1, 15);
		delayLava = false;
	}

	CycleColorsReverse(16, 31);
	palette_update(0, 31);
	delayLava = !delayLava;
}

/**
 * @brief Cycle the pond waves and bubles colors every 3rd frame
 * Bubles have 8 colors and waves 7, so the full animation has 56 frames before it loops
 */
void palette_update_hive()
{
	static uint8_t delay = 0;

	if (delay != 2) {
		delay++;
		return;
	}

	CycleColorsReverse(1, 8);
	CycleColorsReverse(9, 15);
	palette_update(0, 15);
	delay = 0;
}

void palette_update_quest_palette(int n)
{
#ifdef OPENFPGAOS
	BlitBlendTableChanged();
#endif
	int i = 32 - n;
	logical_palette[i] = orig_palette[i];
	ApplyGamma(system_palette, logical_palette, 32);
	palette_update(0, 31);
	// Update blended transparency, but only for the color that was updated
	NearestColor nearest { logical_palette, 1, 31 };
	for (int j = 0; j < 256; j++) {
		if (i == j) { // No need to calculate transparency between 2 identical colors
			paletteTransparencyLookup[i][j] = j;
			continue;
		}
		const uint8_t best = nearest.Find(
		    (logical_palette[i].r + logical_palette[j].r) / 2,
		    (logical_palette[i].g + logical_palette[j].g) / 2,
		    (logical_palette[i].b + logical_palette[j].b) / 2);
		paletteTransparencyLookup[i][j] = paletteTransparencyLookup[j][i] = best;
	}
}

} // namespace devilution
