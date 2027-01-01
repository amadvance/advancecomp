/* Shared zmash DEFLATE encoder. Copyright (c) 2026 Parker Loflin. MIT, see COPYING. */
#ifndef ZMASH_BLOCK_H
#define ZMASH_BLOCK_H

#include "zmash.h"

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
	EOB = 256, LENGTHS = 257, OFFSETS = 288, SYMBOLS = 320
};

typedef uint32_t Counts[SYMBOLS];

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

struct encoder {
	struct writer out;
	size_t written; /* Input preceding this position has been emitted. */
	uint8_t fixed[SYMBOLS], extra[SYMBOLS], slot[256];
	uint8_t lens[SYMBOLS];
	struct header header;
	uint64_t dynamic_size, fixed_size;
};

static inline unsigned min_unsigned(unsigned a, unsigned b)
{
	return a < b ? a : b;
}

/* x is nonzero. */
static inline unsigned log2_floor(uint32_t x)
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

static void zmash_init_tables(struct encoder* b)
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
static unsigned zmash_make_code(const uint32_t* counts, unsigned n, unsigned limit, uint8_t* lens)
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

static inline uint64_t zmash_header_size(struct encoder* b)
{
	struct header* h = &b->header;
	uint32_t counts[19] = { 0 };
	h->count = 0;
	encode_lengths(h, counts, b->lens, h->litlens);
	encode_lengths(h, counts, b->lens + OFFSETS, h->offsets);
	zmash_make_code(counts, 19, 7, h->lens);
	h->precodes = 19;
	while (h->precodes > 4 && !h->lens[order[h->precodes - 1]])
		--h->precodes;
	unsigned bits = 14 + 3 * h->precodes + 2 * counts[16] + 3 * counts[17] + 7 * counts[18];
	for (unsigned i = 0; i < 19; ++i)
		bits += counts[i] * h->lens[i];
	return bits;
}

static inline uint64_t zmash_size_with(const struct encoder* b, const uint32_t* counts, const uint8_t* lens)
{
	uint64_t size = 0;
	for (unsigned i = 0; i < SYMBOLS; ++i)
		size += (uint64_t)counts[i] * (lens[i] + b->extra[i]);
	return size;
}

/* Bit writer. A call adds at most 16 bits, least significant bit first. */
static inline void put(struct writer* w, uint32_t bits, unsigned n)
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

static inline void zmash_align_byte(struct writer* w)
{
	if (w->pending)
		put(w, 0, 8 - w->pending);
}

void zmash_write_block(struct encoder* b, const uint8_t* input, size_t size,
	size_t base, unsigned from, unsigned to, const struct match* list, unsigned matches, unsigned margin);

#endif
