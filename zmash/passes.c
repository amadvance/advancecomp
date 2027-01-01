/*
 * zmash level 9, translated from Rust for AdvanceCOMP.
 * Copyright (c) 2026 Parker Loflin. MIT license, see COPYING.
 */
#include "middle.h"

enum {
	REGION = 32768, GROUP = 4096, GROUPS = REGION / GROUP,
	LONGEST = 16, SHORTS = LONGEST - MIN_MATCH + 1,
	LITERAL = 15, BASE = (17 * 15 << 4) | LITERAL, FAR = 0x7f7f,
	ONE = 256, BLOCK = 512,
	AHEAD = 64 /* Prefetch the sets of the strings this far ahead. */
};

#define HASH UINT32_C(0x93d765dd)

/* rows.rs. A set contains the four most recent positions with the same
 * high hash bits. The low hash bits are added above the window bits of
 * the position, so a subtraction compares the hash and gives a distance. */
struct set {
	uint32_t entry[4];
};

/* Log sizes relative to 32 sets. Zero means infer from adjacent lengths. */
static const uint8_t few[LONGEST] = { 0, 0, 2, 2, 0, 2, 0, 0, 2, 0, 0, 0, 0, 0, 0, 2 };
static const uint8_t many[LONGEST] = { 0, 0, 3, 3, 2, 2, 3, 0, 2, 0, 0, 2, 0, 0, 0, 2 };

struct prices9 {
	uint8_t symbol[SYMBOLS], length[256];
	uint16_t short_cost[16];
};

struct passes {
	struct queue queue;
	struct match list[CAPACITY];
	struct span spans[GROUP / MIN_MATCH + 1];
	Counts counts, behind[GROUPS];
	struct prices9 prices;
	uint16_t steps[GROUP], costs[REGION + MAX_MATCH + 1];
	uint32_t hash[LONGEST + REGION + 4 + AHEAD];
	/* Offset minus one. Values >= WINDOW represent missing matches.
	 * Only the 16-byte chains need the preceding region as well. */
	uint16_t near[SHORTS - 1][REGION + 4];
	uint16_t chain[WINDOW + REGION + 4];
	uint16_t length[REGION], offset[REGION];
	uint8_t symbols[REGION][16];
	struct set tables[];
};

static uint16_t* offsets(struct passes* p, unsigned row)
{
	return row == SHORTS - 1 ? p->chain + WINDOW : p->near[row];
}

#if !defined(ZMASH_NEON)
/* Add one byte to each of 16 hashes. */
static inline void scalar_hash16(uint32_t* hash, const uint8_t* bytes)
{
	for (unsigned i = 0; i < 16; ++i)
		hash[i] = (hash[i] + bytes[i]) * HASH;
}

/* Insert four positions in order, as they may share a set. Return the
 * distances minus one. */
static inline void scalar_push4(struct set* table, unsigned shift, const uint32_t* hash,
	uint32_t pos, uint16_t* off)
{
	for (unsigned i = 0; i < 4; ++i) {
		struct set* set = &table[hash[i] >> shift];
		uint32_t value = (hash[i] << 15) + pos + i;
		uint32_t least = UINT32_MAX;
		for (unsigned j = 0; j < 4; ++j) {
			uint32_t d = value - set->entry[j];
			if (d < least)
				least = d;
		}
		for (unsigned j = 3; j; --j)
			set->entry[j] = set->entry[j - 1];
		set->entry[0] = value;
		off[i] = min_unsigned(least - 1, UINT16_MAX);
	}
}

/* Return a bit for each position where the farther match is valid, but
 * was not taken. */
static inline unsigned scalar_merge8(const uint16_t* prev, const uint16_t* more, uint16_t* row)
{
	unsigned differs = 0;
	for (unsigned i = 0; i < 8; ++i) {
		unsigned a = prev[i], b = prev[i + 1];
		unsigned off = a == b ? a : more[i];
		unsigned far = a > b ? a : b;
		differs |= (off != far && far < WINDOW) << i;
		row[i] = off;
	}
	return differs;
}

static inline void scalar_symbols16(struct passes* p, unsigned at)
{
	for (unsigned i = at; i < at + 16; ++i) {
		for (unsigned j = 0; j < SHORTS; ++j)
			p->symbols[i][j] = distance_symbol(offsets(p, j)[i] + 1);
		p->symbols[i][SHORTS] = distance_symbol(p->offset[i] + 1);
	}
}

#define LOOKUP scalar_lookup
#define FILL_ROWS scalar_fill_rows
#define HASH16 scalar_hash16
#define PUSH4 scalar_push4
#define MERGE8 scalar_merge8
#define SYMBOLS16 scalar_symbols16
#include "rows.h"
#endif

#if defined(ZMASH_X86)
#define SSE41 __attribute__((target("sse4.1")))

static inline SSE41 void simd_hash16(uint32_t* hash, const uint8_t* bytes)
{
	const __m128i factor = _mm_set1_epi32(HASH);
	__m128i next = _mm_loadu_si128((const __m128i*)bytes);
	for (unsigned i = 0; i < 16; i += 4) {
		__m128i* to = (__m128i*)(hash + i);
		__m128i sum = _mm_add_epi32(_mm_loadu_si128(to), _mm_cvtepu8_epi32(next));
		_mm_storeu_si128(to, _mm_mullo_epi32(sum, factor));
		next = _mm_srli_si128(next, 4);
	}
}

static inline SSE41 __m128i push(struct set* set, __m128i value)
{
	__m128i* entry = (__m128i*)set->entry;
	__m128i old = _mm_loadu_si128(entry);
	_mm_storeu_si128(entry, _mm_alignr_epi8(old, value, 12));
	return _mm_sub_epi32(value, old);
}

/* The lesser of lanes 0 and 2 of both, then of lanes 1 and 3. */
static inline SSE41 __m128i lesser(__m128i a, __m128i b)
{
	return _mm_min_epu32(_mm_unpacklo_epi32(a, b), _mm_unpackhi_epi32(a, b));
}

static inline SSE41 void simd_push4(struct set* table, unsigned shift, const uint32_t* hash,
	uint32_t pos, uint16_t* off)
{
	__m128i value = _mm_slli_epi32(_mm_loadu_si128((const __m128i*)hash), 15);
	value = _mm_add_epi32(value, _mm_add_epi32(_mm_set1_epi32(pos), _mm_setr_epi32(0, 1, 2, 3)));
	__m128i a = push(&table[hash[0] >> shift], _mm_shuffle_epi32(value, 0x00));
	__m128i b = push(&table[hash[1] >> shift], _mm_shuffle_epi32(value, 0x55));
	__m128i c = push(&table[hash[2] >> shift], _mm_shuffle_epi32(value, 0xaa));
	__m128i d = push(&table[hash[3] >> shift], _mm_shuffle_epi32(value, 0xff));
	__m128i ab = lesser(a, b), cd = lesser(c, d);
	__m128i least = _mm_min_epu32(_mm_unpacklo_epi64(ab, cd), _mm_unpackhi_epi64(ab, cd));
	least = _mm_add_epi32(least, _mm_set1_epi32(-1));
	least = _mm_min_epu32(least, _mm_set1_epi32(UINT16_MAX));
	_mm_storel_epi64((__m128i*)off, _mm_packus_epi32(least, least));
}

static inline SSE41 unsigned simd_merge8(const uint16_t* prev, const uint16_t* more, uint16_t* row)
{
	__m128i a = _mm_loadu_si128((const __m128i*)prev);
	__m128i b = _mm_loadu_si128((const __m128i*)(prev + 1));
	__m128i off = _mm_blendv_epi8(_mm_loadu_si128((const __m128i*)more), a, _mm_cmpeq_epi16(a, b));
	__m128i far = _mm_max_epu16(a, b);
	_mm_storeu_si128((__m128i*)row, off);
	/* The sign bit is set when the farther match is out of the window. */
	__m128i same = _mm_or_si128(_mm_cmpeq_epi16(off, far), _mm_srai_epi16(far, 15));
	return _mm_movemask_epi8(_mm_packs_epi16(same, same)) % 256 ^ 255;
}

/* The exponent of 2x+1 as a float, and the first bit of its mantissa,
 * are the symbol of the offset x. Only for x = 0 it is less than zero. */
static inline SSE41 __m128i symbols8(const uint16_t* off)
{
	const __m128i half = _mm_set1_epi16(-0x8000);
	__m128i x = _mm_loadu_si128((const __m128i*)off);
	__m128i a = _mm_srli_epi32(_mm_unpacklo_epi16(half, x), 15);
	__m128i b = _mm_srli_epi32(_mm_unpackhi_epi16(half, x), 15);
	a = _mm_srli_epi32(_mm_castps_si128(_mm_cvtepi32_ps(a)), 22);
	b = _mm_srli_epi32(_mm_castps_si128(_mm_cvtepi32_ps(b)), 22);
	return _mm_sub_epi16(_mm_packs_epi32(a, b), _mm_set1_epi16(256));
}

static inline SSE41 void simd_symbols16(struct passes* p, unsigned at)
{
	__m128i x[16], y[16];
	for (unsigned j = 0; j <= SHORTS; ++j) {
		const uint16_t* off = (j < SHORTS ? offsets(p, j) : p->offset) + at;
		x[j] = _mm_packus_epi16(symbols8(off), symbols8(off + 8));
	}
	x[15] = _mm_setzero_si128();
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
	for (unsigned j = 0; j < 16; ++j)
		_mm_storeu_si128((__m128i*)p->symbols[at + j], x[j]);
}

#define LOOKUP SSE41 simd_lookup
#define FILL_ROWS SSE41 simd_fill_rows
#elif defined(ZMASH_NEON)
static inline void simd_hash16(uint32_t* hash, const uint8_t* bytes)
{
	const uint32x4_t factor = vdupq_n_u32(HASH);
	uint8x16_t next = vld1q_u8(bytes);
	uint16x8_t low = vmovl_u8(vget_low_u8(next)), high = vmovl_u8(vget_high_u8(next));
	vst1q_u32(hash, vmulq_u32(vaddw_u16(vld1q_u32(hash), vget_low_u16(low)), factor));
	vst1q_u32(hash + 4, vmulq_u32(vaddw_u16(vld1q_u32(hash + 4), vget_high_u16(low)), factor));
	vst1q_u32(hash + 8, vmulq_u32(vaddw_u16(vld1q_u32(hash + 8), vget_low_u16(high)), factor));
	vst1q_u32(hash + 12, vmulq_u32(vaddw_u16(vld1q_u32(hash + 12), vget_high_u16(high)), factor));
}

/* Return the least difference of each half of the set. */
static inline uint32x2_t push(struct set* set, uint32_t value)
{
	uint32x4_t new = vdupq_n_u32(value), old = vld1q_u32(set->entry);
	vst1q_u32(set->entry, vextq_u32(new, old, 3));
	uint32x4_t by = vsubq_u32(new, old);
	return vmin_u32(vget_low_u32(by), vget_high_u32(by));
}

static inline void simd_push4(struct set* table, unsigned shift, const uint32_t* hash,
	uint32_t pos, uint16_t* off)
{
	uint32x2_t a = push(&table[hash[0] >> shift], (hash[0] << 15) + pos);
	uint32x2_t b = push(&table[hash[1] >> shift], (hash[1] << 15) + pos + 1);
	uint32x2_t c = push(&table[hash[2] >> shift], (hash[2] << 15) + pos + 2);
	uint32x2_t d = push(&table[hash[3] >> shift], (hash[3] << 15) + pos + 3);
	uint32x4_t least = vcombine_u32(vpmin_u32(a, b), vpmin_u32(c, d));
	vst1_u16(off, vqmovn_u32(vsubq_u32(least, vdupq_n_u32(1))));
}

static inline unsigned simd_merge8(const uint16_t* prev, const uint16_t* more, uint16_t* row)
{
	static const uint8_t bit[8] = { 1, 2, 4, 8, 16, 32, 64, 128 };
	uint16x8_t a = vld1q_u16(prev), b = vld1q_u16(prev + 1);
	uint16x8_t off = vbslq_u16(vceqq_u16(a, b), a, vld1q_u16(more));
	uint16x8_t far = vmaxq_u16(a, b);
	vst1q_u16(row, off);
	uint16x8_t differs = vbicq_u16(vcltq_u16(far, vdupq_n_u16(WINDOW)), vceqq_u16(off, far));
	uint8x8_t sum = vand_u8(vmovn_u16(differs), vld1_u8(bit));
	sum = vpadd_u8(sum, sum);
	sum = vpadd_u8(sum, sum);
	return vget_lane_u8(vpadd_u8(sum, sum), 0);
}

/* As distance_symbol(). */
static inline uint8x8_t symbols8(const uint16_t* off)
{
	uint16x8_t x = vld1q_u16(off);
	uint16x8_t zeros = vclzq_u16(vorrq_u16(x, vdupq_n_u16(2)));
	uint16x8_t extra = vsubq_u16(vdupq_n_u16(14), zeros);
	uint16x8_t top = vshlq_u16(x, vnegq_s16(vreinterpretq_s16_u16(extra)));
	return vmovn_u16(vaddq_u16(vaddq_u16(extra, extra), top));
}

static inline void simd_symbols16(struct passes* p, unsigned at)
{
	uint8x16_t x[16];
	for (unsigned j = 0; j <= SHORTS; ++j) {
		const uint16_t* off = (j < SHORTS ? offsets(p, j) : p->offset) + at;
		x[j] = vcombine_u8(symbols8(off), symbols8(off + 8));
	}
	x[15] = vdupq_n_u8(0);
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
	for (unsigned j = 0; j < 16; ++j)
		vst1q_u8(p->symbols[at + j], x[j]);
}

#define LOOKUP simd_lookup
#define FILL_ROWS simd_fill_rows
#endif

#if defined(ZMASH_X86) || defined(ZMASH_NEON)
#define HASH16 simd_hash16
#define PUSH4 simd_push4
#define MERGE8 simd_merge8
#define SYMBOLS16 simd_symbols16
#include "rows.h"
#endif

/* Extend the next position's match backwards when possible. Otherwise
 * follow at most 32 links through the 16-byte matches. */
static void long_matches(struct passes* p, size_t from, unsigned size)
{
	const uint8_t* data = p->queue.input + from;
	unsigned len = 0, distance = 0;
	for (unsigned i = size; i-- > 0; ) {
		unsigned first = p->chain[WINDOW + i] + 1;
		unsigned back = from ? WINDOW : i;
		p->length[i] = 0;
		if (first > back && !len)
			continue;
		unsigned most = min_unsigned(size - i, MAX_MATCH);
		len = min_unsigned(len + 1, most);
		int fresh = len == 1 || distance > back || data[i] != (data + i)[-(int)distance];
		unsigned tries = len == most && first != distance;
		if (fresh) {
			len = 0;
			tries = 32;
		}
		for (unsigned d = first; tries && d <= back; --tries) {
			unsigned equal = 0;
			const uint8_t* match = data + i - d;
			while (equal < most && data[i + equal] == match[equal])
				++equal;
			if (equal + !fresh > len) {
				distance = d;
				len = equal;
			}
			d += p->chain[WINDOW + i - d] + 1;
		}
		p->length[i] = len;
		p->offset[i] = distance - 1;
	}
}

/* ways.rs. The high twelve bits hold the price. The low nibble breaks
 * ties in favor of longer short matches, then long matches, then literals. */
static void set_prices(struct passes* p, const uint32_t* counts, int fixed)
{
	const struct encoder* e = &p->queue.enc;
	struct prices9* prices = &p->prices;
	uint8_t* price = prices->symbol;
	unsigned total;
	zmash_lengths(counts, OFFSETS, price, &total);
	zmash_lengths(counts + OFFSETS, 32, price + OFFSETS, &total);
	for (unsigned i = LENGTHS; i < SYMBOLS; ++i)
		price[i] = min_unsigned(price[i], 11) + (i >= SYMBOLS - 2 ? 240 : e->extra[i]);
	if (fixed)
		for (unsigned i = 0; i < SYMBOLS - 2; ++i)
			price[i] = e->fixed[i] + e->extra[i];
	unsigned least = 1;
	for (unsigned i = 0; i < 256; ++i) {
		prices->length[i] = price[LENGTHS + e->slot[i]];
		if (price[i] < least)
			price[i] = least;
		if (price[i] == 1)
			least = 2;
	}
	for (unsigned j = 0; j < 16; ++j)
		prices->short_cost[j] = j < SHORTS ? 16 * prices->length[j] - 2 - j : 1 << 14;
}

#if !defined(ZMASH_NEON)
#define FIND_PATH scalar_path
#include "ways.h"
#endif
#if defined(ZMASH_X86)
#define FIND_PATH __attribute__((target("sse4.1"))) simd_path
#define WAYS_SSE41
#include "ways.h"
#elif defined(ZMASH_NEON)
#define FIND_PATH simd_path
#define WAYS_NEON
#include "ways.h"
#endif

/* A hash collision can look like a short match. Check the bytes before
 * recording the match or learning its symbols for the next group. */
static unsigned walk(struct passes* p, size_t from, unsigned start, unsigned end,
	unsigned weight, int last)
{
	unsigned at = start, count = 0;
	for (unsigned i = 0; i < SYMBOLS; ++i)
		p->counts[i] -= p->counts[i] >> 3;
	while (at < end) {
		size_t pos = from + at;
		const uint8_t* data = p->queue.input + pos;
		unsigned len = p->steps[at % GROUP];
		if (len >= MIN_MATCH && len <= p->queue.size - pos) {
			unsigned off = len > LONGEST ? p->offset[at] : offsets(p, len - MIN_MATCH)[at];
			unsigned d = off + 1;
			if (d <= WINDOW && d <= pos && !memcmp(data, data - d, len)) {
				p->counts[LENGTHS + p->queue.enc.slot[len - MIN_MATCH]] += weight;
				p->counts[OFFSETS + distance_symbol(d)] += weight;
				p->spans[count++] = (struct span){ at - start, at - start + len, d };
				at += len;
				continue;
			}
		}
		p->counts[*data] += weight;
		++at;
	}
	if (last)
		zmash_add_group(&p->queue, p->spans, count, at - start);
	return at;
}

static void compress_passes(struct passes* p, unsigned bits, const uint8_t* sizes)
{
	struct queue* q = &p->queue;
	void (*lookup)(struct passes*, size_t, unsigned, unsigned, const uint8_t*);
	void (*fill_rows)(struct passes*, size_t, unsigned, const uint8_t*);
	void (*find)(struct passes*, const uint8_t*, unsigned, unsigned);
#if !defined(ZMASH_NEON)
	lookup = scalar_lookup;
	fill_rows = scalar_fill_rows;
	find = scalar_path;
#endif
#if defined(ZMASH_X86)
	if (__builtin_cpu_supports("sse4.1"))
#endif
#if defined(ZMASH_X86) || defined(ZMASH_NEON)
	{
		lookup = simd_lookup;
		fill_rows = simd_fill_rows;
		find = simd_path;
	}
#endif
	for (unsigned i = 0; i < SYMBOLS; ++i)
		p->counts[i] = i < 256 ? 1 : 40;
	for (size_t i = 0; i < q->size && i < 1024; ++i)
		p->counts[q->input[i]] = ONE;

	for (size_t from = 0; from < q->size && !q->enc.out.full; ) {
		unsigned size = q->size - from < REGION ? q->size - from : REGION;
		lookup(p, from, size, bits, sizes);
		long_matches(p, from, size);
		fill_rows(p, from, size, sizes);
		for (unsigned i = 0; i <= size; ++i)
			p->costs[i] = LITERAL;
		for (unsigned i = 1; i <= MAX_MATCH; ++i)
			p->costs[size + i] = FAR;

		/* Sample groups backwards. Save the upcoming symbol frequencies
		 * so the forward pass can combine them with the preceding ones. */
		unsigned groups = (size + GROUP - 1) / GROUP;
		unsigned less = bits > 5 ? bits - 4 : 1;
		for (unsigned g = groups; g-- > 0; ) {
			unsigned start = g * GROUP, end = min_unsigned(size, start + (GROUP >> less));
			set_prices(p, p->counts, end < 128);
			find(p, q->input + from, start, end);
			walk(p, from, start, end, ONE << (less / 2), 0);
			memcpy(p->behind[g], p->counts, sizeof(Counts));
		}
		unsigned at = 0;
		for (unsigned g = 0; at < size && !q->enc.out.full; ++g) {
			unsigned start = g * GROUP, end = min_unsigned(size, start + GROUP);
			for (unsigned i = 0; i < SYMBOLS; ++i)
				p->behind[g][i] += p->counts[i];
			set_prices(p, p->behind[g], end < 128);
			find(p, q->input + from, start, end);
			at = walk(p, from, at, end, ONE, 1);
		}
		from += size;
		if (from < q->size)
			memcpy(p->chain, p->chain + REGION, WINDOW * sizeof(*p->chain));
	}
}

enum zmash_result zmash9_deflate(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size)
{
	if (*size < 2)
		return ZMASH_NO_SPACE;
	if (!len) {
		output[0] = 3;
		output[1] = 0;
		*size = 2;
		return ZMASH_OK;
	}
	unsigned bits = len > 65536 ? 7 : log2_floor((unsigned)(len - (len >> 16)) | 512) - 9;
	const uint8_t* sizes = bits < 5 ? few : many;
	unsigned sets = 0;
	for (unsigned i = 0; i < LONGEST; ++i)
		if (sizes[i])
			sets += 32U << (bits + sizes[i]);
	struct passes* p = calloc(1, sizeof(*p) + sets * sizeof(struct set));
	if (!p)
		return ZMASH_NO_MEMORY;
	struct queue* q = &p->queue;
	q->input = input;
	q->size = len;
	q->price = 300;
	q->list = p->list;
	q->enc.out.data = output;
	q->enc.out.capacity = *size;
	zmash_init_tables(&q->enc);
	compress_passes(p, bits, sizes);
	zmash_align_byte(&q->enc.out);
	enum zmash_result result = q->enc.out.full ? ZMASH_NO_SPACE : ZMASH_OK;
	if (result == ZMASH_OK)
		*size = q->enc.out.size;
	free(p);
	return result;
}
