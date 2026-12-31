/*
 * zmash level 10. Copyright (c) 2026 Parker Loflin. MIT, see COPYING.
 *
 * One lane per path. Included once for NEON or twice for x86, with
 * different implementations of the wrapping minimum for SSE2 and SSE4.1.
 */
static void PATHS(struct best* b, const uint8_t* bytes, unsigned from, unsigned end, int blocks)
{
	const Vec mask = SPLAT(-(1 << COST));
	for (unsigned at = end; at-- > from; ) {
		unsigned name = at % PLACES;
		unsigned ahead = min_unsigned(at + MIN_MATCH, end) % PLACES;
		Vec shorter = ADD(load_row(b->least[ahead][0]), SPLAT(1 << 30));
		Vec cost = shorter;
		for (unsigned i = b->option_end[at]; i < b->option_end[at + 1]; ++i) {
			uint32_t option = b->options[i];
			unsigned length = option >> 23;
			unsigned offset = (option >> 15) & 31;
			unsigned place = (at + MIN_MATCH + length) % PLACES;
			unsigned level = (option >> 20) & 7;
			Vec price = ADD(load_row(b->least[place][level]), load_row(b->prices[SYMBOLS + length]));
			shorter = LESS(shorter, price);
			cost = LESS(cost, ADD(shorter, load_row(b->prices[OFFSETS + offset])));
		}

		Vec literal = ADD(load_row(b->least[(at + 1) % PLACES][0]), load_row(b->prices[bytes[at]]));
		cost = LESS(cost, literal);
		Vec slot = SPLAT(name);
		if (blocks) {
			/* Compare adjacent lanes, then the two pairs. All lanes
			 * now have the cheapest way to start a block here. */
			Vec head = ADD(AND(cost, mask), load_row(b->heads));
			head = LESS(head, SWAP_LANES(head));
			head = LESS(head, SWAP_PAIRS(head));
			if (!at)
				b->first = (FIRST(head) >> SYMBOL) % WAYS;
			cost = LESS(cost, ADD(head, slot));
		}

		save_steps(b->steps[at], AND(cost, SPLAT((1 << COST) - 1)));
		cost = OR(AND(cost, mask), slot);
		for (unsigned i = 0; i < LEVELS; ++i) {
			store_row(b->least[name][i], cost);
			if (i + 1 < LEVELS)
				cost = LESS(cost, load_row(b->least[(at + (1U << i)) % PLACES][i]));
		}
	}
}
#undef PATHS
#undef LESS
