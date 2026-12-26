#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace devilution {

/**
 * CLX frame header is 6 bytes:
 *
 *  Bytes |   Type   | Value
 * :-----:|:--------:|-------------
 *  0..2  | uint16_t | header size
 *  2..4  | uint16_t | width
 *  4..6  | uint16_t | height
 */
constexpr size_t ClxFrameHeaderSize = 6;

inline void AppendClxTransparentRun(unsigned width, std::vector<uint8_t> &out)
{
	while (width >= 0x7F) {
		out.push_back(0x7F);
		width -= 0x7F;
	}
	if (width == 0)
		return;
	out.push_back(width);
}

inline void AppendClxFillRun(uint8_t color, unsigned width, std::vector<uint8_t> &out)
{
	while (width >= 0x3F) {
		out.push_back(0x80);
		out.push_back(color);
		width -= 0x3F;
	}
	if (width == 0)
		return;
	out.push_back(0xBF - width);
	out.push_back(color);
}

inline void AppendClxPixelsRun(const uint8_t *src, unsigned width, std::vector<uint8_t> &out)
{
	while (width >= 0x41) {
		out.push_back(0xBF);
		for (size_t i = 0; i < 0x41; ++i)
			out.push_back(src[i]);
		width -= 0x41;
		src += 0x41;
	}
	if (width == 0)
		return;
	out.push_back(256 - width);
	for (size_t i = 0; i < width; ++i)
		out.push_back(src[i]);
}

inline void AppendClxPixelsOrFillRun(const uint8_t *src, size_t length, std::vector<uint8_t> &out)
{
	const uint8_t *begin = src;
	const uint8_t *prevColorBegin = src;
	unsigned prevColorRunLength = 1;
	uint8_t prevColor = *src++;
	while (--length > 0) {
		const uint8_t color = *src;
		if (prevColor == color) {
			++prevColorRunLength;
		} else {
			// A tunable parameter that decides at which minimum length we encode a fill run.
			// 3 appears to be optimal for most of our data (much better than 2, rarely very slightly worse than 4).
			constexpr unsigned MinFillRunLength = 3;
			if (prevColorRunLength >= MinFillRunLength) {
				AppendClxPixelsRun(begin, static_cast<unsigned>(prevColorBegin - begin), out);
				AppendClxFillRun(prevColor, prevColorRunLength, out);
				begin = src;
			}
			prevColorBegin = src;
			prevColorRunLength = 1;
			prevColor = color;
		}
		++src;
	}

	// Here we use 2 instead of `MinFillRunLength` because we know that this run
	// is followed by transparent pixels.
	// Width=2 Fill command takes 2 bytes, while the Pixels command is 3 bytes.
	if (prevColorRunLength >= 2) {
		AppendClxPixelsRun(begin, static_cast<unsigned>(prevColorBegin - begin), out);
		AppendClxFillRun(prevColor, prevColorRunLength, out);
	} else {
		AppendClxPixelsRun(begin, static_cast<unsigned>(prevColorBegin - begin + prevColorRunLength), out);
	}
}

/** Copies a run of pixels. Most runs are short, so there is no call for them. */
inline uint8_t *CopyClxPixels(uint8_t *dst, const uint8_t *src, size_t width)
{
	if (width >= 32) {
		memcpy(dst, src, width);
		return dst + width;
	}
	for (; width >= 4; width -= 4) {
		const uint8_t a = src[0], b = src[1], c = src[2], d = src[3];
		src += 4;
		dst[0] = a;
		dst[1] = b;
		dst[2] = c;
		dst[3] = d;
		dst += 4;
	}
	for (; width != 0; --width)
		*dst++ = *src++;
	return dst;
}

/**
 * @brief Collects CLX data for the conversions during a level load.
 *
 * Same encoding as the functions above. Those check the capacity of the vector and update it for
 * every byte; here the space for a whole run is checked once and the bytes go through a plain pointer.
 */
class ClxWriter {
public:
	explicit ClxWriter(size_t capacity)
	    : buffer_(new uint8_t[capacity])
	    , pos_(buffer_.get())
	    , end_(buffer_.get() + capacity)
	{
	}

	[[nodiscard]] size_t size() const
	{
		return pos_ - buffer_.get();
	}

	/** Valid until something is appended. */
	uint8_t &operator[](size_t offset)
	{
		return buffer_[offset];
	}

	/** Appends `size` zero bytes. */
	void AppendZeros(size_t size)
	{
		MakeRoom(size);
		memset(pos_, 0, size);
		pos_ += size;
	}

	void AppendTransparentRun(unsigned width)
	{
		if (width == 0)
			return;
		MakeRoom(width / 0x7F + 1);
		pos_ = TransparentRun(pos_, width);
	}

	void AppendPixelsOrFillRun(const uint8_t *src, size_t length)
	{
		// A fill run takes 2 bytes for 3 pixels or more (2 at the end) and can be followed by one more
		// control byte, so the control bytes of the pixel runs are all that is needed on top.
		MakeRoom(length + length / 0x41 + 4);
		uint8_t *dst = pos_;
		const uint8_t *begin = src;
		const uint8_t *const end = src + length;
		while (end - src >= 3) {
			const uint8_t color = src[1];
			if (src[2] != color) {
				src += 2; // No run of 3 can start at either of these two.
				continue;
			}
			if (src[0] != color) {
				++src;
				continue;
			}
			const uint8_t *const runBegin = src;
			src += 3;
			while (src != end && *src == color)
				++src;
			dst = PixelsRun(dst, begin, runBegin - begin);
			dst = FillRun(dst, color, src - runBegin);
			begin = src;
		}

		// Runs of 2 are worth it only at the end, where transparent pixels follow:
		// a fill command takes 2 bytes, a pixels command 3.
		if (end - begin >= 2 && end[-1] == end[-2]) {
			dst = PixelsRun(dst, begin, end - 2 - begin);
			dst = FillRun(dst, end[-1], 2);
		} else {
			dst = PixelsRun(dst, begin, end - begin);
		}
		pos_ = dst;
	}

	static uint8_t *TransparentRun(uint8_t *dst, unsigned width)
	{
		for (; width >= 0x7F; width -= 0x7F)
			*dst++ = 0x7F;
		if (width != 0)
			*dst++ = static_cast<uint8_t>(width);
		return dst;
	}

	static uint8_t *PixelsRun(uint8_t *dst, const uint8_t *src, size_t width)
	{
		for (; width >= 0x41; width -= 0x41) {
			*dst++ = 0xBF;
			memcpy(dst, src, 0x41);
			dst += 0x41;
			src += 0x41;
		}
		if (width != 0) {
			*dst++ = static_cast<uint8_t>(256 - width);
			dst = CopyClxPixels(dst, src, width);
		}
		return dst;
	}

	static uint8_t *FillRun(uint8_t *dst, uint8_t color, size_t width)
	{
		for (; width >= 0x3F; width -= 0x3F) {
			*dst++ = 0x80;
			*dst++ = color;
		}
		if (width != 0) {
			*dst++ = static_cast<uint8_t>(0xBF - width);
			*dst++ = color;
		}
		return dst;
	}

	/** Makes room for `size` more bytes and returns the place for them. */
	uint8_t *Begin(size_t size)
	{
		MakeRoom(size);
		return pos_;
	}

	/** Ends what Begin() started: `end` is behind the last byte written. */
	void End(uint8_t *end)
	{
		pos_ = end;
	}

	/** Returns the data in an array of exactly the right size. */
	std::unique_ptr<uint8_t[]> Finish()
	{
		const size_t total = size();
		std::unique_ptr<uint8_t[]> result { new uint8_t[total] };
		memcpy(result.get(), buffer_.get(), total);
		buffer_ = nullptr;
		pos_ = end_ = nullptr;
		return result;
	}

private:
	void MakeRoom(size_t bytes)
	{
		if (static_cast<size_t>(end_ - pos_) < bytes)
			Grow(bytes);
	}

	void Grow(size_t bytes)
	{
		const size_t used = size();
		const size_t capacity = used + bytes + used / 4 + 64;
		std::unique_ptr<uint8_t[]> larger { new uint8_t[capacity] };
		memcpy(larger.get(), buffer_.get(), used);
		buffer_ = std::move(larger);
		pos_ = buffer_.get() + used;
		end_ = buffer_.get() + capacity;
	}

	std::unique_ptr<uint8_t[]> buffer_;
	uint8_t *pos_;
	uint8_t *end_;
};

} // namespace devilution
