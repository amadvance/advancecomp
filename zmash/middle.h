/* Shared block queue for zmash levels 4 and 9. MIT, see COPYING. */
#ifndef ZMASH_MIDDLE_H
#define ZMASH_MIDDLE_H

#include "block.h"

enum { PIECES = 16, CAPACITY = 65536 };

/* A piece has its own histogram until we decide which neighbors to join.
 * Matches use positions relative to the beginning of the queue. */
struct piece {
	Counts counts;
	unsigned end, words, matches, estimate, gain;
};

struct queue {
	struct encoder enc;
	struct piece pieces[PIECES];
	const uint8_t* input;
	size_t size, base;
	unsigned waiting, price;
	struct match* list;
};

static inline unsigned distance_symbol(unsigned distance)
{
	unsigned x = distance - 1;
	unsigned extra = log2_floor(x | 2) - 1;
	return 2 * extra + (x >> extra);
}

#if defined(ZMASH_X86)
#define SSE41 __attribute__((target("sse4.1")))
typedef __m128i Bytes;

/* The exponent of 2x+1 as a float, and the first bit of its mantissa,
 * are the symbol of the offset x. Only for x = 0 it is less than zero. */
static inline SSE41 __m128i symbols8(__m128i x)
{
	const __m128i half = _mm_set1_epi16(-0x8000);
	__m128i a = _mm_srli_epi32(_mm_unpacklo_epi16(half, x), 15);
	__m128i b = _mm_srli_epi32(_mm_unpackhi_epi16(half, x), 15);
	a = _mm_srli_epi32(_mm_castps_si128(_mm_cvtepi32_ps(a)), 22);
	b = _mm_srli_epi32(_mm_castps_si128(_mm_cvtepi32_ps(b)), 22);
	return _mm_sub_epi16(_mm_packs_epi32(a, b), _mm_set1_epi16(256));
}

static inline SSE41 void transpose16(Bytes x[16])
{
	__m128i y[16];
	/* Interleaving both halves four times turns columns into rows. */
	for (unsigned round = 0; round < 2; ++round) {
		for (unsigned j = 0; j < 8; ++j) {
			y[2 * j] = _mm_unpacklo_epi8(x[j], x[j + 8]);
			y[2 * j + 1] = _mm_unpackhi_epi8(x[j], x[j + 8]);
		}
		for (unsigned j = 0; j < 8; ++j) {
			x[2 * j] = _mm_unpacklo_epi8(y[j], y[j + 8]);
			x[2 * j + 1] = _mm_unpackhi_epi8(y[j], y[j + 8]);
		}
	}
}
#elif defined(ZMASH_NEON)
typedef uint8x16_t Bytes;

/* As distance_symbol(). */
static inline uint8x8_t symbols8(uint16x8_t x)
{
	uint16x8_t zeros = vclzq_u16(vorrq_u16(x, vdupq_n_u16(2)));
	uint16x8_t extra = vsubq_u16(vdupq_n_u16(14), zeros);
	uint16x8_t top = vshlq_u16(x, vnegq_s16(vreinterpretq_s16_u16(extra)));
	return vmovn_u16(vaddq_u16(vaddq_u16(extra, extra), top));
}

static inline void transpose16(Bytes x[16])
{
	/* Interleaving both halves four times turns columns into rows. */
	for (unsigned round = 0; round < 4; ++round) {
		uint8x16x2_t y[8];
		for (unsigned j = 0; j < 8; ++j)
			y[j] = vzipq_u8(x[j], x[j + 8]);
		for (unsigned j = 0; j < 8; ++j) {
			x[2 * j] = y[j].val[0];
			x[2 * j + 1] = y[j].val[1];
		}
	}
}
#endif

struct span {
	uint32_t start, end, distance;
};

unsigned zmash_lengths(const uint32_t* counts, unsigned n, uint8_t* lens, unsigned* total);
void zmash_add_group(struct queue* q, const struct span* spans, unsigned count, unsigned bytes);

#endif
