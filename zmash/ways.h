/*
 * zmash level 9. Copyright (c) 2026 Parker Loflin. MIT, see COPYING.
 * One lane per length from 3 to 16. The two unused lanes have a cost
 * greater than that of the corresponding literals.
 */
static void FIND_PATH(struct passes* p, const uint8_t* input, unsigned from, unsigned to)
{
	const struct prices9* prices = &p->prices;
	const uint8_t* offsets = prices->symbol + OFFSETS;
	uint16_t* costs = p->costs;
	unsigned cut = 0;
	uint16_t base = 0;
#if defined(WAYS_SSE41)
	const __m128i low = _mm_loadu_si128((const __m128i*)offsets);
	const __m128i high = _mm_loadu_si128((const __m128i*)(offsets + 16));
	__m128i origin = _mm_setzero_si128();
#elif defined(WAYS_NEON)
#if defined(__aarch64__)
	uint8x16x2_t table = { { vld1q_u8(offsets), vld1q_u8(offsets + 16) } };
#else
	uint8x8x4_t table = { { vld1_u8(offsets), vld1_u8(offsets + 8),
		vld1_u8(offsets + 16), vld1_u8(offsets + 24) } };
#endif
	uint16x8_t origin = vdupq_n_u16(0);
#endif
	for (unsigned i = to; i-- > from; ) {
		/* Rebase every 256 bytes. Costs stored in the array wrap at
		 * 16 bits, while the comparisons use unsigned relative costs. */
		if (i + 1 == to || (i + 1) % 256 == 0) {
			base = costs[i + 1] - BASE;
#if defined(WAYS_SSE41)
			origin = _mm_set1_epi16((short)base);
#elif defined(WAYS_NEON)
			origin = vdupq_n_u16(base);
#endif
		}
		const uint8_t* symbols = p->symbols[i];
		unsigned cost = (uint16_t)(costs[i + 1] - base) + 16 * prices->symbol[input[i]];
#if defined(WAYS_SSE41)
		__m128i index = _mm_loadu_si128((const __m128i*)symbols);
		__m128i bytes = _mm_blendv_epi8(_mm_shuffle_epi8(low, index),
			_mm_shuffle_epi8(high, index), _mm_slli_epi16(index, 3));
		__m128i a = _mm_slli_epi16(_mm_cvtepu8_epi16(bytes), 4);
		__m128i b = _mm_slli_epi16(_mm_unpackhi_epi8(bytes, _mm_setzero_si128()), 4);
		a = _mm_add_epi16(a, _mm_loadu_si128((const __m128i*)prices->short_cost));
		b = _mm_add_epi16(b, _mm_loadu_si128((const __m128i*)(prices->short_cost + 8)));
		a = _mm_adds_epu16(a, _mm_sub_epi16(_mm_loadu_si128((const __m128i*)(costs + i + 3)), origin));
		b = _mm_adds_epu16(b, _mm_sub_epi16(_mm_loadu_si128((const __m128i*)(costs + i + 11)), origin));
		cost = min_unsigned(cost, _mm_extract_epi16(_mm_minpos_epu16(_mm_min_epu16(a, b)), 0));
#elif defined(WAYS_NEON)
#if defined(__aarch64__)
		uint8x16_t bytes = vqtbl2q_u8(table, vld1q_u8(symbols));
#else
		uint8x16_t bytes = vcombine_u8(vtbl4_u8(table, vld1_u8(symbols)),
			vtbl4_u8(table, vld1_u8(symbols + 8)));
#endif
		uint16x8_t a = vaddq_u16(vshll_n_u8(vget_low_u8(bytes), 4), vld1q_u16(prices->short_cost));
		uint16x8_t b = vaddq_u16(vshll_n_u8(vget_high_u8(bytes), 4), vld1q_u16(prices->short_cost + 8));
		a = vqaddq_u16(a, vsubq_u16(vld1q_u16(costs + i + 3), origin));
		b = vqaddq_u16(b, vsubq_u16(vld1q_u16(costs + i + 11), origin));
		uint16x8_t best = vminq_u16(a, b);
#if defined(__aarch64__)
		cost = min_unsigned(cost, vminvq_u16(best));
#else
		uint16x4_t pair = vmin_u16(vget_low_u16(best), vget_high_u16(best));
		pair = vpmin_u16(pair, pair);
		cost = min_unsigned(cost, vget_lane_u16(vpmin_u16(pair, pair), 0));
#endif
#else
		for (unsigned j = 0; j < SHORTS; ++j) {
			unsigned rest = (uint16_t)(costs[i + MIN_MATCH + j] - base);
			unsigned price = 16 * offsets[symbols[j]] + prices->short_cost[j];
			cost = min_unsigned(cost, min_unsigned(UINT16_MAX, price + rest));
		}
#endif
		/* A long match may also stop at the cheapest end encountered
		 * so far, or at the first possible end beyond 16 bytes. */
		unsigned most = p->length[i], best_end = 0;
		if (most > LONGEST) {
			unsigned ends[3] = { cut, i + LONGEST + 1, i + most };
			unsigned least = UINT32_MAX;
			for (unsigned k = 0; k < 3; ++k) {
				unsigned end = ends[k], len = end - i;
				if (len > most || len <= LONGEST)
					continue;
				unsigned value = (uint16_t)(costs[end] - base) + 16 * prices->length[len - MIN_MATCH];
				if (value <= least) {
					least = value;
					best_end = end;
				}
				if (k == 1)
					cut = best_end;
			}
			cost = min_unsigned(cost, least + 16 * offsets[symbols[SHORTS]] - 1);
		}
		unsigned step = LONGEST - (cost & 15);
		p->steps[i % GROUP] = step == 2 ? best_end - i : step;
		costs[i] = (cost | LITERAL) + base;
	}
}
#undef FIND_PATH
#undef WAYS_SSE41
#undef WAYS_NEON
