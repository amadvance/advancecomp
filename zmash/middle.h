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

struct span {
	uint32_t start, end, distance;
};

unsigned zmash_lengths(const uint32_t* counts, unsigned n, uint8_t* lens, unsigned* total);
void zmash_add_group(struct queue* q, const struct span* spans, unsigned count, unsigned bytes);

#endif
