#pragma once

#include <cstddef>
#include <cstdint>

#include <memory>

#include "engine/clx_sprite.hpp"
#include "utils/clx_encode.hpp"
#include "utils/pointer_value_union.hpp"

namespace devilution {

/**
 * @brief Converts CL2 to CLX in-place.
 *
 * @return uint16_t The number of lists in a sheet if it is a sheet, 0 otherwise.
 */
uint16_t Cl2ToClx(const uint8_t *data, size_t size,
    PointerOrValue<uint16_t> widthOrWidths, ClxWriter &clxData);

inline OwnedClxSpriteListOrSheet Cl2ToClx(std::unique_ptr<uint8_t[]> &&data, size_t size, PointerOrValue<uint16_t> widthOrWidths)
{
	// CLX keeps CL2 pixel encoding and uses smaller frame headers, so the result is not larger than the
	// input. The rest is for the last frames: a frame begins only with space for its worst case.
	ClxWriter clxData { size + size / 8 + 1024 };
	const uint16_t numLists = Cl2ToClx(data.get(), size, widthOrWidths, clxData);
	data = nullptr;
	return OwnedClxSpriteListOrSheet { clxData.Finish(), numLists };
}

} // namespace devilution
