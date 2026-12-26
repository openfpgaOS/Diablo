/**
 * @file of_blit.hpp
 *
 * [of] Draws the dungeon scene with the sprite blitter of the os20 core (common/blit2d.v).
 *
 * Between BlitBeginScene() and BlitEndScene() the draw calls of the scene (floor, cells, sprites, outlines) become
 * 32-byte commands in a ring in memory. The blitter reads the run-length data of the sprites itself, applies the light
 * table, blends if asked to and writes the pixels. On a core without the blitter nothing changes: BlitBeginScene()
 * leaves BlitSceneActive false and the software renderer runs as before.
 */
#pragma once

#ifdef OPENFPGAOS

#include <cstddef>
#include <cstdint>

#include "engine/clx_sprite.hpp"
#include "engine/point.hpp"
#include "engine/surface.hpp"

namespace devilution {

/** True while the draw calls of the scene go to the blitter. */
extern bool BlitSceneActive;

/** Start of the scene: `out` is the view. */
void BlitBeginScene(const Surface &out);
/** End of the scene: returns when all pixels are in memory and the CPU may draw on top of them. */
void BlitEndScene();

/** A sprite, as ClxDraw (trn == nullptr), ClxDrawTRN, ClxDrawBlended and ClxDrawBlendedTRN draw it. */
void BlitClx(Point position, ClxSprite clx, const uint8_t *trn, bool blended);
/** The outline of a sprite which the caller then draws at the same position (it covers the inside). */
void BlitOutline(Point position, ClxSprite clx, uint8_t color, bool skipColorIndexZero);
/** The two floor triangles of a level piece. */
void BlitFloor(Point position, uint16_t levelPieceId, unsigned light);
/** All micro tiles of a level piece, as DrawCell draws them. */
void BlitCell(Point position, uint16_t levelPieceId, bool transparency, unsigned light);
/** The black diamond outside of the map. */
void BlitBlackTile(Point position);

/** The level data are gone: forget all composed cells and free their memory. */
void BlitLevelEnd();
/** paletteTransparencyLookup has changed. */
void BlitBlendTableChanged();

} // namespace devilution

#endif // OPENFPGAOS
