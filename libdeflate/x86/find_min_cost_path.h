/*
 * x86/find_min_cost_path.h - AVX2 and SSE4.1 versions of deflate_min_packed_cost
 *
 * Copyright 2026 Google LLC
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without
 * restriction, including without limitation the rights to use,
 * copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following
 * conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
 * OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
 * HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef LIB_X86_FIND_MIN_COST_PATH_H
#define LIB_X86_FIND_MIN_COST_PATH_H

#include "cpu_features.h"

#if defined(__GNUC__) || defined(__clang__) || defined(_MSC_VER)

#define ATTRIBUTES	_target_attribute("avx2")

/*
 * Return the minimum of '(length_costs[len] + cost_to_end[len]) mod 2^32' over
 * 'start_len <= len <= max_len', assuming 'start_len <= max_len'.
 *
 * This is used to find the best length to choose for a match that has multiple
 * lengths available.  For details, see find_min_cost_path_template.h.
 *
 * This implementation processes 8 lengths at a time using AVX2, and it can read
 * up to 'length_costs[max_len + 7]' and 'cost_to_end[max_len + 7]'.
 */
static forceinline ATTRIBUTES u32
deflate_min_packed_cost_avx2(const u32 *length_costs, const u32 *cost_to_end,
			     const size_t start_len, const size_t max_len)
{
	size_t len = start_len;
	/* Aligned to avoid a cacheline split */
	static const u32 _aligned_attribute(64) tail_masks[15] = {
		0, 0, 0, 0, 0, 0, 0, 0, ~0U, ~0U, ~0U, ~0U, ~0U, ~0U, ~0U,
	};
	__m256i v_best, v_cost;
	__m128i best128;

	STATIC_ASSERT(COST_SIMD_PADDING >= 7);

	/*
	 * Compute the packed (cost, len) values for the first 8 lengths.  If
	 * fewer than 8 lengths are being considered, this loads entries past
	 * max_len; that's safe because cost_to_end and length_costs have 7
	 * padding entries at the end, and the extra lanes are masked out below.
	 */
	v_best = _mm256_add_epi32(
		_mm256_loadu_si256((const __m256i *)&length_costs[len]),
		_mm256_loadu_si256((const __m256i *)&cost_to_end[len]));
	if (likely(len + 7 >= max_len)) {
		/*
		 * <= 8 lengths: set the lanes past max_len to all 1s so that
		 * they won't be chosen as the minimum.
		 */
		v_best = _mm256_or_si256(
			v_best,
			_mm256_loadu_si256((const __m256i *)&tail_masks[len + 7 - max_len]));
	} else {
		/*
		 * > 8 lengths: process full vectors of 8, then use an
		 * overlapping vector ending at max_len for the last 1..8.
		 */
		len += 8;
		while (len + 7 < max_len) {
			v_cost = _mm256_add_epi32(
				_mm256_loadu_si256((const __m256i *)&length_costs[len]),
				_mm256_loadu_si256((const __m256i *)&cost_to_end[len]));
			v_best = _mm256_min_epu32(v_cost, v_best);
			len += 8;
		}
		len = max_len - 7;
		v_cost = _mm256_add_epi32(
			_mm256_loadu_si256((const __m256i *)&length_costs[len]),
			_mm256_loadu_si256((const __m256i *)&cost_to_end[len]));
		v_best = _mm256_min_epu32(v_cost, v_best);
	}
	/* Return the minimum of the 8 lanes of v_best. */
	best128 = _mm_min_epu32(_mm256_castsi256_si128(v_best),
				_mm256_extracti128_si256(v_best, 1));
	best128 = _mm_min_epu32(best128, _mm_shuffle_epi32(best128, 0x31));
	best128 = _mm_min_epu32(best128, _mm_shuffle_epi32(best128, 0x02));
	return _mm_cvtsi128_si32(best128);
}
#define deflate_min_packed_cost_simd	deflate_min_packed_cost_avx2
#define have_min_packed_cost_simd()	HAVE_AVX2(get_x86_cpu_features())

#if GCC_PREREQ(4, 9) || __has_builtin(__builtin_cpu_supports)

static forceinline _target_attribute("sse4.1") __m128i
deflate_packed_costs_sse41(const u32 *length_costs, const u32 *cost_to_end,
			   size_t len)
{
	return _mm_add_epi32(
		_mm_loadu_si128((const __m128i *)&length_costs[len]),
		_mm_loadu_si128((const __m128i *)&cost_to_end[len]));
}

/* As above, with four packed (cost, length) values per vector. */
static forceinline _target_attribute("sse4.1") u32
deflate_min_packed_cost_sse41(const u32 *length_costs, const u32 *cost_to_end,
			      size_t len, const size_t max_len)
{
	static const u32 _aligned_attribute(32) tail_masks[7] = {
		0, 0, 0, 0, ~0U, ~0U, ~0U,
	};
	__m128i best, cost;

	STATIC_ASSERT(COST_SIMD_PADDING >= 3);

	best = deflate_packed_costs_sse41(length_costs, cost_to_end, len);
	if (likely(len + 3 >= max_len)) {
		/* Mask out up to three entries read from the padding. */
		best = _mm_or_si128(best, _mm_loadu_si128(
			(const __m128i *)&tail_masks[len + 3 - max_len]));
	} else {
		/* The last vector may overlap the preceding one. */
		for (len += 4; len + 3 < max_len; len += 4) {
			cost = deflate_packed_costs_sse41(length_costs,
							  cost_to_end, len);
			best = _mm_min_epu32(best, cost);
		}
		cost = deflate_packed_costs_sse41(length_costs, cost_to_end,
						  max_len - 3);
		best = _mm_min_epu32(best, cost);
	}
	best = _mm_min_epu32(best, _mm_shuffle_epi32(best, 0x31));
	best = _mm_min_epu32(best, _mm_shuffle_epi32(best, 0x02));
	return _mm_cvtsi128_si32(best);
}
#define have_min_packed_cost_sse41()	__builtin_cpu_supports("sse4.1")

#endif /* __builtin_cpu_supports */

#endif /* defined(__GNUC__) || defined(__clang__) || defined(_MSC_VER) */

#endif /* LIB_X86_FIND_MIN_COST_PATH_H */
