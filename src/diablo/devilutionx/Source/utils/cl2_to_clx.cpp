#include "utils/cl2_to_clx.hpp"

#include <cstdint>
#include <cstring>

#include "utils/clx_decode.hpp"
#include "utils/clx_encode.hpp"
#include "utils/endian_read.hpp"
#include "utils/endian_write.hpp"

namespace devilution {

namespace {

/**
 * @brief Writes the control byte of a pixels run that is already in place.
 *
 * @param control Place of the control byte, the pixels follow it.
 * @param end End of the pixels.
 * @return End of the output. Nothing is left of an empty run.
 */
uint8_t *ClosePixelsRun(uint8_t *control, uint8_t *end)
{
	constexpr size_t MaxWidth = 0x41;
	const size_t width = end - control - 1;
	if (width == 0)
		return control;
	if (width <= MaxWidth) {
		*control = static_cast<uint8_t>(256 - width);
		return end;
	}
	// Rare: more pixels than one command can hold. Make space for the other control bytes, last part first.
	const size_t numExtra = (width - 1) / MaxWidth;
	for (size_t i = numExtra; i != 0; --i) {
		const size_t partWidth = i == numExtra ? width - numExtra * MaxWidth : MaxWidth;
		uint8_t *part = control + i * (MaxWidth + 1);
		memmove(part + 1, control + 1 + i * MaxWidth, partWidth);
		*part = static_cast<uint8_t>(256 - partWidth);
	}
	*control = static_cast<uint8_t>(256 - MaxWidth);
	return end + numExtra;
}

/**
 * @brief Encodes the pixels of one frame again, with the same result as AppendClxPixelsOrFillRun() for
 * every group of pixels without a transparent one in between.
 *
 * Runs are short (5 pixels on average), so the pixels go to their final place at once. When the third
 * pixel of the same color arrives, the two before it are taken back and a fill run begins.
 *
 * @param dst Must have space for 2 * (srcEnd - src) + 16 bytes.
 * @param numPixels Set to the number of all pixels, transparent ones included.
 * @return End of the output.
 */
uint8_t *EncodeFrame(const uint8_t *src, const uint8_t *srcEnd, uint8_t *dst, unsigned &numPixels)
{
	constexpr unsigned NoColor = 256;
	unsigned total = 0;
	unsigned transparentRunWidth = 0;
	while (src < srcEnd) {
		uint8_t control = *src++;
		if (!IsClxOpaque(control)) {
			transparentRunWidth += control;
			continue;
		}
		total += transparentRunWidth;
		dst = ClxWriter::TransparentRun(dst, transparentRunWidth);
		transparentRunWidth = 0;

		uint8_t *pixelsControl = dst++; // control byte of the open pixels run
		unsigned previous = NoColor;    // last pixel of the open run
		unsigned fillWidth = 0;         // not 0: a fill run of the color `previous` is open instead
		const auto endFillRun = [&]() {
			dst = ClxWriter::FillRun(dst, static_cast<uint8_t>(previous), fillWidth);
			fillWidth = 0;
			pixelsControl = dst++;
			previous = NoColor;
		};
		const auto endsWithTwoOf = [&](unsigned color) {
			return dst - pixelsControl >= 3 && dst[-2] == color;
		};
		do {
			if (IsClxOpaqueFill(control)) {
				const unsigned width = GetClxOpaqueFillWidth(control);
				const unsigned color = *src++;
				total += width;
				if (fillWidth != 0) {
					if (color == previous) {
						fillWidth += width;
						continue;
					}
					endFillRun();
				}
				if (color == previous) {
					const unsigned before = endsWithTwoOf(color) ? 2 : 1;
					if (before + width >= 3) {
						dst = ClosePixelsRun(pixelsControl, dst - before);
						fillWidth = before + width;
					} else {
						*dst++ = static_cast<uint8_t>(color);
					}
				} else {
					previous = color;
					if (width >= 3) {
						dst = ClosePixelsRun(pixelsControl, dst);
						fillWidth = width;
					} else {
						for (unsigned i = 0; i != width; ++i)
							*dst++ = static_cast<uint8_t>(color);
					}
				}
			} else {
				const unsigned width = GetClxOpaquePixelsWidth(control);
				const uint8_t *const runEnd = src + width;
				total += width;
				while (true) {
					if (fillWidth != 0) {
						while (src != runEnd && *src == previous) {
							++src;
							++fillWidth;
						}
						if (src == runEnd)
							break;
						endFillRun();
					}
					while (runEnd - src >= 2) {
						const unsigned a = src[0], b = src[1];
						if (a == previous || a == b)
							break;
						dst[0] = static_cast<uint8_t>(a);
						dst[1] = static_cast<uint8_t>(b);
						dst += 2;
						src += 2;
						previous = b;
					}
					if (src == runEnd)
						break;
					const unsigned color = *src++;
					if (color == previous && endsWithTwoOf(color)) {
						dst = ClosePixelsRun(pixelsControl, dst - 2);
						fillWidth = 3;
					} else {
						*dst++ = static_cast<uint8_t>(color);
						previous = color;
					}
				}
			}
		} while (src < srcEnd && IsClxOpaque(*src) && (control = *src++, true));

		// A run of 2 is worth a fill command only here, before transparent pixels:
		// it takes 2 bytes, a pixels command 3.
		if (fillWidth == 0) {
			if (dst - pixelsControl >= 3 && dst[-1] == dst[-2]) {
				previous = dst[-1];
				fillWidth = 2;
				dst -= 2;
			}
			dst = ClosePixelsRun(pixelsControl, dst);
		}
		if (fillWidth != 0)
			dst = ClxWriter::FillRun(dst, static_cast<uint8_t>(previous), fillWidth);
	}
	numPixels = total + transparentRunWidth;
	return ClxWriter::TransparentRun(dst, transparentRunWidth);
}

} // namespace

uint16_t Cl2ToClx(const uint8_t *data, size_t size,
    PointerOrValue<uint16_t> widthOrWidths, ClxWriter &clxData)
{
	uint32_t numGroups = 1;
	const uint32_t maybeNumFrames = LoadLE32(data);
	const uint8_t *groupBegin = data;

	// If it is a number of frames, then the last frame offset will be equal to the size of the file.
	if (LoadLE32(&data[maybeNumFrames * 4 + 4]) != size) {
		// maybeNumFrames is the address of the first group, right after
		// the list of group offsets.
		numGroups = maybeNumFrames / 4;
		clxData.AppendZeros(maybeNumFrames);
	}

	for (size_t group = 0; group < numGroups; ++group) {
		uint32_t numFrames;
		if (numGroups == 1) {
			numFrames = maybeNumFrames;
		} else {
			groupBegin = &data[LoadLE32(&data[group * 4])];
			numFrames = LoadLE32(groupBegin);
			WriteLE32(&clxData[4 * group], static_cast<uint32_t>(clxData.size()));
		}

		// CLX header: frame count, frame offset for each frame, file size
		const size_t clxDataOffset = clxData.size();
		clxData.AppendZeros(4 * (2 + static_cast<size_t>(numFrames)));
		WriteLE32(&clxData[clxDataOffset], numFrames);

		const uint8_t *frameEnd = &groupBegin[LoadLE32(&groupBegin[4])];
		for (size_t frame = 1; frame <= numFrames; ++frame) {
			WriteLE32(&clxData[clxDataOffset + 4 * frame],
			    static_cast<uint32_t>(clxData.size() - clxDataOffset));

			const uint8_t *frameBegin = frameEnd;
			frameEnd = &groupBegin[LoadLE32(&groupBegin[4 * (frame + 1)])];

			const uint16_t frameWidth = widthOrWidths.HoldsPointer() ? widthOrWidths.AsPointer()[frame - 1] : widthOrWidths.AsValue();

			const size_t frameHeaderPos = clxData.size();
			clxData.AppendZeros(ClxFrameHeaderSize);
			WriteLE16(&clxData[frameHeaderPos], ClxFrameHeaderSize);
			WriteLE16(&clxData[frameHeaderPos + 2], frameWidth);

			const uint8_t *src = frameBegin + LoadLE16(frameBegin);
			unsigned numPixels;
			clxData.End(EncodeFrame(src, frameEnd, clxData.Begin(2 * (frameEnd - src) + 16), numPixels));

			WriteLE16(&clxData[frameHeaderPos + 4], static_cast<uint16_t>(numPixels / frameWidth));
		}

		WriteLE32(&clxData[clxDataOffset + 4 * (1 + static_cast<size_t>(numFrames))], static_cast<uint32_t>(clxData.size() - clxDataOffset));
	}
	return numGroups == 1 ? 0 : numGroups;
}

} // namespace devilution
