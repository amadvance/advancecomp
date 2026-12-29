/*
 * This file is part of the Advance project.
 *
 * Copyright (C) 2002, 2003 Andrea Mazzoleni
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include "portable.h"

#include "scroll.h"
#include "data.h"

#include <new>

/*
 * SSE2 support on x86. It's always present on x86_64, while on i386 it's
 * selected at runtime with __builtin_cpu_supports(). The function is
 * compiled with the target attribute, so no global -msse2 is required.
 * GCC supports the target attribute with intrinsics starting from
 * version 4.9. DJGPP is excluded because plain DOS may not enable the
 * SSE state in CR4.
 */
#if (defined(__x86_64__) || defined(__i386__)) && !defined(__DJGPP__) \
	&& (defined(__clang__) || (defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9))))
#define USE_SSE2 1
#include <emmintrin.h>
#endif

/*
 * NEON support on ARM, selected at compile time. It's always present on AArch64.
 */
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define USE_NEON 1
#include <arm_neon.h>
#endif

static unsigned compare_line_def(unsigned width, unsigned height, const unsigned char* p0, const unsigned char* p1, unsigned line)
{
	unsigned i, j;
	unsigned count = 0;

	for (i = 0; i < height; ++i) {
		/* standard C implementation */
		for (j = 0; j < width; ++j) {
			if (p0[0] == p1[0])
				++count;
			++p0;
			++p1;
		}
		p0 += line - width;
		p1 += line - width;
	}

	return count;
}

#if USE_SSE2
__attribute__((target("sse2")))
static unsigned compare_line_sse2(unsigned width, unsigned height, const unsigned char* p0, const unsigned char* p1, unsigned line)
{
	unsigned i;
	unsigned count = 0;
	const __m128i zero = _mm_setzero_si128();

	for (i = 0; i < height; ++i) {
		unsigned j = 0;
		__m128i acc64 = zero;

		while (j + 16 <= width) {
			/* each 8 bit lane counts at most 255 matches before overflowing */
			unsigned run = (width - j) / 16;
			__m128i acc8 = zero;

			if (run > 255)
				run = 255;

			for (; run; --run) {
				__m128i a = _mm_loadu_si128((const __m128i*)(p0 + j));
				__m128i b = _mm_loadu_si128((const __m128i*)(p1 + j));
				/* equal bytes are 0xFF (-1), so subtracting increments the lane */
				acc8 = _mm_sub_epi8(acc8, _mm_cmpeq_epi8(a, b));
				j += 16;
			}

			/* horizontal sum of the 8 bit lanes into two 64 bit lanes */
			acc64 = _mm_add_epi64(acc64, _mm_sad_epu8(acc8, zero));
		}

		count += _mm_cvtsi128_si32(acc64) + _mm_cvtsi128_si32(_mm_unpackhi_epi64(acc64, acc64));

		for (; j < width; ++j) {
			if (p0[j] == p1[j])
				++count;
		}

		p0 += line;
		p1 += line;
	}

	return count;
}
#endif

#if USE_NEON
static unsigned compare_line_neon(unsigned width, unsigned height, const unsigned char* p0, const unsigned char* p1, unsigned line)
{
	unsigned i;
	unsigned count = 0;

	for (i = 0; i < height; ++i) {
		unsigned j = 0;
		uint64x2_t acc64 = vdupq_n_u64(0);

		while (j + 16 <= width) {
			/* each 8 bit lane counts at most 255 matches before overflowing */
			unsigned run = (width - j) / 16;
			uint8x16_t acc8 = vdupq_n_u8(0);

			if (run > 255)
				run = 255;

			for (; run; --run) {
				uint8x16_t a = vld1q_u8(p0 + j);
				uint8x16_t b = vld1q_u8(p1 + j);
				/* equal bytes are 0xFF (-1), so subtracting increments the lane */
				acc8 = vsubq_u8(acc8, vceqq_u8(a, b));
				j += 16;
			}

			/* horizontal sum of the 8 bit lanes into two 64 bit lanes */
			acc64 = vaddq_u64(acc64, vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(acc8))));
		}

		count += (unsigned)(vgetq_lane_u64(acc64, 0) + vgetq_lane_u64(acc64, 1));

		for (; j < width; ++j) {
			if (p0[j] == p1[j])
				++count;
		}

		p0 += line;
		p1 += line;
	}

	return count;
}
#endif

static unsigned compare_line(unsigned width, unsigned height, const unsigned char* p0, const unsigned char* p1, unsigned line)
{
#if USE_NEON
	return compare_line_neon(width, height, p0, p1, line);
#else
#if USE_SSE2
#if defined(__SSE2__)
	/* SSE2 always available, like on x86_64 */
	return compare_line_sse2(width, height, p0, p1, line);
#else
	static int has_sse2 = -1;

	if (has_sse2 < 0) {
		__builtin_cpu_init();
		has_sse2 = __builtin_cpu_supports("sse2") != 0;
	}

	if (has_sse2)
		return compare_line_sse2(width, height, p0, p1, line);
#endif
#endif
	return compare_line_def(width, height, p0, p1, line);
#endif
}

static unsigned compare_shift(int x, int y, unsigned width, unsigned height, unsigned char* p0, unsigned char* p1, unsigned pixel, unsigned line)
{
	unsigned count;

	int dx = width - abs(x);
	int dy = height - abs(y);

	if (x < 0)
		p1 += -x * pixel;
	else
		p0 += x * pixel;

	if (y < 0)
		p1 += -y * line;
	else
		p0 += y * line;

	/* the exact number of equal pixels isn't really required, the */
	/* number of equal channels also works well */
	count = compare_line(dx * pixel, dy, p0, p1, line) / pixel;

	return count;
}

static void compare(adv_scroll* scroll, int* x, int* y, unsigned width, unsigned height, unsigned char* p0, unsigned char* p1, unsigned pixel, unsigned line)
{
	int i, j;
	int best_x;
	int best_y;
	unsigned best_count;
	unsigned prev_count;
	unsigned total;

	best_x = 0;
	best_y = 0;
	best_count = compare_shift(0, 0, width, height, p0, p1, pixel, line);

	prev_count = 0;

	total = width * height;

	for (i = -scroll->range_dx; i <= scroll->range_dx; ++i) {
		/* skip the shifts without any overlap between the images */
		if ((unsigned)abs(i) >= width)
			continue;

		for (j = -scroll->range_dy; j <= scroll->range_dy; ++j) {
			if ((unsigned)abs(j) >= height)
				continue;

			if ((j || i) && (abs(i) + abs(j) <= scroll->range_limit)) {
				unsigned count;

				count = compare_shift(i, j, width, height, p0, p1, pixel, line);
				if (count > best_count) {
					prev_count = best_count;
					best_count = count;
					best_x = i;
					best_y = j;
				} else if (count > prev_count) {
					prev_count = count;
				}
			}
		}
	}

	/* if the number of matching pixel is too small don't scroll */
	if (best_count < total / 4) {
		*x = 0;
		*y = 0;
	} else {
		*x = best_x;
		*y = best_y;
	}
}

static void insert(adv_scroll_info* info, int x, int y)
{
	if (info->mac == info->max) {
		unsigned max = info->max ? info->max * 2 : 64;
		adv_scroll_coord* map;

		/* check for overflow */
		if (max <= info->max || max > (size_t)-1 / sizeof(adv_scroll_coord))
			throw std::bad_alloc();

		map = (adv_scroll_coord*)realloc(info->map, max * sizeof(adv_scroll_coord));
		if (!map)
			throw std::bad_alloc();

		info->map = map;
		info->max = max;
	}

	info->map[info->mac].x = x;
	info->map[info->mac].y = y;
	++info->mac;
}

void scroll_analyze(adv_scroll* scroll, unsigned pix_width, unsigned pix_height, unsigned pix_pixel, unsigned char* pix_ptr, unsigned pix_scanline)
{
	unsigned char* ptr;
	unsigned scanline;
	unsigned i;
	bool same;

	scanline = pix_width * pix_pixel;
	ptr = data_alloc(pix_height * scanline);

	for (i = 0; i < pix_height; ++i) {
		memcpy(ptr + i * scanline, pix_ptr + i * pix_scanline, scanline);
	}

	data_free(scroll->pre_ptr);
	scroll->pre_ptr = scroll->cur_ptr;
	scroll->cur_ptr = ptr;

	/* images of different format cannot be compared */
	same = pix_width == scroll->cur_width && pix_height == scroll->cur_height && pix_pixel == scroll->cur_pixel;
	scroll->cur_width = pix_width;
	scroll->cur_height = pix_height;
	scroll->cur_pixel = pix_pixel;

	if (scroll->pre_ptr && scroll->cur_ptr && same) {
		int x;
		int y;
		compare(scroll, &x, &y, pix_width, pix_height, scroll->pre_ptr, scroll->cur_ptr, pix_pixel, scanline);
		insert(scroll->info, x, y);
	} else {
		insert(scroll->info, 0, 0);
	}
}

static void postprocessing(adv_scroll_info* info)
{
	int px = 0;
	int py = 0;
	int min_x = 0;
	int min_y = 0;
	int max_x = 0;
	int max_y = 0;
	unsigned i;

	for (i = 0; i < info->mac; ++i) {
		px += info->map[i].x;
		py += info->map[i].y;
		if (px < min_x)
			min_x = px;
		if (py < min_y)
			min_y = py;
		if (px > max_x)
			max_x = px;
		if (py > max_y)
			max_y = py;
	}

	info->x = -min_x;
	info->y = -min_y;
	info->width = max_x - min_x;
	info->height = max_y - min_y;
}

adv_scroll* scroll_init(int dx, int dy, int limit)
{
	adv_scroll* scroll = (adv_scroll*)malloc(sizeof(adv_scroll));
	if (!scroll)
		throw std::bad_alloc();

	scroll->info = (adv_scroll_info*)malloc(sizeof(adv_scroll_info));
	if (!scroll->info) {
		free(scroll);
		throw std::bad_alloc();
	}

	scroll->info->map = 0;
	scroll->info->mac = 0;
	scroll->info->max = 0;

	scroll->range_dx = dx;
	scroll->range_dy = dy;
	scroll->range_limit = limit;

	scroll->cur_ptr = 0;
	scroll->pre_ptr = 0;
	scroll->cur_width = 0;
	scroll->cur_height = 0;
	scroll->cur_pixel = 0;

	return scroll;
}

void scroll_last_get(adv_scroll* scroll, int* x, int* y)
{
	if (!scroll->info || !scroll->info->mac) {
		*x = 0;
		*y = 0;
	} else {
		*x = scroll->info->map[scroll->info->mac - 1].x;
		*y = scroll->info->map[scroll->info->mac - 1].y;
	}
}

adv_scroll_info* scroll_info_init(adv_scroll* scroll)
{
	adv_scroll_info* info = scroll->info;

	postprocessing(info);

	scroll->info = 0;

	return info;
}

void scroll_info_done(adv_scroll_info* info)
{
	free(info->map);
	free(info);
}

void scroll_done(adv_scroll* scroll)
{
	data_free(scroll->pre_ptr);
	data_free(scroll->cur_ptr);
	if (scroll->info)
		scroll_info_done(scroll->info);
	free(scroll);
}

