/*
 * zmash level 9, translated from Rust for AdvanceCOMP.
 * Copyright (c) 2026 Parker Loflin. MIT license, see COPYING.
 */
#include "middle.h"

enum {
	REGION = 32768, GROUP = 4096, GROUPS = REGION / GROUP,
	LONGEST = 16, SHORTS = LONGEST - MIN_MATCH + 1,
	LITERAL = 15, BASE = (17 * 15 << 4) | LITERAL, FAR = 0x7f7f,
	ONE = 256
};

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
	uint32_t hash[LONGEST + REGION + 4];
	/* Offset minus one. Values >= WINDOW represent missing matches.
	 * Only the 16-byte chains need the preceding region as well. */
	uint16_t near[SHORTS - 1][REGION + 4];
	uint16_t chain[WINDOW + REGION + 4];
	uint16_t length[REGION], offset[REGION];
	uint8_t symbols[REGION][16];
	struct set tables[];
};

static uint16_t push(struct set* set, uint32_t hash, uint32_t pos)
{
	uint32_t value = (hash << 15) + pos;
	uint32_t least = UINT32_MAX;
	for (unsigned j = 0; j < 4; ++j) {
		uint32_t d = value - set->entry[j];
		if (d < least)
			least = d;
	}
	for (unsigned j = 3; j; --j)
		set->entry[j] = set->entry[j - 1];
	set->entry[0] = value;
	return min_unsigned(least - 1, UINT16_MAX);
}

static uint16_t* offsets(struct passes* p, unsigned row)
{
	return row == SHORTS - 1 ? p->chain + WINDOW : p->near[row];
}

static void lookup(struct passes* p, size_t from, unsigned size, unsigned bits,
	const uint8_t* sizes)
{
	struct set* table = p->tables;
	unsigned prefix = from ? LONGEST : 0;
	const uint8_t* bytes = p->queue.input + from - prefix;
	unsigned end = prefix + size;
	memset(p->hash, 0, (end + 4) * sizeof(*p->hash));
	for (unsigned k = 0; k < LONGEST; ++k) {
		/* Extend all hashes by one byte, padding the region with zeros. */
		for (unsigned i = 0; i < end; ++i) {
			unsigned byte = i + k < end ? bytes[i + k] : 0;
			p->hash[i] = (p->hash[i] + byte) * UINT32_C(0x93d765dd);
		}
		if (!sizes[k])
			continue;
		unsigned shift = 27 - bits - sizes[k];
		unsigned start = from ? prefix - k : 0;
		uint16_t* row = offsets(p, k + 1 - MIN_MATCH);
		/* Reinsert strings that crossed the region boundary. Only the
		 * last table needs distances for positions before this region. */
		/* Upstream inserts four positions per batch. Retain the zero
		 * hashes at the end, since they also affect the next region. */
		unsigned stop = start + ((end - start + 3) & ~3U);
		for (unsigned i = start; i < stop; ++i) {
			uint32_t hash = p->hash[i];
			uint32_t pos = (uint32_t)from + i - prefix + WINDOW + 1 + LONGEST;
			uint16_t off = push(&table[hash >> shift], hash, pos);
			if (i >= prefix || k == LONGEST - 1)
				row[(int)i - (int)prefix] = off;
		}
		if (stop == end)
			row[size] = UINT16_MAX;
		table += 32U << (bits + sizes[k]);
	}
}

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

/* A match of length k+1 also matches k bytes at this and the following
 * position. If the two distances differ, check the missing end byte or
 * fall back to the next longer table. */
static void fill_rows(struct passes* p, size_t from, unsigned size, const uint8_t* sizes)
{
	const uint8_t* input = p->queue.input;
	for (unsigned k = MIN_MATCH; k < LONGEST - 1; ++k) {
		unsigned next = k;
		while (!sizes[next])
			++next;
		const uint16_t* prev = offsets(p, k - MIN_MATCH);
		const uint16_t* more = offsets(p, next + 1 - MIN_MATCH);
		uint16_t* row = offsets(p, k + 1 - MIN_MATCH);
		for (unsigned i = 0; i < size; ++i) {
			unsigned a = prev[i], b = prev[i + 1];
			unsigned off = a == b ? a : more[i];
			unsigned far = a > b ? a : b;
			if (next != k && off != far && far < WINDOW) {
				size_t at = from + i;
				unsigned extra = a > b ? k : 0;
				if (extra < p->queue.size - at && at + extra > far &&
					input[at + extra] == input[at + extra - far - 1])
					off = far;
			}
			row[i] = off;
		}
		row[size] = UINT16_MAX;
	}
	for (unsigned i = 0; i < size; ++i) {
		for (unsigned j = 0; j < SHORTS; ++j)
			p->symbols[i][j] = distance_symbol(offsets(p, j)[i] + 1);
		p->symbols[i][SHORTS] = distance_symbol(p->offset[i] + 1);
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
	void (*find)(struct passes*, const uint8_t*, unsigned, unsigned);
#if defined(ZMASH_X86)
	find = __builtin_cpu_supports("sse4.1") ? simd_path : scalar_path;
#elif defined(ZMASH_NEON)
	find = simd_path;
#else
	find = scalar_path;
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
