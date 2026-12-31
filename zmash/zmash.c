/*
 * zmash level 10, translated from Rust for AdvanceCOMP.
 * Copyright (c) 2026 Parker Loflin. MIT license, see COPYING.
 */
#include "zmash.h"
#include "../libdeflate/libdeflate.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* As in scroll.cc, DOS cannot be assumed to save the SSE registers. */
#if !defined(ZMASH_NO_SIMD)
#if (defined(__i386__) || defined(__x86_64__)) && !defined(__DJGPP__) \
	&& (defined(__clang__) || __GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 9))
#define ZMASH_X86 1
#include <smmintrin.h>
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#define ZMASH_NEON 1
#include <arm_neon.h>
#endif
#endif

enum {
	WINDOW = 32768, MIN_MATCH = 3, MAX_MATCH = 258,
	EOB = 256, LENGTHS = 257, OFFSETS = 288, SYMBOLS = 320,
	REGION = 1 << 20, OPTIONS = 8 * REGION, BLOCKS = 2048,
	WAYS = 4, PASSES = 6, PLACES = 512, LEVELS = 6,
	SYMBOL = 9, COST = 14, LITERAL = 30
};

typedef uint32_t Counts[SYMBOLS];
typedef uint32_t Row[WAYS];

struct match {
	uint32_t start;
	uint16_t length, distance;
};

struct header {
	unsigned litlens, offsets, precodes, count;
	uint8_t lens[19];
	struct {
		uint8_t symbol, extra;
	} tokens[SYMBOLS];
};

struct writer {
	uint8_t* data;
	size_t size, capacity;
	uint32_t bits;
	unsigned pending;
	int full;
};

struct best {
	void (*find_paths)(struct best*, const uint8_t*, unsigned, unsigned, int);
	struct writer out;
	size_t written; /* Input preceding this position has been emitted. */
	uint8_t fixed[SYMBOLS], extra[SYMBOLS], slot[256];
	uint8_t lens[SYMBOLS];
	struct header header;
	uint64_t rows[SYMBOLS - 4 + 1][17];
	Counts model, known;
	unsigned known_tries;
	uint64_t dynamic_size, fixed_size;

	unsigned count;
	uint32_t ends[BLOCKS];
	Counts counts[BLOCKS];

	uint32_t roots[65536], links[2 * WINDOW][2];
	Row heads, prices[SYMBOLS + 256], least[PLACES][LEVELS];
	unsigned first;
	uint32_t option_end[REGION + 1];
	uint32_t options[OPTIONS];
	uint16_t steps[REGION][WAYS];
	struct match matches[REGION / MIN_MATCH];
};

static unsigned min_unsigned(unsigned a, unsigned b)
{
	return a < b ? a : b;
}

/* x is nonzero. */
static unsigned log2_floor(uint32_t x)
{
#if defined(__GNUC__) && __GNUC__ >= 4
	return 31 - __builtin_clz(x);
#else
	unsigned n = 0;
	while (x >>= 1)
		++n;
	return n;
#endif
}

static void init_tables(struct best* b)
{
	unsigned i;
	for (i = 0; i < OFFSETS; ++i)
		b->fixed[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
	for (i = 0; i < 255; ++i) {
		unsigned extra = log2_floor(i | 4) - 2;
		unsigned symbol = LENGTHS + 4 * extra + (i >> extra);
		b->slot[i] = symbol - LENGTHS;
		b->extra[symbol] = extra;
	}
	b->slot[255] = 28;
	for (i = 0; i < 32; ++i) {
		b->fixed[OFFSETS + i] = 5;
		/* The two reserved symbols also occur in the initial models.
		 * Upstream stores the bit count in the low six bits. */
		b->extra[OFFSETS + i] = i < 2 ? 0 : i < 30 ? i / 2 - 1 : 240 & 63;
	}
}

/* codes.rs, without smoothing. Each used symbol has a separate run.
 * Group the shares of code space by the top three fractional bits.
 * Shorten the most profitable codes first, breaking ties in reverse
 * symbol order, until the whole code space has been allocated. */
static unsigned make_code(const uint32_t* counts, unsigned n, unsigned limit, uint8_t* lens)
{
	unsigned latest[8] = { 0 }, needs[8] = { 0 };
	uint16_t before[OFFSETS];
	uint32_t total = 0;
	unsigned used = 0, end = 0, shift = 0, space = 0, i;

	memset(lens, 0, n);
	for (i = 0; i < n; ++i) {
		total += counts[i];
		if (counts[i]) {
			++used;
			end = i + 1;
		}
	}
	if (n <= 32 && used < 2) {
		/* Some decoders require at least two codes. */
		if (end < 2)
			end = 2;
		lens[end - 2] = lens[end - 1] = 1;
		return end;
	}
	if (total > (1U << limit)) {
		unsigned reserve = n <= 32 ? used : n;
		do {
			++shift;
		} while (((total - 1) >> shift) + 1 + reserve > (1U << limit));
	}
	for (i = 0; i < end; ++i) {
		if (counts[i]) {
			uint32_t share = counts[i] >> shift;
			unsigned power = log2_floor(share | 1);
			unsigned step = ((counts[i] * 8) >> (power + shift)) & 7;
			if (!share)
				step = 0;
			lens[i] = power;
			needs[step] += 1U << power;
			space += 1U << power;
			before[i] = latest[step];
			latest[step] = i + 1;
		}
	}
	unsigned longest = space > 1 ? log2_floor(space - 1) + 1 : 0;
	unsigned left = (1U << longest) - space;
	for (i = 0; i < end; ++i) {
		if (counts[i])
			lens[i] = longest - lens[i];
	}
	/* A further round can shorten a code again if the larger shares
	 * didn't fit. Doubling a share doubles its price next round. */
	while (left) {
		for (unsigned j = 8; j && left; --j) {
			unsigned step = j - 1;
			if (!needs[step])
				continue;
			for (unsigned k = latest[step]; k && left; k = before[k - 1]) {
				unsigned share = 1U << (longest - lens[k - 1]);
				if (share <= left) {
					left -= share;
					--lens[k - 1];
				}
			}
		}
	}
	return end;
}

static const uint8_t order[19] = {
	16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static void token(struct header* h, uint32_t* counts, unsigned symbol, unsigned extra)
{
	++counts[symbol];
	h->tokens[h->count].symbol = symbol;
	h->tokens[h->count++].extra = extra;
}

/* Run-length encode the two alphabets separately, avoiding a remainder
 * of two when the run could end with a repeat of three instead. */
static void encode_lengths(struct header* h, uint32_t* counts, const uint8_t* lens, unsigned n)
{
	unsigned i = 0;
	while (i < n) {
		unsigned start = i, len = lens[i++];
		while (i < n && lens[i] == len)
			++i;
		unsigned left = i - start;
		if (len) {
			token(h, counts, len, 0);
			--left;
		}
		while (left >= 3) {
			unsigned symbol = len ? 16 : left > 10 ? 18 : 17;
			unsigned most = len ? 6 : left > 10 ? 138 : 10;
			unsigned take = min_unsigned(left, most) - (left == most + 2);
			token(h, counts, symbol, take - (symbol == 18 ? 11 : 3));
			left -= take;
		}
		for (unsigned j = 0; j < left; ++j)
			token(h, counts, len, 0);
	}
}

static uint64_t make_header(struct best* b, const uint32_t* model)
{
	struct header* h = &b->header;
	uint32_t counts[19] = { 0 };
	h->litlens = make_code(model, OFFSETS, 14, b->lens);
	h->offsets = make_code(model + OFFSETS, 32, 15, b->lens + OFFSETS);
	h->count = 0;
	encode_lengths(h, counts, b->lens, h->litlens);
	encode_lengths(h, counts, b->lens + OFFSETS, h->offsets);
	make_code(counts, 19, 7, h->lens);
	h->precodes = 19;
	while (h->precodes > 4 && !h->lens[order[h->precodes - 1]])
		--h->precodes;
	unsigned bits = 14 + 3 * h->precodes + 2 * counts[16] + 3 * counts[17] + 7 * counts[18];
	for (unsigned i = 0; i < 19; ++i)
		bits += counts[i] * h->lens[i];
	return bits;
}

static uint64_t size_with(const struct best* b, const uint32_t* counts, const uint8_t* lens)
{
	uint64_t size = 0;
	for (unsigned i = 0; i < SYMBOLS; ++i)
		size += (uint64_t)counts[i] * (lens[i] + b->extra[i]);
	return size;
}

/* best/lens.rs. Costs are in sixteenths of a bit. The low five bits
 * record the length and whether it changed, for the backwards walk.
 * Skip the two reserved symbols at the end of each alphabet. */
static void find_lengths(struct best* b, const uint32_t* counts, uint32_t* model,
	const uint64_t prices[2])
{
	enum { UNIT = 16 << 5, CHANGE = 16, LENS = SYMBOLS - 4 };
	/* The cost of changing length and the price of code space are
	 * shared by all symbols of an alphabet. */
	uint64_t change_cost[16], share[2][16];
	for (unsigned len = 0; len < 16; ++len) {
		unsigned bits = b->header.lens[len];
		change_cost[len] = (bits ? bits : 8) * UNIT + CHANGE;
		for (unsigned k = 0; k < 2; ++k)
			share[k][len] = len ? ((prices[k] >> (len - 1)) << 5) + len : 0;
	}
	for (unsigned i = 0; i < LENS; ++i) {
		unsigned s = i < OFFSETS - 2 ? i : i + 2;
		const uint64_t* cost = share[s >= OFFSETS];
		uint64_t count = (uint64_t)counts[s] * UNIT;
		uint64_t* row = b->rows[i];
		uint64_t* next = b->rows[i + 1];
		uint64_t least = row[16] >> 5 << 5;
		/* Zero length rules out any symbol in use. */
		uint64_t same_zero = (row[0] >> 5 << 5) + (3 << 5);
		uint64_t change_zero = least + change_cost[0];
		next[0] = (same_zero < change_zero ? same_zero : change_zero) + (count << 20);
		uint64_t best = next[0];
#if defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 15
#endif
		for (unsigned len = 1; len < 16; ++len) {
			uint64_t same = (row[len] >> 5 << 5) + (12 << 5);
			uint64_t change = least + change_cost[len];
			next[len] = (same < change ? same : change) + count * len + cost[len];
			if (next[len] < best)
				best = next[len];
		}
		next[16] = best;
	}
	uint64_t last = b->rows[LENS][16];
	for (unsigned i = LENS; i-- > 0; ) {
		unsigned s = i < OFFSETS - 2 ? i : i + 2;
		unsigned len = last & 15;
		model[s] = len ? 1U << (15 - len) : counts[s] != 0;
		last = b->rows[i][last & CHANGE ? 16 : len];
	}
}

static void improve(struct best* b, unsigned block, unsigned tries)
{
	const uint32_t* counts = b->counts[block];
	unsigned way = block % WAYS;
	if (tries != b->known_tries || memcmp(b->known, counts, sizeof(Counts))) {
		Counts model;
		uint64_t prices[2] = { 192 << 15, 192 << 15 };
		memcpy(model, counts, sizeof(model));
		memcpy(b->known, counts, sizeof(model));
		b->known_tries = tries;
		b->fixed_size = size_with(b, counts, b->fixed);
		b->dynamic_size = UINT64_MAX;
		for (unsigned left = tries; left; --left) {
			uint64_t size = make_header(b, model);
			size += size_with(b, counts, b->lens);
			if (size < b->dynamic_size) {
				b->dynamic_size = size;
				memcpy(b->model, model, sizeof(model));
			}
			if (left == 1 || size - size / 8 > b->fixed_size)
				break;
			/* Increase the price if the shares exceeded the code space. */
			uint32_t sum[2] = { 0, 0 };
			for (unsigned i = 0; i < SYMBOLS; ++i)
				sum[i >= OFFSETS] += model[i];
			for (unsigned i = 0; i < 2; ++i)
				prices[i] = prices[i] * sum[i] >> 15;
			find_lengths(b, counts, model, prices);
		}
	}

	int dynamic = b->dynamic_size < b->fixed_size;
	unsigned head = dynamic ? make_header(b, b->model) : 0;
	b->heads[way] = ((head + 3) << COST) | (way << SYMBOL);
	for (unsigned s = 0; s < SYMBOLS; ++s) {
		unsigned step = s < EOB ? LITERAL : s < OFFSETS ? 0 : s - OFFSETS;
		unsigned bits = b->fixed[s];
		if (dynamic)
			bits = b->model[s] ? b->lens[s] : bits + 4;
		b->prices[s][way] = ((bits + b->extra[s]) << COST) | (step << SYMBOL);
	}
	for (unsigned i = 0; i < 256; ++i)
		b->prices[SYMBOLS + i][way] = b->prices[LENGTHS + b->slot[i]][way];
}

/* Compare whole words without requiring aligned input. Only count
 * zero bits when the XOR is nonzero and the byte order is known. */
static inline unsigned match_length(const uint8_t* p, const uint8_t* q, unsigned most)
{
	unsigned len = 0;
	while (len + 8 <= most) {
		uint64_t a, b;
		memcpy(&a, p + len, sizeof(a));
		memcpy(&b, q + len, sizeof(b));
		if (a != b) {
#if defined(__GNUC__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
			return len + __builtin_ctzll(a ^ b) / 8;
#elif defined(__GNUC__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
			return len + __builtin_clzll(a ^ b) / 8;
#else
			break;
#endif
		}
		len += 8;
	}
	while (len < most && p[len] == q[len])
		++len;
	return len;
}

/* best/trees.rs. Split the tree for a three-byte hash around the new
 * root. Keep the longest useful match for each distance symbol. */
static unsigned search_position(struct best* b, const uint8_t* input, size_t at,
	unsigned most, unsigned count)
{
	const uint8_t* p = input + at;
	uint32_t hash = (p[0] | p[1] << 8 | p[2] << 16) * UINT32_C(0x3779b100) >> 16;
	uint32_t position = (uint32_t)at + WINDOW;
	uint32_t next = b->roots[hash];
	uint32_t* root = b->links[position % (2 * WINDOW)];
	uint32_t* open[2] = { &root[0], &root[1] };
	uint32_t links[2] = { 0, 0 };
	uint32_t matches[30], found = 0;
	unsigned longest = MIN_MATCH, last = 0;

	b->roots[hash] = position;
	for (unsigned depth = 0; depth < 300; ++depth) {
		uint32_t distance = position - next;
		if (distance <= last || distance > WINDOW || distance > at)
			break;
		last = distance;
		const uint8_t* q = p - distance;
		unsigned len = match_length(p, q, most);
		if (len >= longest) {
			unsigned offset = distance - 1;
			unsigned extra = log2_floor(offset | 2) - 1;
			unsigned symbol = 2 * extra + (offset >> extra);
			longest = len;
			matches[symbol] = (len << 20) | (symbol << 15) | offset;
			found |= 1U << symbol;
		}
		uint32_t* below = b->links[next % (2 * WINDOW)];
		if (len == most) {
			links[0] = below[0];
			links[1] = below[1];
			break;
		}
		unsigned side = q[len] > p[len];
		*open[side] = next;
		open[side] = &below[side ^ 1];
		next = *open[side];
	}
	*open[0] = links[0];
	*open[1] = links[1];

	/* Each option represents a power of two consecutive lengths with
	 * the same price. Store the first length minus three, log2 of the
	 * range, the distance symbol and the distance minus one. */
	unsigned low = (longest - MIN_MATCH) * (longest - MIN_MATCH) >> 8;
	while (found) {
		unsigned symbol = log2_floor(found & (0U - found));
		uint32_t m = matches[symbol];
		unsigned len = (m >> 20) - MIN_MATCH;
		unsigned after = len + 1;
		found &= found - 1;
		for (;;) {
			unsigned extra = b->extra[LENGTHS + b->slot[len]];
			unsigned first = len >> extra << extra;
			unsigned level = log2_floor(len + 1 - first);
			b->options[count++] = ((len + 1 - (1U << level)) << 23)
				| (level << 20) | (m & 0xfffff);
			if (first <= low)
				break;
			len = first - 1;
		}
		low = after;
	}
	return count;
}

static unsigned search(struct best* b, const uint8_t* input, size_t size, size_t from)
{
	unsigned count = 0, len = 0;
	/* Reinsert the two positions preceding a new region, as in zmash. */
	for (size_t at = from > 2 ? from - 2 : 0; at < size; ++at) {
		if (len == REGION || count + MAX_MATCH - 1 >= OPTIONS)
			break;
		size_t rest = size - at;
		if (at >= from)
			b->option_end[len++] = count;
		if (rest >= MIN_MATCH)
			count = search_position(b, input, at, rest > MAX_MATCH ? MAX_MATCH : rest, count);
	}
	b->option_end[len] = count;
	/* In the original circular array the final entry also precedes
	 * position zero. A full region has no options at that position. */
	if (len == REGION)
		b->option_end[0] = b->option_end[1];
	return len;
}

/* best/way.rs. Costs wrap modulo 2^32. Only differences between
 * nearby costs matter. The low 14 bits select a step on ties. */
#if !defined(ZMASH_NEON) && !(defined(ZMASH_X86) && defined(__SSE2__))
static inline uint32_t less(uint32_t a, uint32_t b)
{
	return (a - b) >> 31 ? a : b;
}

static void find_paths_scalar(struct best* b, const uint8_t* bytes,
	unsigned from, unsigned end, int blocks)
{
	const uint32_t mask = UINT32_MAX << COST;
	for (unsigned at = end; at-- > from; ) {
		unsigned name = at % PLACES;
		Row shorter, cost, heads;
		for (unsigned k = 0; k < WAYS; ++k)
			cost[k] = shorter[k] = b->least[min_unsigned(at + MIN_MATCH, end) % PLACES][0][k]
				+ (1U << 30);
		for (unsigned i = b->option_end[at]; i < b->option_end[at + 1]; ++i) {
			uint32_t option = b->options[i];
			unsigned length = option >> 23;
			unsigned offset = (option >> 15) & 31;
			unsigned place = (at + MIN_MATCH + length) % PLACES;
			unsigned level = (option >> 20) & 7;
			for (unsigned k = 0; k < WAYS; ++k) {
				uint32_t price = b->least[place][level][k] + b->prices[SYMBOLS + length][k];
				shorter[k] = less(shorter[k], price);
				cost[k] = less(cost[k], shorter[k] + b->prices[OFFSETS + offset][k]);
			}
		}
		for (unsigned k = 0; k < WAYS; ++k) {
			uint32_t literal = b->least[(at + 1) % PLACES][0][k] + b->prices[bytes[at]][k];
			cost[k] = less(cost[k], literal);
			heads[k] = (cost[k] & mask) + b->heads[k];
		}
		uint32_t next = less(less(heads[0], heads[1]), less(heads[2], heads[3])) + name;
		b->first = (next >> SYMBOL) % WAYS;
		for (unsigned k = 0; k < WAYS; ++k) {
			if (blocks)
				cost[k] = less(cost[k], next);
			b->steps[at][k] = cost[k] & ~mask;
			cost[k] = (cost[k] & mask) | name;
		}
		/* Sliding minima over 1, 2, 4, 8, 16 and 32 positions. */
		for (unsigned i = 0; i < LEVELS; ++i) {
			for (unsigned k = 0; k < WAYS; ++k) {
				b->least[name][i][k] = cost[k];
				if (i + 1 < LEVELS)
					cost[k] = less(cost[k], b->least[(at + (1U << i)) % PLACES][i][k]);
			}
		}
	}
}
#endif

/* For vectors, less(a,b) = a - max_signed(a-b,0). Both subtractions
 * wrap. Taking the signed or unsigned minimum of a and b directly
 * would give the wrong answer across a wrap. */
#if defined(ZMASH_X86)
typedef __m128i Vec;
#define SPLAT _mm_set1_epi32
#define ADD _mm_add_epi32
#define AND _mm_and_si128
#define OR _mm_or_si128
#define SWAP_LANES(x) _mm_shuffle_epi32(x, _MM_SHUFFLE(2, 3, 0, 1))
#define SWAP_PAIRS(x) _mm_shuffle_epi32(x, _MM_SHUFFLE(1, 0, 3, 2))
#define FIRST(x) ((uint32_t)_mm_cvtsi128_si32(x))

/* Rows need only be aligned to uint32_t, including on 32-bit hosts. */
static inline __attribute__((target("sse2"))) Vec load_row(const Row row)
{
	Vec v;
	memcpy(&v, row, sizeof(v));
	return v;
}

static inline __attribute__((target("sse2"))) void store_row(Row row, Vec v)
{
	memcpy(row, &v, sizeof(v));
}

static inline __attribute__((target("sse2"))) void save_steps(uint16_t* steps, Vec v)
{
	/* A step has only 14 bits, so signed packing never saturates. */
	Vec packed = _mm_packs_epi32(v, v);
	memcpy(steps, &packed, WAYS * sizeof(*steps));
}

static inline __attribute__((target("sse2"))) Vec less_sse2(Vec a, Vec b)
{
	Vec diff = _mm_sub_epi32(a, b);
	return _mm_sub_epi32(a, _mm_andnot_si128(_mm_srai_epi32(diff, 31), diff));
}

static inline __attribute__((target("sse4.1"))) Vec less_sse41(Vec a, Vec b)
{
	Vec diff = _mm_sub_epi32(a, b);
	return _mm_sub_epi32(a, _mm_max_epi32(diff, _mm_setzero_si128()));
}

#define PATHS __attribute__((target("sse2"))) find_paths_sse2
#define LESS less_sse2
#include "paths.h"

#define PATHS __attribute__((target("sse4.1"))) find_paths_sse41
#define LESS less_sse41
#include "paths.h"

#elif defined(ZMASH_NEON)
typedef uint32x4_t Vec;
#define SPLAT vdupq_n_u32
#define ADD vaddq_u32
#define AND vandq_u32
#define OR vorrq_u32
#define SWAP_LANES vrev64q_u32
#define SWAP_PAIRS(x) vextq_u32(x, x, 2)
#define FIRST(x) vgetq_lane_u32(x, 0)
#define load_row vld1q_u32
#define store_row vst1q_u32

static inline void save_steps(uint16_t* steps, Vec v)
{
	vst1_u16(steps, vmovn_u32(v));
}

static inline Vec less_neon(Vec a, Vec b)
{
	int32x4_t diff = vreinterpretq_s32_u32(vsubq_u32(a, b));
	return vsubq_u32(a, vreinterpretq_u32_s32(vmaxq_s32(diff, vdupq_n_s32(0))));
}

#define PATHS find_paths_neon
#define LESS less_neon
#include "paths.h"
#undef load_row
#undef store_row
#endif

#undef SPLAT
#undef ADD
#undef AND
#undef OR
#undef SWAP_LANES
#undef SWAP_PAIRS
#undef FIRST

/* Choose once per input, without a shared mutable dispatch table. */
static void select_paths(struct best* b)
{
#if defined(ZMASH_X86)
	if (__builtin_cpu_supports("sse4.1"))
		b->find_paths = find_paths_sse41;
#if defined(__SSE2__)
	else
		b->find_paths = find_paths_sse2;
#else
	else if (__builtin_cpu_supports("sse2"))
		b->find_paths = find_paths_sse2;
	else
		b->find_paths = find_paths_scalar;
#endif
#elif defined(ZMASH_NEON)
	b->find_paths = find_paths_neon;
#else
	b->find_paths = find_paths_scalar;
#endif
}

/* Follow one path to the next change of prices or the block limit. */
static unsigned walk(struct best* b, const uint8_t* bytes, unsigned at, unsigned end,
	unsigned* way, unsigned* matches, uint32_t* counts)
{
	while (at < end) {
		unsigned step = b->steps[at][*way % WAYS];
		unsigned len = (step - at) % PLACES;
		unsigned symbol = step >> SYMBOL;
		if (len == 0) {
			*way = symbol;
			break;
		}
		if (len == 1) {
			++counts[bytes[at]];
		} else {
			unsigned option = b->option_end[at + 1];
			while (((b->options[--option] >> 15) & 31) != symbol)
				;
			struct match* m = &b->matches[(*matches)++];
			m->start = at;
			m->length = len;
			m->distance = (b->options[option] & (WINDOW - 1)) + 1;
			++counts[OFFSETS + symbol];
			++counts[LENGTHS + b->slot[len - MIN_MATCH]];
		}
		at += len;
	}
	return at;
}

/* Bit writer. A call adds at most 16 bits, least significant bit first. */
static void put(struct writer* w, uint32_t bits, unsigned n)
{
	w->bits |= bits << w->pending;
	w->pending += n;
	while (w->pending >= 8) {
		if (w->size == w->capacity)
			w->full = 1;
		else
			w->data[w->size++] = w->bits & 255;
		w->bits >>= 8;
		w->pending -= 8;
	}
}

static void align_byte(struct writer* w)
{
	if (w->pending)
		put(w, 0, 8 - w->pending);
}

/* Generate canonical codes only when writing a block. */
static void words(const uint8_t* lens, unsigned n, uint16_t* codes)
{
	unsigned next[16] = { 0 };
	for (unsigned i = 0; i < n; ++i)
		++next[lens[i]];
	unsigned code = 0;
	for (unsigned i = 1; i < 16; ++i) {
		unsigned count = next[i];
		next[i] = code;
		code = (code + count) << 1;
	}
	for (unsigned i = 0; i < n; ++i) {
		unsigned bits = next[lens[i]]++;
		unsigned reversed = 0;
		for (unsigned j = 0; j < lens[i]; ++j) {
			reversed = (reversed << 1) | (bits & 1);
			bits >>= 1;
		}
		codes[i] = reversed;
	}
}

static void write_header(struct writer* w, const struct header* h)
{
	uint16_t codes[19];
	words(h->lens, 19, codes);
	put(w, h->litlens - 257, 5);
	put(w, h->offsets - 1, 5);
	put(w, h->precodes - 4, 4);
	for (unsigned i = 0; i < h->precodes; ++i)
		put(w, h->lens[order[i]], 3);
	for (unsigned i = 0; i < h->count; ++i) {
		unsigned s = h->tokens[i].symbol;
		put(w, codes[s], h->lens[s]);
		if (s >= 16)
			put(w, h->tokens[i].extra, s == 16 ? 2 : s == 17 ? 3 : 7);
	}
}

static uint64_t stored_size(unsigned pending, uint64_t len, int last)
{
	if (!len && !last)
		return 0;
	uint64_t more = ((len + (len >> 16)) >> 16) + (len >> 32);
	return 35 + ((0U - pending - 3) & 7) + more * 40 + len * 8;
}

static void store(struct writer* w, const uint8_t* p, size_t len, int last)
{
	while (len) {
		unsigned n = len > 65535 ? 65535 : len;
		put(w, last && n == len, 3);
		align_byte(w);
		put(w, n, 16);
		put(w, n ^ 65535, 16);
		if (n > w->capacity - w->size) {
			w->full = 1;
			return;
		}
		memcpy(w->data + w->size, p, n);
		w->size += n;
		p += n;
		len -= n;
	}
}

/* block.rs, Stream::write_as. Leave incompressible data pending so
 * adjacent stored blocks share headers, even across region boundaries. */
static void write_block(struct best* b, const uint8_t* input, size_t size,
	size_t base, unsigned from, unsigned to, unsigned matches)
{
	struct writer* w = &b->out;
	size_t end = base + to;
	int last = end == size;
	int dynamic = b->dynamic_size < b->fixed_size;
	uint64_t start = (uint64_t)w->size * 8 + w->pending;
	uint64_t coded = start + stored_size(w->pending, base + from - b->written, 0)
		+ 3 + (dynamic ? b->dynamic_size : b->fixed_size);
	uint64_t stored = start + stored_size(w->pending, end - b->written, last);
	uint64_t limit = (uint64_t)end * 8 + (uint64_t)(end >> 16) * 40;
	if (coded >= stored || (!last && coded > limit)) {
		if (last)
			store(w, input + b->written, end - b->written, 1);
		return;
	}
	store(w, input + b->written, base + from - b->written, 0);
	b->written = end;
	put(w, last | (dynamic ? 4 : 2), 3);
	if (dynamic)
		write_header(w, &b->header);

	const uint8_t* lens = dynamic ? b->lens : b->fixed;
	uint16_t codes[SYMBOLS];
	words(lens, OFFSETS, codes);
	words(lens + OFFSETS, 32, codes + OFFSETS);
	unsigned at = from;
	for (unsigned i = 0; i <= matches; ++i) {
		unsigned next = i < matches ? b->matches[i].start : to;
		while (at < next) {
			unsigned s = input[base + at++];
			put(w, codes[s], lens[s]);
		}
		if (i == matches)
			break;
		const struct match* m = &b->matches[i];
		unsigned len = m->length - MIN_MATCH;
		unsigned offset = m->distance - 1;
		unsigned extra = log2_floor(offset | 2) - 1;
		unsigned l = LENGTHS + b->slot[len];
		unsigned d = OFFSETS + 2 * extra + (offset >> extra);
		put(w, codes[l], lens[l]);
		put(w, len & ((1U << b->extra[l]) - 1), b->extra[l]);
		put(w, codes[d], lens[d]);
		put(w, offset & ((1U << extra) - 1), extra);
		at += m->length;
	}
	put(w, codes[EOB], lens[EOB]);
}

/* best/mod.rs. Price four paths independently at first. Later passes
 * can start another block anywhere by paying its header cost. */
static void pass(struct best* b, const uint8_t* input, size_t size,
	size_t base, unsigned len, unsigned round)
{
	const uint8_t* bytes = input + base;
	unsigned alone = len <= 4096 ? 2 : 0;
	int first = round == 0 || round < alone;
	int last = round == PASSES;
	unsigned tries = 1U << min_unsigned(2 * round, alone ? 2 : 4);
	unsigned least = last ? 8 : len / BLOCKS + 32;

	/* A match may extend beyond a region, but must not be used there. */
	if (len > PLACES)
		memset(b->least, 0x3c, sizeof(b->least));
	for (unsigned k = 0; k < WAYS; ++k)
		b->least[len % PLACES][0][k] = len % PLACES;

	/* Walk backwards, keeping the models of neighboring blocks live. */
	for (unsigned i = b->count + WAYS / 2; i; --i) {
		if (i > WAYS / 2)
			improve(b, i - WAYS / 2, tries);
		if (i <= b->count)
			b->find_paths(b, bytes, b->ends[i - 1], b->ends[i], !first);
	}

	unsigned at = 0, way = b->first;
	b->count = 0;
	do {
		++b->count;
		unsigned to = at + (1U << (9 + 2 * round - 2 * alone));
		if (first) {
			way = b->count;
			unsigned parts = min_unsigned(len / 1024, 32);
			to = way * len / (parts < WAYS ? WAYS : parts);
			if (alone) {
				at = 0;
				to = len;
			}
		}
		unsigned from = at, matches = 0;
		uint32_t* counts = b->counts[b->count];
		memset(counts, 0, sizeof(Counts));
		counts[EOB] = 1;
		for (;;) {
			unsigned end = min_unsigned(to, len);
			at = walk(b, bytes, at, end, &way, &matches, counts);
			if (at >= end || at - from >= least)
				break;
			to = from + (last ? len : least);
		}
		b->ends[b->count] = at;
		if (last) {
			improve(b, b->count, 16);
			write_block(b, input, size, base, from, at, matches);
			b->count = 0;
			if (b->out.full)
				return;
		}
	} while (at < len || (first && b->count < WAYS));
}

static void region(struct best* b, const uint8_t* input, size_t size, size_t base, unsigned len)
{
	b->count = WAYS;
	for (unsigned way = 1; way <= WAYS; ++way) {
		uint32_t* counts = b->counts[way];
		unsigned some = (len >> (3 * way - 1)) + 1;
		b->ends[way] = len;
		for (unsigned i = 0; i < SYMBOLS; ++i)
			counts[i] = i > EOB ? some : 1;
		for (unsigned i = 0; i < len; ++i)
			++counts[input[base + i]];
	}
	for (unsigned round = 0; round <= PASSES; ++round)
		pass(b, input, size, base, len, round);
}

enum zmash_result zmash_deflate(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size)
{
	if (*size < 2)
		return ZMASH_NO_SPACE;
	if (len == 0) {
		output[0] = 3;
		output[1] = 0;
		*size = 2;
		return ZMASH_OK;
	}
	struct best* b = calloc(1, sizeof(*b));
	if (!b)
		return ZMASH_NO_MEMORY;
	b->out.data = output;
	b->out.capacity = *size;
	init_tables(b);
	select_paths(b);
	size_t base = 0;
	while (base < len && !b->out.full) {
		unsigned n = search(b, input, len, base);
		region(b, input, len, base, n);
		base += n;
	}
	align_byte(&b->out);
	enum zmash_result result = b->out.full ? ZMASH_NO_SPACE : ZMASH_OK;
	if (result == ZMASH_OK)
		*size = b->out.size;
	free(b);
	return result;
}

enum zmash_result zmash_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size)
{
	if (*size < 8)
		return ZMASH_NO_SPACE;
	size_t n = *size - 6;
	enum zmash_result result = zmash_deflate(input, len, output + 2, &n);
	if (result != ZMASH_OK)
		return result;

	output[0] = 0x78;
	output[1] = 0xda;
	uint32_t sum = libdeflate_adler32(1, input, len);
	for (unsigned i = 0; i < 4; ++i)
		output[n + 2 + i] = sum >> (24 - 8 * i);
	*size = n + 6;
	return ZMASH_OK;
}
