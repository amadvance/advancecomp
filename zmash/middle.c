/*
 * zmash level 4, translated from Rust for AdvanceCOMP.
 * Copyright (c) 2026 Parker Loflin. MIT license, see COPYING.
 */
#include "middle.h"

enum {
	HISTORY = WINDOW + 16, SMALL = 4096, LANES = 32, ROWS = 256, TILE = 16, CHUNK = ROWS * LANES,
	PART = 2 * CHUNK, LONGS = CHUNK / 4,
	MAX_PIECE = 1 << 21, MID = 176
};

/* codes.rs. For small blocks, group neighboring frequencies that differ
 * by at most five, filling gaps of at most three unused symbols. Allocate
 * the code space as in level 10, shortening the front of a run first. */
static unsigned smooth_code(const uint32_t* counts, unsigned n, unsigned limit, uint8_t* lens)
{
	unsigned used = 0, end = 0, total = 0, shift = 0;
	uint16_t head[8] = { 0 }, next[OFFSETS];
	unsigned space = 0;
	memset(lens, 0, n);
	for (unsigned i = 0; i < n; ++i) {
		if (counts[i]) {
			end = i + 1;
			++used;
			total += counts[i];
		}
	}
	if (used < 2)
		return zmash_make_code(counts, n, limit, lens);
	while (((total - 1) >> shift) + 1 + n > (1U << limit))
		++shift;
	for (unsigned i = 0; i < end; ) {
		if (!counts[i]) {
			++i;
			continue;
		}
		unsigned last = i + 1;
		while (last < end) {
			unsigned j = last;
			while (j < end && !counts[j] && j - last < 3)
				++j;
			if (!counts[j])
				break;
			last = j + 1;
		}
		while (i < last) {
			unsigned first = i, sum = counts[i++];
			while (i < last && counts[i] + 5 >= counts[i - 1] && counts[i - 1] + 5 >= counts[i])
				sum += counts[i++];
			if (!sum)
				continue;
			unsigned mean = (8 * sum / (i - first)) >> shift;
			unsigned power = log2_floor(mean | 8) - 3;
			unsigned bucket = mean < 8 ? 0 : (mean >> power) & 7;
			space += (i - first) << power;
			for (unsigned j = i; j-- > first; ) {
				lens[j] = power + 1;
				next[j] = head[bucket];
				head[bucket] = j + 1;
			}
		}
	}
	unsigned longest = log2_floor(space - 1) + 1;
	unsigned left = (1U << longest) - space;
	for (unsigned i = 0; i < end; ++i)
		if (lens[i])
			lens[i] = longest + 1 - lens[i];
	while (left) {
		for (unsigned j = 8; j && left; --j) {
			for (unsigned k = head[j - 1]; k && left; k = next[k - 1]) {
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

static unsigned runs(const uint8_t* lens, unsigned end)
{
	unsigned count = 1;
	for (unsigned i = 1; i < end; ++i)
		count += lens[i] != lens[i - 1];
	return count;
}

/* block.rs, choose_codes. Avoid the header when it is unlikely to pay. */
static void emit(struct queue* q, struct piece* p, int few)
{
	struct encoder* e = &q->enc;
	p->counts[EOB] = 1;
	e->fixed_size = zmash_size_with(e, p->counts, e->fixed);
	e->dynamic_size = UINT64_MAX;
	if (!few) {
		unsigned (*make)(const uint32_t*, unsigned, unsigned, uint8_t*) =
			p->words < 8192 ? smooth_code : zmash_make_code;
		e->header.litlens = make(p->counts, OFFSETS, 14, e->lens);
		e->header.offsets = make(p->counts + OFFSETS, 32, 15, e->lens + OFFSETS);
		unsigned parts = runs(e->lens, e->header.litlens) + runs(e->lens + OFFSETS, e->header.offsets);
		uint64_t size = zmash_size_with(e, p->counts, e->lens);
		if (size + 90 + 6 * parts < e->fixed_size)
			e->dynamic_size = size + zmash_header_size(e);
	}
	zmash_write_block(e, q->input, q->size, q->base, 0, p->end,
		q->list, p->matches, few ? 0 : p->end / 64);
}

/* counts.rs uses the exponent and six fraction bits of x^4 as a cheap
 * logarithm in units of 1/256 bit. The constant bias cancels in sums. */
static unsigned price_log(uint32_t x)
{
	float square = (float)x * (float)x;
	float fourth = square * square;
	uint32_t bits;
	memcpy(&bits, &fourth, sizeof(bits));
	return bits >> 17;
}

static unsigned estimate(const uint32_t* a, const uint32_t* b, unsigned price)
{
	uint32_t total[2] = { 0 }, bits = price * 256;
	for (unsigned i = 0; i < SYMBOLS; ++i) {
		uint32_t n = a[i] + (b ? b[i] : 0);
		total[i >= OFFSETS] += n;
		if (n)
			bits += 512 - n * price_log(n);
	}
	return bits + total[0] * price_log(total[0]) + total[1] * price_log(total[1]);
}

static unsigned join_gain(const struct queue* q, const struct piece* a, const struct piece* b)
{
	unsigned apart = a->estimate + b->estimate;
	if (a->end + b->end > (1U << 23) || apart > (1U << 30))
		return 0;
	unsigned together = estimate(a->counts, b->counts, q->price);
	return apart > together ? apart - together : 0;
}

static void flush(struct queue* q, int all)
{
	struct piece* p = q->pieces;
	while (q->waiting > 1) {
		unsigned best = 1;
		for (unsigned i = 2; i < q->waiting; ++i)
			if (p[i].gain > p[best].gain)
				best = i;
		if (!p[best].gain)
			break;
		struct piece* a = p + best - 1;
		for (unsigned i = 0; i < SYMBOLS; ++i)
			a->counts[i] += a[1].counts[i];
		a->end += a[1].end;
		a->matches += a[1].matches;
		a->words += a[1].words;
		a->estimate += a[1].estimate - a[1].gain;
		--q->waiting;
		memmove(a + 1, a + 2, (q->waiting - best) * sizeof(*p));
		if (best > 1)
			a->gain = join_gain(q, a - 1, a);
		if (best < q->waiting)
			a[1].gain = join_gain(q, a, a + 1);
	}
	while (q->waiting && (all || q->waiting > 1 || p->words > CAPACITY / 2)) {
		emit(q, p, 0);
		q->base += p->end;
		unsigned skip = p->matches, bytes = p->end, left = 0;
		--q->waiting;
		memmove(p, p + 1, q->waiting * sizeof(*p));
		for (unsigned i = 0; i < q->waiting; ++i)
			left += p[i].matches;
		for (unsigned i = 0; i < left; ++i) {
			struct match m = q->list[skip + i];
			m.start -= bytes;
			q->list[i] = m;
		}
	}
}

struct prices {
	uint8_t literal[256], offset[32], loss[6][16], more[16];
	unsigned best, average, above, long_cost, effort;
};

struct candidate {
	uint16_t start, end, distance;
};

typedef uint8_t Lane[LANES];

struct paths {
	Lane literal[ROWS], length[ROWS], price[ROWS], front[ROWS];
	Lane gain[ROWS + TILE], highest[ROWS / TILE], codes[ROWS];
	Lane long_gain[TILE], long_len[TILE];
	uint16_t event[ROWS / TILE][LANES], previous[CHUNK];
	uint16_t index[CHUNK];
};

struct finder {
	uint8_t window[8 + WINDOW + CHUNK + MAX_MATCH + 64];
	uint16_t table[65536], second[8192];
	unsigned shift[2];
	union {
		uint16_t keys[CHUNK];
		uint8_t literals[CHUNK];
		uint8_t codes[CHUNK];
	} scratch;
	uint16_t distance[CHUNK + 1];
	uint8_t length[CHUNK], front[CHUNK];
	struct candidate longs[LONGS];
	struct paths paths;
};

struct repeats {
	uint16_t last[2][8192], before[WINDOW];
};

struct middle {
	struct queue queue;
	struct match list[CAPACITY];
	struct span spans[CHUNK];
	union {
		struct finder finder;
		struct repeats repeats;
	} search;
	Counts recent;
	unsigned bytes;
	struct prices prices;
	void (*prepare)(struct middle*, const uint8_t*, unsigned, unsigned);
	void (*paths)(struct middle*, unsigned);
};

static unsigned clamp(int x, unsigned lo, unsigned hi)
{
	return x < (int)lo ? lo : min_unsigned(x, hi);
}

/* tokens.rs. Count tokens as if long literal runs were copied directly
 * from the input. This drives smoothing, block boundaries and handover
 * to the fast finder for repetitive data. */
static unsigned collect(struct queue* q, struct piece* p, const struct span* spans,
	unsigned count, unsigned bytes, unsigned skip, unsigned start)
{
	const uint8_t* input = q->input + q->base + start;
	unsigned at = 0, words = 3, direct = 0, matches = 0;
	memset(p->counts, 0, sizeof(Counts));
	for (unsigned i = 0; i <= count; ++i) {
		unsigned next = i < count ? spans[i].start : bytes;
		unsigned literals = next - at;
		if (literals >= 64) {
			unsigned fill = 2 * words % 3;
			unsigned copied = (literals - fill) / 12 * 12;
			words += 3;
			direct += copied;
			literals -= copied;
		}
		words += literals;
		while (at < next)
			++p->counts[input[at++]];
		if (i == count)
			break;
		unsigned len = spans[i].end - at;
		unsigned distance = spans[i].distance;
		unsigned symbol = OFFSETS + distance_symbol(distance);
		int pair = len >= 35;
		while (len) {
			unsigned n = len > MAX_MATCH ? min_unsigned(MAX_MATCH, len - MIN_MATCH) : len;
			struct match* m = &q->list[skip + matches++];
			m->start = start + at;
			m->length = n;
			m->distance = distance;
			++p->counts[LENGTHS + q->enc.slot[n - MIN_MATCH]];
			++p->counts[symbol];
			words += 1 + pair;
			len -= n;
			at += n;
		}
	}
	p->end = bytes;
	p->matches = matches;
	p->words = words;
	return words + direct;
}

static unsigned prepare_piece(struct queue* q, const struct span* spans, unsigned count,
	unsigned bytes, unsigned capacity, size_t* left)
{
	unsigned words = 0, skip = 0, start = 0;
	for (unsigned i = 0; i < q->waiting; ++i)
		words += q->pieces[i].words;
	if (q->waiting == PIECES - 1 || words + 66 * 71 + bytes / 128 > capacity)
		flush(q, 0);
	for (unsigned i = 0; i < q->waiting; ++i) {
		skip += q->pieces[i].matches;
		start += q->pieces[i].end;
	}
	/* Every span becomes at most one match plus one per 258 bytes.
	 * A retained piece uses at most half the queue. */
	struct piece* p = &q->pieces[q->waiting];
	*left = q->size - q->base - start - bytes;
	return collect(q, p, spans, count, bytes, skip, start);
}

static void finish_piece(struct queue* q, size_t left)
{
	struct piece* p = &q->pieces[q->waiting];
	p->estimate = estimate(p->counts, NULL, q->price);
	p->gain = q->waiting ? join_gain(q, p - 1, p) : 0;
	++q->waiting;
	if (!left)
		flush(q, 1);
}

void zmash_add_group(struct queue* q, const struct span* spans, unsigned count, unsigned bytes)
{
	size_t left;
	prepare_piece(q, spans, count, bytes, CAPACITY, &left);
	finish_piece(q, left);
}

/* Return zero when another finder should redo the piece. */
static int add_piece(struct middle* m, unsigned count, unsigned bytes, unsigned least, int repeats)
{
	struct queue* q = &m->queue;
	size_t left;
	unsigned tokens = prepare_piece(q, m->spans, count, bytes, CAPACITY / 2, &left);
	struct piece* p = &q->pieces[q->waiting];
	int long_run = (count <= 1 ? 0 : bytes) >= (uint64_t)tokens * least;
	if (long_run != repeats && left > PART)
		return 0;

	unsigned weight = min_unsigned(bytes, 65536) / 64;
	for (unsigned i = 0; i < SYMBOLS; ++i)
		m->recent[i] += p->counts[i] - (m->recent[i] * weight >> 10);
	m->bytes += bytes - (m->bytes * weight >> 10);
	finish_piece(q, left);
	return 1;
}

/* small/find.rs, specialized for complete buffers without a dictionary. */
struct hit {
	uint16_t start, end, distance, next;
};

struct small {
	struct queue queue;
	struct match list[SMALL / MIN_MATCH];
	struct span spans[SMALL / MIN_MATCH];
	uint32_t hash[4096];
	uint16_t back[1984 + 3];
	struct hit hits[1984];
};

static int larger(int x, int y)
{
	return x > y ? x : y;
}

static int saved(int gain, int sum, int finish)
{
	return gain < sum - finish ? gain : sum - finish;
}

/* Keep the two best continuations and the newest one. The low 11 bits
 * carry the index of the next match, including the end marker. */
static unsigned choose(struct small* s, unsigned n)
{
	enum { ONE = 2048, END = ONE - 1 };
	int a = END, b = END, last = END;
	int sa = INT32_MAX, sb = INT32_MAX, sum = INT32_MAX;
	while (n) {
		struct hit* h = &s->hits[--n];
		int finish = 8 * ONE * h->end;
		int cost = ONE * (11 + log2_floor((h->distance - 1) | 2));
		int best = larger(saved(a, sa, finish), saved(b, sb, finish));
		best = larger(best, saved(last, sum, finish));
		h->next = best & END;
		if (last > (a | END)) {
			b = a;
			sb = sa;
			a = last;
			sa = sum;
		}
		sum = (best & -ONE) + finish - cost + (int)n;
		last = sum - 8 * ONE * h->start;
	}
	return larger(last, a) & END;
}

static void small_input(struct small* s)
{
	struct queue* q = &s->queue;
	const uint8_t* in = q->input;
	unsigned size = q->size, at = 0, count = 0, tokens = size;
	for (unsigned base = 0; base < size; base += 1984) {
		unsigned n = min_unsigned(size - base, 1984);
		for (unsigned i = 0; i < n; ++i) {
			unsigned pos = base + i;
			unsigned b = pos + 1 < size ? in[pos + 1] : 127;
			unsigned c = pos + 2 < size ? in[pos + 2] : 127;
			unsigned hash = ((in[pos] + 256 * b) * 0x9e37 + c * 0x79b1) & 65535;
			uint32_t key = (hash << 16) | (pos + 1);
			unsigned back = key - s->hash[hash >> 4];
			s->hash[hash >> 4] = key;
			s->back[i] = back <= pos ? back : 0;
		}
		memset(s->back + n, 0, 3 * sizeof(*s->back));
		unsigned hits = 0, prev = 0, begin = 0, end = 0;
		for (unsigned i = 0; i < n; ++i) {
			unsigned d = s->back[i];
			if (!d || d == s->back[i + 1] || d == s->back[i + 2] || d == s->back[i + 3])
				continue;
			unsigned pos = base + i, a = pos, b = pos;
			while (a > d && pos - a < 2048 && in[a - 1] == in[a - 1 - d])
				--a;
			while (b < size && b - pos < 1024 && in[b] == in[b - d])
				++b;
			if (pos - a >= 8 || b - pos >= 8) {
				if (prev == d && pos < end) {
					a = begin;
					b = end;
				} else {
					prev = d;
					begin = a;
					end = b;
				}
			}
			s->hits[hits++] = (struct hit){ a, b, d, 0 };
		}
		for (unsigned i = choose(s, hits); i != 2047; i = s->hits[i].next) {
			struct hit h = s->hits[i];
			unsigned start = at > h.start ? at : h.start;
			if (h.end >= start + MIN_MATCH) {
				s->spans[count++] = (struct span){ start, h.end, h.distance };
				tokens -= h.end - start - 1;
				at = h.end;
			}
		}
	}
	int few = tokens <= 64;
	if (few && size >= 64) {
		uint64_t seen = 0;
		unsigned most = 10;
		for (unsigned i = size - 64; i < size; ++i) {
			uint64_t bit = UINT64_C(1) << (in[i] / 4);
			if (!(seen & bit))
				most += 4;
			seen |= bit;
		}
		few = tokens <= most;
	}
	q->list = s->list;
	collect(q, q->pieces, s->spans, count, size, 0, 0);
	emit(q, q->pieces, few);
}

/* counts.rs and middle/price.rs. Charges are relative to the best
 * possible step, so the backwards pass can use saturated byte arithmetic. */
unsigned zmash_lengths(const uint32_t* counts, unsigned n, uint8_t* lens, unsigned* total)
{
	unsigned sum = 0, size = 0;
	for (unsigned i = 0; i < n; ++i)
		sum += counts[i];
	unsigned all = price_log(sum) + 128;
	for (unsigned i = 0; i < n; ++i) {
		unsigned len = counts[i] ? clamp((all - price_log(counts[i])) >> 8, 1, 15) : 0;
		lens[i] = len;
		size += counts[i] * len;
	}
	*total = sum ? sum : 1;
	return size;
}

static void update_prices(struct middle* m, const uint8_t* input, size_t size, int unsure)
{
	struct prices* p = &m->prices;
	uint8_t lens[SYMBOLS];
	unsigned used = 0, total;
	if (!m->bytes) {
		unsigned n = size > CHUNK ? CHUNK : size;
		for (unsigned i = 0; i < n; i += 1 + n / 1200 + i / 64 % 4)
			used += m->recent[input[i]]++ == 0;
	}
	unsigned lit = zmash_lengths(m->recent, EOB, lens, &total);
	unsigned literals = 16 * lit / total;
	unsigned bits = zmash_lengths(m->recent, OFFSETS, lens, &total);
	bits += zmash_lengths(m->recent + OFFSETS, 32, lens + OFFSETS, &total);
	for (unsigned i = LENGTHS; i < SYMBOLS; ++i)
		bits += m->recent[i] * m->queue.enc.extra[i];
	unsigned average = 56;
	if (m->bytes) {
		average = 16 * bits / m->bytes;
	} else {
		memset(m->recent, 0, sizeof(m->recent));
		unsigned weight = used * used << (m->queue.base ? 3 : 0);
		memset(lens, (log2_floor(weight | 2) + 1) / 2, EOB);
		literals += 12;
	}
	unsigned cost = literals + (average > 48 ? average : 48);
	if (!p->effort || lens[LENGTHS] == 1)
		cost += 30;
	p->effort = cost > 162 ? 0 : 1 + unsure;
	average = (average + 8) / 16;
	unsigned each = min_unsigned(average, 4);
	p->average = each;
	p->above = min_unsigned(average - each, 4);
	unsigned longer = 0;
	for (unsigned len = 16; len >= MIN_MATCH; --len) {
		unsigned symbol = LENGTHS + min_unsigned(len - MIN_MATCH, (len + 5) / 2);
		unsigned price = (lens[symbol] ? min_unsigned(lens[symbol], 7) : 7) + (len > 10);
		if (len == 16)
			p->best = larger((int)(len * each) - (int)price, each);
		unsigned loss = larger((int)(p->best + price) - (int)(len * each), 0);
		if (len == 16)
			p->long_cost = loss + 16 * each;
		p->more[len % 16] = loss + 16 - longer;
		longer = loss;
		if (len <= 8)
			for (unsigned j = 0; j < 8; ++j)
				p->loss[len - 3][j] = j < len - 2 ? 255 : loss;
	}
	for (unsigned i = 0; i < EOB; ++i)
		p->literal[i] = p->best - each + min_unsigned(lens[i] ? lens[i] : 7, each + 10);
	for (unsigned i = 0; i < 32; ++i)
		p->offset[i] = (lens[OFFSETS + i] ? lens[OFFSETS + i] : 5) + (i < 4 ? 0 : i / 2 - 1);
}

#if !defined(ZMASH_NEON) || defined(__ARM_BIG_ENDIAN) || !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
static unsigned load16(const uint8_t* p)
{
	return p[0] | p[1] << 8;
}
#endif

static uint64_t load64(const uint8_t* p)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	uint64_t word;
	memcpy(&word, p, sizeof(word));
	return word;
#else
	return load16(p) | (uint64_t)load16(p + 2) << 16 |
		(uint64_t)load16(p + 4) << 32 | (uint64_t)load16(p + 6) << 48;
#endif
}

static unsigned equal_bytes(const uint8_t* p, unsigned distance, unsigned limit)
{
	const uint8_t* q = p - distance;
	unsigned i = 0;
	while (limit - i >= 8 && !memcmp(p + i, q + i, 8))
		i += 8;
	while (i < limit && p[i] == q[i])
		++i;
	return i;
}

/* Level 4 uses a 3-byte hash for expensive literals and a 5-byte hash
 * otherwise. When the data changes, also try a smaller 3-byte table. */
static void start_finder(struct finder* f, size_t size)
{
	unsigned bits = size >= 32768 ? 16 : log2_floor(size) + 1;
	f->shift[0] = 16 - bits;
	f->shift[1] = 16 - min_unsigned(bits, 13);
	f->distance[CHUNK] = 1; /* Sentinel after the last run. */
	memset(f->table, 8, sizeof(f->table) >> f->shift[0]);
	memset(f->second, 8, sizeof(f->second));
}

/* Each multiply hashes eight even or eight odd positions. Interleave
 * them before updating the table in input order. chunk_data pads the
 * last vector, including the bytes used by the five-byte hash. */
#if defined(ZMASH_X86)
__attribute__((target("sse4.1")))
static void simd_hashes(uint16_t* keys, const uint8_t* data, unsigned n, unsigned shift, int five)
{
	for (unsigned i = 0; i < n; i += 16) {
		__m128i hash[2];
		for (unsigned j = 0; j < 2; ++j) {
			const uint8_t* p = data + i + j;
			__m128i a = _mm_loadu_si128((const __m128i*)p);
			__m128i b = _mm_loadu_si128((const __m128i*)(p + (five ? 2 : 1)));
			__m128i sum = _mm_add_epi16(_mm_mullo_epi16(a, _mm_set1_epi16(0x7a35)),
				_mm_mullo_epi16(b, _mm_set1_epi16((short)0xb2ad)));
			if (five) {
				__m128i c = _mm_loadu_si128((const __m128i*)(p + 3));
				sum = _mm_add_epi16(sum, _mm_mullo_epi16(c, _mm_set1_epi16((short)0x91e7)));
			}
			hash[j] = _mm_srl_epi16(sum, _mm_cvtsi32_si128(shift));
		}
		_mm_storeu_si128((__m128i*)(keys + i), _mm_unpacklo_epi16(hash[0], hash[1]));
		_mm_storeu_si128((__m128i*)(keys + i + 8), _mm_unpackhi_epi16(hash[0], hash[1]));
	}
}
#elif defined(ZMASH_NEON) && !defined(__ARM_BIG_ENDIAN)
static void simd_hashes(uint16_t* keys, const uint8_t* data, unsigned n, unsigned shift, int five)
{
	for (unsigned i = 0; i < n; i += 16) {
		uint16x8x2_t hash;
		for (unsigned j = 0; j < 2; ++j) {
			const uint8_t* p = data + i + j;
			uint16x8_t a = vreinterpretq_u16_u8(vld1q_u8(p));
			uint16x8_t b = vreinterpretq_u16_u8(vld1q_u8(p + (five ? 2 : 1)));
			uint16x8_t sum = vmlaq_n_u16(vmulq_n_u16(a, 0x7a35), b, 0xb2ad);
			if (five) {
				uint16x8_t c = vreinterpretq_u16_u8(vld1q_u8(p + 3));
				sum = vmlaq_n_u16(sum, c, 0x91e7);
			}
			hash.val[j] = vshlq_u16(sum, vdupq_n_s16(-(int)shift));
		}
		vst2q_u16(keys + i, hash);
	}
}
#endif

static void make_hashes(uint16_t* keys, const uint8_t* data, unsigned n, unsigned shift, int five)
{
#if defined(ZMASH_X86)
	if (__builtin_cpu_supports("sse4.1")) {
		simd_hashes(keys, data, n, shift, five);
		return;
	}
#endif
#if defined(ZMASH_NEON) && !defined(__ARM_BIG_ENDIAN)
	simd_hashes(keys, data, n, shift, five);
#else
	for (unsigned i = 0; i < n; ++i) {
		const uint8_t* p = data + i;
		unsigned hash = 0x7a35 * load16(p) + 0xb2ad * load16(p + (five ? 2 : 1));
		if (five)
			hash += 0x91e7 * load16(p + 3);
		keys[i] = (hash & 65535) >> shift;
	}
#endif
}

static void lookup(struct finder* f, const uint8_t* data, size_t from, unsigned size, unsigned effort)
{
	/* Compare the last candidate with its successor to detect runs. */
	unsigned end = (size + ROWS - 1) / ROWS * ROWS;
	unsigned n = min_unsigned(end + 1, CHUNK);
	for (unsigned round = 0; round <= (effort == 2); ++round) {
		uint16_t* table = round ? f->second : f->table;
		unsigned shift = f->shift[round];
		int five = effort && !round;
		uint16_t* keys = f->scratch.keys;
		make_hashes(keys, data, n, shift, five);
		for (unsigned i = 0; i < n; ++i) {
			const uint8_t* p = data + i;
			unsigned key = keys[i];
			uint16_t position = from + i;
			unsigned d = (uint16_t)(position - table[key]);
			table[key] = position;
			unsigned len = 0, front = 0;
			/* The path may extend a candidate eight bytes backwards. */
			if (d && d <= WINDOW && d + 8 <= from + i) {
				uint64_t diff = load64(p) ^ load64(p - d);
#if defined(__GNUC__)
				len = diff ? __builtin_ctzll(diff) / 8 : 8;
#else
				len = equal_bytes(p, d, 8);
#endif
				if (len >= MIN_MATCH) {
					uint64_t before = load64(p - 8) ^ load64(p - d - 8);
#if defined(__GNUC__)
					unsigned same = before ? __builtin_clzll(before) / 8 : 8;
#else
					unsigned same = 0;
					while (same < 8 && !(before >> 56)) {
						before <<= 8;
						++same;
					}
#endif
					front = 255U << (8 - same);
				}
			}
			if (!round || len > f->length[i]) {
				f->distance[i] = d;
				f->length[i] = len;
				f->front[i] = front;
			}
		}
	}
}

/* A run can continue at the next position only if all eight preceding
 * bytes match and the distance stays the same. Keep its first bit. */
#if defined(ZMASH_X86)
__attribute__((target("sse4.1")))
static void simd_runs(const struct finder* f, unsigned end, unsigned need, uint16_t* runs)
{
	__m128i threshold = _mm_set1_epi8((char)need);
	unsigned carry = 0;
	for (unsigned i = 0; i < end; i += 16) {
		const uint16_t* d = f->distance + i;
		__m128i a = _mm_cmpeq_epi16(_mm_loadu_si128((const __m128i*)d),
			_mm_loadu_si128((const __m128i*)(d + 1)));
		__m128i b = _mm_cmpeq_epi16(_mm_loadu_si128((const __m128i*)(d + 8)),
			_mm_loadu_si128((const __m128i*)(d + 9)));
		__m128i same = _mm_packs_epi16(a, b);
		__m128i front = _mm_loadu_si128((const __m128i*)(f->front + i));
		__m128i len = _mm_loadu_si128((const __m128i*)(f->length + i));
		__m128i full = _mm_cmpeq_epi8(front, _mm_set1_epi8(-1));
		__m128i open = _mm_and_si128(_mm_cmpeq_epi8(len, _mm_set1_epi8(8)),
			_mm_cmpeq_epi8(_mm_min_epu8(front, threshold), threshold));
		unsigned run = _mm_movemask_epi8(_mm_or_si128(full, _mm_andnot_si128(same, open)));
		unsigned more = _mm_movemask_epi8(_mm_and_si128(full, same));
		runs[i / 16] = run & ~((more << 1) | carry);
		carry = more >> 15;
	}
}
#elif defined(ZMASH_NEON)
static void simd_runs(const struct finder* f, unsigned end, unsigned need, uint16_t* runs)
{
	static const uint8_t bits[8] = { 1, 2, 4, 8, 16, 32, 64, 128 };
	uint8x16_t carry = vdupq_n_u8(0);
	for (unsigned i = 0; i < end; i += 16) {
		const uint16_t* d = f->distance + i;
		uint16x8_t a = vceqq_u16(vld1q_u16(d), vld1q_u16(d + 1));
		uint16x8_t b = vceqq_u16(vld1q_u16(d + 8), vld1q_u16(d + 9));
		uint8x16_t same = vcombine_u8(vmovn_u16(a), vmovn_u16(b));
		uint8x16_t front = vld1q_u8(f->front + i), len = vld1q_u8(f->length + i);
		uint8x16_t full = vceqq_u8(front, vdupq_n_u8(255));
		uint8x16_t open = vandq_u8(vceqq_u8(len, vdupq_n_u8(8)), vcgeq_u8(front, vdupq_n_u8(need)));
		uint8x16_t more = vandq_u8(full, same);
		uint8x16_t run = vbicq_u8(vorrq_u8(full, vbicq_u8(open, same)), vextq_u8(carry, more, 15));
		carry = more;
		uint8x8_t mask = vld1_u8(bits);
		uint8x8_t sum = vpadd_u8(vand_u8(vget_low_u8(run), mask), vand_u8(vget_high_u8(run), mask));
		sum = vpadd_u8(sum, sum);
		sum = vpadd_u8(sum, sum);
		runs[i / 16] = vget_lane_u8(sum, 0) | (vget_lane_u8(sum, 1) << 8);
	}
}
#endif

static void find_runs(const struct finder* f, unsigned end, unsigned need, uint16_t* runs)
{
#if defined(ZMASH_X86)
	if (__builtin_cpu_supports("sse4.1")) {
		simd_runs(f, end, need, runs);
		return;
	}
#endif
#if defined(ZMASH_NEON)
	simd_runs(f, end, need, runs);
#else
	unsigned before = 0;
	for (unsigned i = 0; i < end; i += 16) {
		unsigned mask = 0;
		for (unsigned j = i; j < i + 16; ++j) {
			int same = f->distance[j] == f->distance[j + 1];
			int run = f->front[j] == 255 || (!same && f->front[j] >= need && f->length[j] == 8);
			mask |= (run && !before) << (j - i);
			before = run && same;
		}
		runs[i / 16] = mask;
	}
#endif
}

/* middle/long.rs. Extend runs only once and retain successive
 * improvements. A bounded number of 32-byte steps keeps work linear. */
static void long_matches(struct finder* f, const uint8_t* data, size_t from,
	unsigned size, unsigned end, unsigned limit)
{
	unsigned newest[64];
	memset(newest, 0xff, sizeof(newest));
	unsigned count = 0, best = 0, steps = 0;
	uint16_t runs[CHUNK / 16];
	find_runs(f, end, size < 1024 ? 0 : 192, runs);
	unsigned part = 0, mask = 0;
	while (mask || part < end / 16) {
		if (!mask) {
			mask = runs[part++];
			continue;
		}
#if defined(__GNUC__)
		unsigned i = (part - 1) * 16 + __builtin_ctz(mask);
#else
		unsigned i = (part - 1) * 16 + log2_floor(mask & -mask);
#endif
		mask &= mask - 1;
		unsigned d = f->distance[i];
		unsigned a = i, b = i + f->length[i], slot = (d - 1) % 64;
		unsigned min = d > from ? d - from : 0;
		for (;;) {
			unsigned low = a > min + 32 ? a - 32 : min;
			unsigned high = min_unsigned(b + 32, limit);
			/* Stay inside the window even when a run starts at its edge. */
#if defined(__GNUC__)
			while (a >= low + 8) {
				const uint8_t* p = data + a - 8;
				uint64_t diff = load64(p) ^ load64(p - d);
				if (diff) {
					a -= __builtin_clzll(diff) / 8;
					break;
				}
				a -= 8;
			}
#endif
			while (a > low && data[a - 1] == data[(int)a - 1 - (int)d])
				--a;
			if (b < high)
				b += match_length(data + b, data + b - d, high - b);
			if (++steps > CHUNK / 2 || !((a == low && a > min) || (b == high && b < limit)))
				break;
			if ((newest[slot] & 65535) == d && (newest[slot] >> 16) >= i) {
				b = newest[slot] >> 16;
				break;
			}
		}
		newest[slot] = (b << 16) | d;
		b = min_unsigned(b, limit);
		if (b < a + 9)
			continue;
		unsigned bits = d == 1 ? 0 : log2_floor(d - 1) + 1;
		unsigned score = 65536 + b * 5 - bits * (1 + (b - a) / ROWS);
		if (score > best && count < LONGS - 1) {
			f->longs[count++] = (struct candidate){ a, b, d };
			best = score;
		}
	}

	/* A long match becomes available in the tile before its end.
	 * Schedule it once per segment that may use it. */
	struct paths* p = &f->paths;
	memset(p->event, 0, sizeof(p->event));
	unsigned next = size;
	while (count) {
		const struct candidate* c = &f->longs[--count];
		if (c->start >= next)
			continue;
		unsigned to = min_unsigned(next, min_unsigned(c->end - 8, c->end / TILE * TILE));
		next = c->start;
		while (to > next) {
			unsigned last = to - 1;
			unsigned lane = last / ROWS, tile = last % ROWS / TILE;
			p->previous[last] = p->event[tile][lane];
			p->event[tile][lane] = last + 1;
			unsigned first = last / ROWS * ROWS;
			if (first < next)
				first = next;
			for (unsigned j = first; j <= last; ++j)
				p->index[j] = count;
			to = lane * ROWS;
		}
	}
}

/* Schedule the long matches once the gains of all later tiles are known.
 * Undo the normalization between this tile and the end of each match. */
static void events(struct middle* m, unsigned tile, unsigned lane)
{
	struct finder* f = &m->search.finder;
	struct paths* p = &f->paths;
	const struct prices* prices = &m->prices;
	for (unsigned e = p->event[tile][lane]; e; e = p->previous[e - 1]) {
		unsigned last = e - 1, row = last % ROWS;
		const struct candidate* c = &f->longs[p->index[last]];
		unsigned end = min_unsigned(row + c->end - last, ROWS + TILE - 1);
		unsigned price = prices->offset[distance_symbol(c->distance)];
		int gain = p->gain[end][lane];
		for (unsigned i = end / TILE; i > tile + 1; )
			gain += MID - p->highest[--i][lane];
		gain += (int)((end - row) * prices->average) - (int)(prices->long_cost + price);
		p->long_gain[row % TILE][lane] = clamp(gain, 1, 255);
		p->long_len[row % TILE][lane] = min_unsigned(last - c->start, row);
	}
}

#if !defined(ZMASH_NEON)
#define PATHS scalar_paths
#define WIDTH 1
#define V uint8_t
#define VAL(x) ((uint8_t)(x))
#define LOAD(x) (*(x))
#define STORE(x, v) (*(x) = (v))
#define ADD(a, b) VAL((a) + (b))
#define PLUS(a, b) VAL(min_unsigned((a) + (b), 255))
#define MINUS(a, b) VAL(larger((a) - (b), 0))
#define MAX(a, b) VAL(larger(a, b))
#define AND(a, b) VAL((a) & (b))
#define OR(a, b) VAL((a) | (b))
#define EQ(a, b) VAL(-((a) == (b)))
#define SIGN(x) VAL(-((x) >> 7))
#define SELECT(mask, a, b) ((mask) ? (a) : (b))
#define TABLE(t, x) ((t)[x])
#include "middle_paths.h"
#endif

#if defined(ZMASH_X86)
#define PATHS __attribute__((target("sse4.1"))) simd_paths
#define WIDTH 16
#define V __m128i
#define VAL(x) _mm_set1_epi8((char)(x))
#define LOAD(x) _mm_loadu_si128((const __m128i*)(x))
#define STORE(x, v) _mm_storeu_si128((__m128i*)(x), v)
#define ADD _mm_add_epi8
#define PLUS _mm_adds_epu8
#define MINUS _mm_subs_epu8
#define MAX _mm_max_epu8
#define AND _mm_and_si128
#define OR _mm_or_si128
#define EQ _mm_cmpeq_epi8
#define SIGN(x) _mm_cmpgt_epi8(_mm_setzero_si128(), x)
#define SELECT(mask, a, b) _mm_blendv_epi8(b, a, mask)
#define TABLE(t, x) _mm_shuffle_epi8(LOAD(t), x)
#include "middle_paths.h"
#elif defined(ZMASH_NEON)
#define PATHS simd_paths
#define WIDTH 16
#define V uint8x16_t
#define VAL vdupq_n_u8
#define LOAD vld1q_u8
#define STORE vst1q_u8
#define ADD vaddq_u8
#define PLUS vqaddq_u8
#define MINUS vqsubq_u8
#define MAX vmaxq_u8
#define AND vandq_u8
#define OR vorrq_u8
#define EQ vceqq_u8
#define SIGN(x) vcgeq_u8(x, VAL(128))
#define SELECT vbslq_u8
#if defined(__aarch64__)
#define TABLE(t, x) vqtbl1q_u8(LOAD(t), x)
#else
static inline uint8x16_t lookup16(const uint8_t* t, uint8x16_t x)
{
	uint8x8x2_t table = { { vld1_u8(t), vld1_u8(t + 8) } };
	return vcombine_u8(vtbl2_u8(table, vget_low_u8(x)), vtbl2_u8(table, vget_high_u8(x)));
}
#define TABLE lookup16
#endif
#include "middle_paths.h"
#endif

#if defined(ZMASH_X86)
static inline SSE41 Bytes match_prices(const uint8_t* prices, const uint16_t* d, Bytes length)
{
	__m128i one = _mm_set1_epi16(1);
	__m128i a = _mm_sub_epi16(_mm_loadu_si128((const __m128i*)d), one);
	__m128i b = _mm_sub_epi16(_mm_loadu_si128((const __m128i*)(d + 8)), one);
	__m128i index = _mm_packus_epi16(symbols8(a), symbols8(b));
	index = _mm_andnot_si128(_mm_cmpeq_epi8(length, _mm_setzero_si128()), index);
	__m128i low = _mm_loadu_si128((const __m128i*)prices);
	__m128i high = _mm_loadu_si128((const __m128i*)(prices + 16));
	return _mm_blendv_epi8(_mm_shuffle_epi8(low, index), _mm_shuffle_epi8(high, index),
		_mm_slli_epi16(index, 3));
}
#elif defined(ZMASH_NEON)
static inline Bytes match_prices(const uint8_t* prices, const uint16_t* d, Bytes length)
{
	uint16x8_t one = vdupq_n_u16(1);
	uint16x8_t a = vsubq_u16(vld1q_u16(d), one);
	uint16x8_t b = vsubq_u16(vld1q_u16(d + 8), one);
	Bytes index = vcombine_u8(symbols8(a), symbols8(b));
	index = vbicq_u8(index, vceqq_u8(length, vdupq_n_u8(0)));
#if defined(__aarch64__)
	uint8x16x2_t table = { { vld1q_u8(prices), vld1q_u8(prices + 16) } };
	return vqtbl2q_u8(table, index);
#else
	uint8x8x4_t table = { { vld1_u8(prices), vld1_u8(prices + 8),
		vld1_u8(prices + 16), vld1_u8(prices + 24) } };
	return vcombine_u8(vtbl4_u8(table, vget_low_u8(index)), vtbl4_u8(table, vget_high_u8(index)));
#endif
}
#endif

#if defined(ZMASH_X86) || defined(ZMASH_NEON)
/* Compute the prices in input order. Turn 16 columns of 16 bytes at
 * a time into rows so the path search can advance all lanes together. */
#if defined(ZMASH_X86)
SSE41
#endif
static void simd_prices(struct middle* m, const uint8_t* data, unsigned size, unsigned lanes)
{
	struct finder* f = &m->search.finder;
	struct paths* p = &f->paths;
	uint8_t* literals = f->scratch.literals;
	for (unsigned i = 0; i < size; ++i)
		literals[i] = m->prices.literal[data[i]];
	unsigned padded = ((lanes + 15) & ~15U) * ROWS;
	memset(literals + size, m->prices.best, padded - size);
	for (unsigned lane = 0; lane < lanes; lane += 16) {
		for (unsigned row = 0; row < ROWS; row += 16) {
			Bytes front[16], length[16], price[16], lit[16];
			for (unsigned j = 0; j < 16; ++j) {
				unsigned i = (lane + j) * ROWS + row;
				memcpy(&front[j], f->front + i, 16);
				memcpy(&lit[j], literals + i, 16);
				memcpy(&length[j], f->length + i, 16);
#if defined(ZMASH_X86)
				length[j] = _mm_subs_epu8(length[j], _mm_set1_epi8(2));
#else
				length[j] = vqsubq_u8(length[j], vdupq_n_u8(2));
#endif
				price[j] = match_prices(m->prices.offset, f->distance + i, length[j]);
			}
			transpose16(front);
			transpose16(length);
			transpose16(price);
			transpose16(lit);
			for (unsigned j = 0; j < 16; ++j) {
				memcpy(p->front[row + j] + lane, &front[j], 16);
				memcpy(p->length[row + j] + lane, &length[j], 16);
				memcpy(p->price[row + j] + lane, &price[j], 16);
				memcpy(p->literal[row + j] + lane, &lit[j], 16);
			}
		}
	}
}
#endif

#if !defined(ZMASH_NEON)
static void scalar_prices(struct middle* m, const uint8_t* data, unsigned size, unsigned lanes)
{
	struct finder* f = &m->search.finder;
	struct paths* p = &f->paths;
	for (unsigned i = 0; i < lanes * ROWS; ++i) {
		unsigned r = i % ROWS, l = i / ROWS;
		unsigned symbol = f->length[i] >= 3 ? distance_symbol(f->distance[i]) : 0;
		p->literal[r][l] = i < size ? m->prices.literal[data[i]] : m->prices.best;
		p->length[r][l] = f->length[i] >= 3 ? f->length[i] - 2 : 0;
		p->price[r][l] = m->prices.offset[symbol];
		p->front[r][l] = f->front[i];
	}
}
#endif

/* Search independent segments in parallel, then follow the chosen edges
 * in input order. A match can extend past a segment or even the chunk. */
static unsigned parse_chunk(struct middle* m, const uint8_t* data, size_t from,
	unsigned size, unsigned limit, unsigned at, unsigned* count, size_t base)
{
	struct finder* f = &m->search.finder;
	struct paths* p = &f->paths;
	unsigned lanes = (size + ROWS - 1) / ROWS;
	long_matches(f, data, from, size, lanes * ROWS, limit);
	m->prepare(m, data, size, lanes);
	m->paths(m, lanes);
	unsigned stop = min_unsigned(lanes * ROWS, limit);
	while (at < stop) {
		unsigned code = f->scratch.codes[at];
		if (!code) {
#if defined(__GNUC__)
			/* Skip up to eight consecutive literals without stepping
			 * past the last byte of a partial chunk. */
			if (at + 8 <= stop) {
				uint64_t word = load64(f->scratch.codes + at);
				at += word ? __builtin_ctzll(word) / 8 : 8;
				continue;
			}
#endif
			++at;
			continue;
		}
		unsigned end, d;
		if (code == 255) {
			const struct candidate* c = &f->longs[p->index[at]];
			end = c->end;
			d = c->distance;
		} else {
			end = min_unsigned(at + (code & 15) + 1, limit);
			d = f->distance[at + (code >> 4)];
		}
		if (end < at + MIN_MATCH)
			break;
		struct span* span = &m->spans[(*count)++];
		span->start = from + at - base;
		span->end = from + end - base;
		span->distance = d;
		at = end;
	}
	return at > stop ? at : stop;
}

/* Compare directly in the input except where an eight-byte prefix or
 * the padded end of the final segment would fall outside the buffer. */
static const uint8_t* chunk_data(struct finder* f, const uint8_t* input,
	size_t length, size_t from, unsigned size)
{
	unsigned ahead = (size + ROWS - 1) / ROWS * ROWS + MAX_MATCH + 64;
	if (from >= WINDOW + 8 && length - from >= ahead)
		return input + from;
	unsigned back = from < WINDOW + 8 ? from : WINDOW + 8;
	unsigned n = length - from < ahead ? length - from : ahead;
	uint8_t* data = f->window + WINDOW + 8;
	memcpy(data - back, input + from - back, back + n);
	memset(data + n, 0, ahead - n);
	return data;
}

/* Returns the start of the first piece to be retried by repeats. */
static size_t compress_middle(struct middle* m, size_t base)
{
	struct queue* q = &m->queue;
	struct finder* f = &m->search.finder;
	const uint8_t* input = q->input;
	size_t size = q->size, next = base ? base : 8, at = next, useful = 0;
	unsigned count = 0, distance = 0;
	size_t origin = base > HISTORY ? base - HISTORY : 0;
	uint64_t first = load64(input + origin);
	int number = ((first | (first - UINT64_C(0x0909090909090909))) & UINT64_C(0x8080808080808080)) != 0;
	start_finder(f, base ? 65536 : size);
	m->prices.effort = 1;
	memset(m->recent, 0, sizeof(m->recent));
	m->bytes = 0;
	update_prices(m, input + origin, size - origin, number || base);

	/* After repeats, rebuild the hash tables from the preceding window.
	 * Positions and 64 KiB boundaries are relative to that history. */
	for (size_t pos = origin + 8; pos < base; ) {
		unsigned n = min_unsigned(base - pos, CHUNK);
		const uint8_t* data = chunk_data(f, input, base, pos, n);
		lookup(f, data, pos - origin, n, m->prices.effort);
		pos += n;
	}
	while (next < size && !q->enc.out.full) {
		if (distance && at - base < MAX_PIECE - CHUNK) {
			unsigned room = MAX_PIECE - CHUNK - (at - base);
			unsigned same = equal_bytes(input + at, distance, size - at < room ? size - at : room);
			if (same >= 1024) {
				if (!count)
					m->spans[count++] = (struct span){ at - base, 0, distance };
				at += same;
				m->spans[count - 1].end = at - base;
				useful = at - distance;
			}
		}
		unsigned n = min_unsigned(CHUNK, 65536 - (next - origin) % 65536);
		if (size - next < n)
			n = size - next;
		if (next + n > useful) {
			const uint8_t* data = chunk_data(f, input, size, next, n);
			lookup(f, data, next - origin, n, m->prices.effort);
			if (at < next + n) {
				unsigned limit = size - next < n + MAX_MATCH ? size - next : n + MAX_MATCH;
				at = next + parse_chunk(m, data, next, n, limit, at - next, &count, base);
				distance = count && base + m->spans[count - 1].end == next + limit
					? m->spans[count - 1].distance : 0;
			}
		}
		next += n;
		if (next == size || (next >= base && next - base > PART - CHUNK && at < size)) {
			if (!add_piece(m, count, at - base, 22, 0))
				return base;
			if (next == size)
				break;
			int changed = q->waiting > 1 && !q->pieces[q->waiting - 1].gain;
			update_prices(m, input, size, changed);
			count = 0;
			base = at;
		}
	}
	return size;
}

/* repeats.rs. Where a token covers many bytes, try two hashes and skip
 * the interiors of matches. Retry a piece with the regular finder when
 * the gaps between matches become expensive. */
static size_t compress_repeats(struct middle* m, size_t base)
{
	struct repeats* r = &m->search.repeats;
	const uint8_t* input = m->queue.input;
	size_t size = m->queue.size;
	unsigned period = WINDOW, least = 0;
	size_t at = base > WINDOW ? base - WINDOW : 0;
	size_t covered = base + 4;
	memset(r, 0, sizeof(*r));
	while (base < size && !m->queue.enc.out.full) {
		unsigned count = 0;
		size_t fixed = base;
		size_t limit = size - base > 4 * PART ? base + 4 * PART : size;
		while (size - at >= 20 && (at < covered ||
			(at - base < PART && at - base + 2048 >= 24 * count))) {
			size_t here = at;
			uint64_t sum = load64(input + here) * UINT64_C(0x9e3779b185ebca87);
			unsigned a = (sum + load64(input + here + 8) * UINT64_C(0xc2b2ae3d27d4eb4f)) >> 51;
			unsigned b = (sum >> 27) & 8191;
			unsigned d = (uint16_t)(here - r->last[0][a]);
			unsigned other = (uint16_t)(here - r->last[1][b]);
			r->before[here % WINDOW] = r->last[0][a];
			r->last[0][a] = r->last[1][b] = here;
			if (here < covered && covered - here > 4) {
				at += min_unsigned(8, covered - here - 4);
				continue;
			}
			++at;
			unsigned most = WINDOW, tries = 2, found = 0;
			size_t through = here, end = here;
			if (here < covered) {
				if (!count)
					continue;
				const struct span* last = m->spans + count - 1;
				through = base + last->start + 2;
				most = min_unsigned(WINDOW, 1024 * last->distance);
				tries = (covered - here) % 4 ? 1 : 4;
				end = covered;
			}
			while (tries) {
				if (d && d <= most && d <= through && limit - end >= MIN_MATCH &&
					!memcmp(input + end, input + end - d, MIN_MATCH)) {
					size_t to = through + equal_bytes(input + through, d, limit - through);
					if (to >= end + MIN_MATCH) {
						found = d;
						end = to;
					}
				}
				d = tries == 2 ? other : (uint16_t)(here - r->before[(here - d) % WINDOW]);
				--tries;
			}
			if (!found)
				continue;
			size_t start = through;
			while (start > fixed && start >= found + 8) {
				unsigned n = 0;
				while (n < 8 && input[start - 1 - n] == input[start - 1 - n - found])
					++n;
				start -= n;
				if (n < 8)
					break;
			}
			unsigned pos = start > fixed ? start - base : fixed - base;
			while (count) {
				if (m->spans[count - 1].start + 4 <= pos &&
					(count == 1 || m->spans[count - 2].end + 3 < pos))
					break;
				--count;
			}
			unsigned smallest = found % period ? found : period;
			unsigned failed = 0;
			while (pos + MIN_MATCH <= end - base) {
				unsigned len = min_unsigned(MAX_MATCH, end - base - pos);
				unsigned d = smallest;
				while (d < found && memcmp(input + base + pos, input + base + pos - d, len))
					d *= 2;
				d = min_unsigned(d, found);
				failed = (failed << 1) | (d == found);
				if ((failed & 7) == 7)
					period = smallest = found;
				m->spans[count++] = (struct span){ pos, pos + len, d };
				pos += len;
				if (len == MAX_MATCH)
					fixed = base + pos;
			}
			covered = base + pos;
		}
		if (size - at < 20)
			at = size;
		for (unsigned i = 1; i < count; ++i)
			m->spans[i - 1].end = min_unsigned(m->spans[i - 1].end, m->spans[i].start);
		if (!add_piece(m, count, at - base, least, 1)) {
			flush(&m->queue, 1);
			return base;
		}
		base = covered = at;
		least = 16;
	}
	return size;
}

static void middle_input(struct middle* m)
{
	m->queue.list = m->list;
#if defined(ZMASH_X86)
	int simd = __builtin_cpu_supports("sse4.1");
	m->prepare = simd ? simd_prices : scalar_prices;
	m->paths = simd ? simd_paths : scalar_paths;
#elif defined(ZMASH_NEON)
	m->prepare = simd_prices;
	m->paths = simd_paths;
#else
	m->prepare = scalar_prices;
	m->paths = scalar_paths;
#endif
	size_t at = 0;
	while (at < m->queue.size) {
		at = compress_middle(m, at);
		if (at < m->queue.size)
			at = compress_repeats(m, at);
	}
}

enum zmash_result zmash4_deflate(const unsigned char* input, size_t len,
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
	struct queue* q = malloc(len <= SMALL ? sizeof(struct small) : sizeof(struct middle));
	if (!q)
		return ZMASH_NO_MEMORY;
	/* The lists, spans and candidate buffers are filled as we go.
	 * Clear the state and the padding read by the last SIMD group. */
	memset(q, 0, sizeof(*q));
	if (len <= SMALL) {
		struct small* s = (struct small*)q;
		memset(s->hash, 0, sizeof(s->hash));
	} else {
		struct middle* m = (struct middle*)q;
		struct finder* f = &m->search.finder;
		memset(&m->prices, 0, sizeof(m->prices));
		memset(f->distance, 0, sizeof(f->distance));
		memset(f->length, 0, sizeof(f->length));
		memset(f->front, 0, sizeof(f->front));
		memset(&f->paths, 0, sizeof(f->paths));
	}
	q->price = 500;
	q->input = input;
	q->size = len;
	q->enc.out.data = output;
	q->enc.out.capacity = *size;
	zmash_init_tables(&q->enc);
	if (len <= SMALL)
		small_input((struct small*)q);
	else
		middle_input((struct middle*)q);
	zmash_align_byte(&q->enc.out);
	enum zmash_result result = q->enc.out.full ? ZMASH_NO_SPACE : ZMASH_OK;
	if (result == ZMASH_OK)
		*size = q->enc.out.size;
	free(q);
	return result;
}
