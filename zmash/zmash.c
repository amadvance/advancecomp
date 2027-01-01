/*
 * zmash level 10, translated from Rust for AdvanceCOMP.
 * Copyright (c) 2026 Parker Loflin. MIT license, see COPYING.
 */
#include "block.h"
#include <limits.h>
#include <zlib.h>

enum {
	REGION = 1 << 20, OPTIONS = 8 * REGION, BLOCKS = 2048,
	WAYS = 4, PASSES = 6, PLACES = 512, LEVELS = 6,
	SYMBOL = 9, COST = 14, LITERAL = 30,
	LENS = SYMBOLS - 4, UNIT = 16 << 5, CHANGE = 16
};

typedef uint32_t Row[WAYS];

struct best {
	void (*find_paths)(struct best*, const uint8_t*, unsigned, unsigned, int);
	void (*find_lengths)(struct best*, const uint32_t*, uint32_t*, const uint64_t*);
	struct encoder enc;
	uint8_t rows[LENS + 1][17];
	Counts model, known;
	unsigned known_tries;
	unsigned count;
	uint32_t ends[BLOCKS];
	Counts counts[BLOCKS];

	uint32_t roots[65536], links[2 * WINDOW][2];
	Row heads, prices[SYMBOLS + 256], least[PLACES][LEVELS];
	unsigned first;
	uint32_t option_end[REGION + 1];
	uint16_t steps[REGION][WAYS];
	struct match matches[REGION / MIN_MATCH];
	uint32_t options[];
};

static uint64_t make_header(struct best* b, const uint32_t* model)
{
	struct encoder* e = &b->enc;
	e->header.litlens = zmash_make_code(model, OFFSETS, 14, e->lens);
	e->header.offsets = zmash_make_code(model + OFFSETS, 32, 15, e->lens + OFFSETS);
	return zmash_header_size(e);
}

/* Skip the two reserved symbols at the end of each alphabet. */
static inline unsigned coded_symbol(unsigned i)
{
	return i < OFFSETS - 2 ? i : i + 2;
}

/* Walk backwards from the least total cost. The last entry of a row
 * is the best length of its symbol. */
static void choose_lengths(struct best* b, const uint32_t* counts, uint32_t* model)
{
	unsigned last = b->rows[LENS][16];
	for (unsigned i = LENS; i-- > 0; ) {
		unsigned s = coded_symbol(i);
		unsigned len = last & 15;
		model[s] = len ? 1U << (15 - len) : counts[s] != 0;
		last = b->rows[i][last & CHANGE ? 16 : len];
	}
}

/* best/lens.rs. Costs are in sixteenths of a bit. The low five bits
 * record the length and whether it changed, and are all that the
 * backwards walk needs. */
static void find_lengths_scalar(struct best* b, const uint32_t* counts, uint32_t* model,
	const uint64_t* prices)
{
	/* The cost of changing length and the price of code space are
	 * shared by all symbols of an alphabet. */
	uint64_t change_cost[16], share[2][16], total[16] = { 0 }, least = 0;
	for (unsigned len = 0; len < 16; ++len) {
		unsigned bits = b->enc.header.lens[len];
		change_cost[len] = (bits ? bits : 8) * UNIT + CHANGE;
		for (unsigned k = 0; k < 2; ++k)
			share[k][len] = len ? ((prices[k] >> (len - 1)) << 5) + len : 0;
	}
	for (unsigned i = 0; i < LENS; ++i) {
		unsigned s = coded_symbol(i);
		const uint64_t* cost = share[s >= OFFSETS];
		uint64_t count = counts[s];
		uint8_t* row = b->rows[i + 1];
		count *= UNIT;
		/* Zero length rules out any symbol in use. */
		uint64_t same_zero = (total[0] >> 5 << 5) + (3 << 5);
		uint64_t change_zero = least + change_cost[0];
		total[0] = (same_zero < change_zero ? same_zero : change_zero) + (count << 20);
		row[0] = total[0] & 31;
		uint64_t best = total[0];
#if defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 15
#endif
		for (unsigned len = 1; len < 16; ++len) {
			uint64_t same = (total[len] >> 5 << 5) + (12 << 5);
			uint64_t change = least + change_cost[len];
			total[len] = (same < change ? same : change) + count * len + cost[len];
			row[len] = total[len] & 31;
			if (total[len] < best)
				best = total[len];
		}
		row[16] = best & 31;
		least = best >> 5 << 5;
	}
	choose_lengths(b, counts, model);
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
		b->enc.fixed_size = zmash_size_with(&b->enc, counts, b->enc.fixed);
		b->enc.dynamic_size = UINT64_MAX;
		for (unsigned left = tries; left; --left) {
			uint64_t size = make_header(b, model);
			size += zmash_size_with(&b->enc, counts, b->enc.lens);
			if (size < b->enc.dynamic_size) {
				b->enc.dynamic_size = size;
				memcpy(b->model, model, sizeof(model));
			}
			if (left == 1 || size - size / 8 > b->enc.fixed_size)
				break;
			/* Increase the price if the shares exceeded the code space. */
			uint32_t sum[2] = { 0, 0 };
			for (unsigned i = 0; i < SYMBOLS; ++i)
				sum[i >= OFFSETS] += model[i];
			for (unsigned i = 0; i < 2; ++i)
				prices[i] = prices[i] * sum[i] >> 15;
			b->find_lengths(b, counts, model, prices);
		}
	}

	int dynamic = b->enc.dynamic_size < b->enc.fixed_size;
	unsigned head = dynamic ? make_header(b, b->model) : 0;
	b->heads[way] = ((head + 3) << COST) | (way << SYMBOL);
	for (unsigned s = 0; s < SYMBOLS; ++s) {
		unsigned step = s < EOB ? LITERAL : s < OFFSETS ? 0 : s - OFFSETS;
		unsigned bits = b->enc.fixed[s];
		if (dynamic)
			bits = b->model[s] ? b->enc.lens[s] : bits + 4;
		b->prices[s][way] = ((bits + b->enc.extra[s]) << COST) | (step << SYMBOL);
	}
	for (unsigned i = 0; i < 256; ++i)
		b->prices[SYMBOLS + i][way] = b->prices[LENGTHS + b->enc.slot[i]][way];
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
			unsigned extra = b->enc.extra[LENGTHS + b->enc.slot[len]];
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
#if !defined(ZMASH_NEON)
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
#define SUB _mm_sub_epi32
#define MUL _mm_mullo_epi32
#define MIN _mm_min_epu32
#define SWAP_LANES(x) _mm_shuffle_epi32(x, _MM_SHUFFLE(2, 3, 0, 1))
#define SWAP_PAIRS(x) _mm_shuffle_epi32(x, _MM_SHUFFLE(1, 0, 3, 2))
#define FIRST(x) ((uint32_t)_mm_cvtsi128_si32(x))

/* Rows need only be aligned to uint32_t, including on 32-bit hosts. */
static inline __attribute__((target("sse4.1"))) Vec load_row(const Row row)
{
	Vec v;
	memcpy(&v, row, sizeof(v));
	return v;
}

static inline __attribute__((target("sse4.1"))) void store_row(Row row, Vec v)
{
	memcpy(row, &v, sizeof(v));
}

static inline __attribute__((target("sse4.1"))) void save_steps(uint16_t* steps, Vec v)
{
	/* A step has only 14 bits, so signed packing never saturates. */
	Vec packed = _mm_packs_epi32(v, v);
	memcpy(steps, &packed, WAYS * sizeof(*steps));
}

/* Values are below 256, so signed packing never saturates. */
static inline __attribute__((target("sse4.1"))) void save_bytes(uint8_t* to, const Vec* v)
{
	Vec packed = _mm_packus_epi16(_mm_packs_epi32(v[0], v[1]), _mm_packs_epi32(v[2], v[3]));
	memcpy(to, &packed, sizeof(packed));
}

static inline __attribute__((target("sse4.1"))) Vec less_sse41(Vec a, Vec b)
{
	Vec diff = _mm_sub_epi32(a, b);
	return _mm_sub_epi32(a, _mm_max_epi32(diff, _mm_setzero_si128()));
}

#define PATHS __attribute__((target("sse4.1"))) find_paths_sse41
#define LESS less_sse41
#include "paths.h"

#elif defined(ZMASH_NEON)
typedef uint32x4_t Vec;
#define SPLAT vdupq_n_u32
#define ADD vaddq_u32
#define AND vandq_u32
#define OR vorrq_u32
#define SUB vsubq_u32
#define MUL vmulq_u32
#define MIN vminq_u32
#define SWAP_LANES vrev64q_u32
#define SWAP_PAIRS(x) vextq_u32(x, x, 2)
#define FIRST(x) vgetq_lane_u32(x, 0)
#define load_row vld1q_u32
#define store_row vst1q_u32

static inline void save_steps(uint16_t* steps, Vec v)
{
	vst1_u16(steps, vmovn_u32(v));
}

static inline void save_bytes(uint8_t* to, const Vec* v)
{
	uint16x8_t low = vcombine_u16(vmovn_u32(v[0]), vmovn_u32(v[1]));
	uint16x8_t high = vcombine_u16(vmovn_u32(v[2]), vmovn_u32(v[3]));
	vst1q_u8(to, vcombine_u8(vmovn_u16(low), vmovn_u16(high)));
}

static inline Vec less_neon(Vec a, Vec b)
{
	int32x4_t diff = vreinterpretq_s32_u32(vsubq_u32(a, b));
	return vsubq_u32(a, vreinterpretq_u32_s32(vmaxq_s32(diff, vdupq_n_s32(0))));
}

#define PATHS find_paths_neon
#define LESS less_neon
#include "paths.h"
#endif

#if defined(ZMASH_X86) || defined(ZMASH_NEON)
/* The same as find_lengths_scalar(), for all 16 lengths of a symbol at
 * once. Costs are relative to the least one of the previous symbol.
 * With these limits they fit in 32 bits: one symbol adds at most
 * 2^31 + 2^26 + 2^13, and the least cost stays below 2^30 + 2^18. */
#if defined(ZMASH_X86)
__attribute__((target("sse4.1")))
#endif
static void find_lengths_simd(struct best* b, const uint32_t* counts, uint32_t* model,
	const uint64_t* prices)
{
	static const uint32_t ramp[WAYS] = { 0, 1, 2, 3 };
	static const uint32_t repeat[2][WAYS] = {
		{ 3 << 5, 12 << 5, 12 << 5, 12 << 5 }, { 12 << 5, 12 << 5, 12 << 5, 12 << 5 }
	};
	/* Zero length rules out any symbol in use. */
	static const uint32_t rule[2][WAYS] = { { 0 }, { 1U << 31 } };
	uint32_t all = 0;
	for (unsigned s = 0; s < SYMBOLS; ++s)
		all |= counts[s];
	if (all >> 17 || (prices[0] | prices[1]) >> 26) {
		find_lengths_scalar(b, counts, model, prices);
		return;
	}

	uint32_t change_cost[16], share[2][16];
	for (unsigned len = 0; len < 16; ++len) {
		unsigned bits = b->enc.header.lens[len];
		change_cost[len] = (bits ? bits : 8) * UNIT + CHANGE;
		for (unsigned k = 0; k < 2; ++k)
			share[k][len] = len ? ((prices[k] >> (len - 1)) << 5) + len : 0;
	}
	const Vec low = SPLAT(31), high = SPLAT(~31U), steps = load_row(ramp);
	const Vec unused = load_row(rule[0]), used = load_row(rule[1]);
	Vec same[4], change[4], space[2][4], total[4];
	for (unsigned j = 0; j < 4; ++j) {
		same[j] = load_row(repeat[j != 0]);
		change[j] = load_row(change_cost + 4 * j);
		space[0][j] = load_row(share[0] + 4 * j);
		space[1][j] = load_row(share[1] + 4 * j);
		total[j] = unused;
	}
	for (unsigned i = 0; i < LENS; ++i) {
		unsigned s = coded_symbol(i);
		const Vec* cost = space[s >= OFFSETS];
		uint32_t count = counts[s] * UNIT;
		Vec bits = MUL(SPLAT(count), steps), more = SPLAT(4 * count), marks[4];
		Vec takes = OR(bits, count ? used : unused);
#if defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 4
#endif
		for (unsigned j = 0; j < 4; ++j) {
			Vec before = MIN(ADD(AND(total[j], high), same[j]), change[j]);
			total[j] = ADD(ADD(before, takes), cost[j]);
			marks[j] = AND(total[j], low);
			takes = bits = ADD(bits, more);
		}
		Vec best = MIN(MIN(total[0], total[1]), MIN(total[2], total[3]));
		best = MIN(best, SWAP_PAIRS(best));
		best = MIN(best, SWAP_LANES(best));
		save_bytes(b->rows[i + 1], marks);
		b->rows[i + 1][16] = FIRST(best) & 31;
		best = AND(best, high);
#if defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 4
#endif
		for (unsigned j = 0; j < 4; ++j)
			total[j] = SUB(total[j], best);
	}
	choose_lengths(b, counts, model);
}
#endif

#if defined(ZMASH_NEON)
#undef load_row
#undef store_row
#endif
#undef SPLAT
#undef ADD
#undef AND
#undef OR
#undef SUB
#undef MUL
#undef MIN
#undef SWAP_LANES
#undef SWAP_PAIRS
#undef FIRST

/* Choose once per input, without a shared mutable dispatch table. */
static void select_simd(struct best* b)
{
	b->find_lengths = find_lengths_scalar;
#if defined(ZMASH_X86)
	if (__builtin_cpu_supports("sse4.1")) {
		b->find_paths = find_paths_sse41;
		b->find_lengths = find_lengths_simd;
	} else {
		b->find_paths = find_paths_scalar;
	}
#elif defined(ZMASH_NEON)
	b->find_paths = find_paths_neon;
	b->find_lengths = find_lengths_simd;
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
			++counts[LENGTHS + b->enc.slot[len - MIN_MATCH]];
		}
		at += len;
	}
	return at;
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
		zmash_align_byte(w);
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

/* Up to four 14-bit literals or a complete length/distance pair fit
 * alongside the seven bits pending from the previous word. */
static inline void put_word(struct writer* w, uint64_t bits, unsigned n)
{
	uint64_t word = w->bits | (bits << w->pending);
	unsigned total = w->pending + n;
	unsigned bytes = total / 8;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	if (w->capacity - w->size >= sizeof(word)) {
		memcpy(w->data + w->size, &word, sizeof(word));
		w->size += bytes;
		word >>= bytes * 8;
	} else
#endif
	{
		if (bytes > w->capacity - w->size) {
			w->full = 1;
			return;
		}
		while (bytes--) {
			w->data[w->size++] = word;
			word >>= 8;
		}
	}
	w->bits = word;
	w->pending = total & 7;
}

/* block.rs, Stream::write_as. Leave incompressible data pending so
 * adjacent stored blocks share headers, even across region boundaries. */
void zmash_write_block(struct encoder* b, const uint8_t* input, size_t size,
	size_t base, unsigned from, unsigned to, const struct match* list, unsigned matches, unsigned margin)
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
	if (coded + margin >= stored || (!last && coded > limit)) {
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
	/* Store the code and extra bits together, with their total width
	 * in the low byte. The longest entry uses 14 + 5 bits. */
	uint32_t lengths[256];
	for (unsigned i = 0; i < 256; ++i) {
		unsigned s = LENGTHS + b->slot[i], extra = b->extra[s];
		unsigned bits = codes[s] | ((i & ((1U << extra) - 1)) << lens[s]);
		lengths[i] = (bits << 8) | (lens[s] + extra);
	}
	unsigned at = from;
	for (unsigned i = 0; i <= matches; ++i) {
		unsigned next = i < matches ? list[i].start : to;
		while (next - at >= 4) {
			const uint8_t* p = input + base + at;
			unsigned s0 = p[0], s1 = p[1], s2 = p[2], s3 = p[3];
			uint32_t lo = codes[s0] | ((uint32_t)codes[s1] << lens[s0]);
			uint32_t hi = codes[s2] | ((uint32_t)codes[s3] << lens[s2]);
			unsigned split = lens[s0] + lens[s1];
			put_word(w, lo | ((uint64_t)hi << split), split + lens[s2] + lens[s3]);
			at += 4;
		}
		while (at < next) {
			unsigned s = input[base + at++];
			put(w, codes[s], lens[s]);
		}
		if (i == matches)
			break;
		const struct match* m = &list[i];
		unsigned len = m->length - MIN_MATCH;
		unsigned offset = m->distance - 1;
		unsigned extra = log2_floor(offset | 2) - 1;
		unsigned l = lengths[len];
		unsigned d = OFFSETS + 2 * extra + (offset >> extra);
		unsigned n = l & 255;
		uint32_t low = l >> 8;
		uint32_t high = codes[d] | ((offset & ((1U << extra) - 1)) << lens[d]);
		put_word(w, low | ((uint64_t)high << n), n + lens[d] + extra);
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
			zmash_write_block(&b->enc, input, size, base, from, at, b->matches, matches, 0);
			b->count = 0;
			if (b->enc.out.full)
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
	struct best* b;
	if (len < OPTIONS / 64) {
		/* Each position contributes at most one option per distance
		 * symbol (30) plus one for each length code crossed (29).
		 * The ranges in search_position() never move backwards. */
		b = malloc(sizeof(*b) + len * 64 * sizeof(*b->options));
		if (!b)
			return ZMASH_NO_MEMORY;
		/* Clear the initial model and tree roots. The remaining tables
		 * are filled as the search and the passes advance. */
		memset(b, 0, offsetof(struct best, counts));
		memset(b->roots, 0, sizeof(b->roots));
		if (len <= PLACES)
			memset(b->least, 0, sizeof(b->least));
		b->first = 0;
	} else {
		b = calloc(1, sizeof(*b) + OPTIONS * sizeof(*b->options));
		if (!b)
			return ZMASH_NO_MEMORY;
	}
	b->enc.out.data = output;
	b->enc.out.capacity = *size;
	zmash_init_tables(&b->enc);
	select_simd(b);
	size_t base = 0;
	while (base < len && !b->enc.out.full) {
		unsigned n = search(b, input, len, base);
		region(b, input, len, base, n);
		base += n;
	}
	zmash_align_byte(&b->enc.out);
	enum zmash_result result = b->enc.out.full ? ZMASH_NO_SPACE : ZMASH_OK;
	if (result == ZMASH_OK)
		*size = b->enc.out.size;
	free(b);
	return result;
}

/* RFC 1950 wrapper shared by all three levels. */
typedef enum zmash_result (*compress_fn)(const unsigned char*, size_t, unsigned char*, size_t*);

static enum zmash_result wrap_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size, compress_fn encode, unsigned flags)
{
	if (*size < 8)
		return ZMASH_NO_SPACE;
	size_t n = *size - 6;
	enum zmash_result result = encode(input, len, output + 2, &n);
	if (result != ZMASH_OK)
		return result;

	output[0] = 0x78;
	output[1] = flags;
	uLong sum = 1;
	while (len) {
		uInt part = len > UINT_MAX ? UINT_MAX : (uInt)len;
		sum = adler32(sum, input, part);
		input += part;
		len -= part;
	}
	for (unsigned i = 0; i < 4; ++i)
		output[n + 2 + i] = sum >> (24 - 8 * i);
	*size = n + 6;
	return ZMASH_OK;
}

enum zmash_result zmash4_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size)
{
	return wrap_zlib(input, len, output, size, zmash4_deflate, 0x5e);
}

enum zmash_result zmash9_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size)
{
	return wrap_zlib(input, len, output, size, zmash9_deflate, 0xda);
}

enum zmash_result zmash_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size)
{
	return wrap_zlib(input, len, output, size, zmash_deflate, 0xda);
}
