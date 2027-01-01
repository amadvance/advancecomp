/*
 * zmash level 4. Copyright (c) 2026 Parker Loflin. MIT, see COPYING.
 * One independent 256-byte segment per lane. Compute the best gain
 * backwards and normalize every 16 rows to keep all gains in a byte.
 * This template is also the scalar implementation for CPUs without SIMD.
 */
static void PATHS(struct middle* m, unsigned lanes)
{
	struct finder* f = &m->search.finder;
	struct paths* p = &f->paths;
	const struct prices* prices = &m->prices;
	const V zero = VAL(0), one = VAL(1), middle = VAL(MID);
	const V best = VAL(prices->best), average = VAL(prices->average);
	for (unsigned lane = 0; lane < lanes; lane += WIDTH) {
		V most = zero, old = zero, front = zero;
		V extended = zero, remaining = zero;
		for (unsigned i = 0; i < TILE; ++i)
			STORE(p->gain[ROWS + i] + lane, VAL(MID - (15 - i) * prices->above));
		for (unsigned tile = ROWS / TILE; tile-- > 0; ) {
			for (unsigned l = lane; l < lane + WIDTH; ++l)
				if (p->event[tile][l])
					events(m, tile, l);
			V highest = zero;
			for (unsigned r = TILE; r-- > 0; ) {
				unsigned row = tile * TILE + r;
				V literal = MAX(MINUS(LOAD(p->gain[row + 1] + lane), LOAD(p->literal[row] + lane)), one);
				V len = LOAD(p->length[row] + lane);
				V gain = zero, kind = zero;
				/* On equal gains prefer the shorter new match. */
				for (unsigned i = 6; i-- > 0; ) {
					V loss = TABLE(prices->loss[i], len);
					V value = MINUS(LOAD(p->gain[row + i + 3] + lane), loss);
					gain = MAX(gain, value);
					kind = SELECT(EQ(gain, value), VAL(i + 2), kind);
				}
				gain = MINUS(gain, LOAD(p->price[row] + lane));
				/* The high nibble counts how far ahead the match was
				 * found. The low nibble holds its length minus one. */
				old = ADD(old, VAL(17));
				V more = TABLE(prices->more, AND(old, VAL(15)));
				V previous = AND(MINUS(PLUS(most, more), VAL(16)), SIGN(front));
				V now = MAX(previous, gain);
				V fresh = EQ(now, gain);
				V code = SELECT(fresh, kind, old);
				V value = MAX(literal, now);
				code = AND(code, EQ(value, now));
				front = ADD(front, front);
				V take = OR(fresh, EQ(SIGN(front), zero));
				most = SELECT(take, gain, previous);
				old = SELECT(take, kind, old);
				front = SELECT(take, LOAD(p->front[row] + lane), front);

				V active = EQ(remaining, zero);
				extended = OR(SELECT(active, zero, PLUS(extended, average)), LOAD(p->long_gain[r] + lane));
				remaining = OR(MINUS(remaining, one), LOAD(p->long_len[r] + lane));
				STORE(p->long_gain[r] + lane, zero);
				STORE(p->long_len[r] + lane, zero);
				value = MAX(value, extended);
				code = OR(code, EQ(value, extended));
#if WIDTH == 1
				f->scratch.codes[lane * ROWS + row] = code;
#else
				STORE(p->codes[row] + lane, code);
#endif
				value = PLUS(value, best);
				highest = MAX(highest, value);
				STORE(p->gain[row] + lane, value);
			}
			STORE(p->highest[tile] + lane, highest);
			V up = MINUS(middle, highest), down = MINUS(highest, middle);
			most = MINUS(PLUS(most, up), down);
			extended = MINUS(PLUS(extended, up), down);
			for (unsigned r = 0; r < TILE; ++r) {
				uint8_t* row = p->gain[tile * TILE + r] + lane;
				STORE(row, MINUS(PLUS(LOAD(row), up), down));
			}
		}
#if WIDTH == 16
		/* Return the selected steps to input order before walking
		 * the path. Price lookup no longer needs the scratch space. */
		for (unsigned row = 0; row < ROWS; row += 16) {
			Bytes codes[16];
			for (unsigned j = 0; j < 16; ++j)
				codes[j] = LOAD(p->codes[row + j] + lane);
			transpose16(codes);
			for (unsigned j = 0; j < 16; ++j)
				STORE(f->scratch.codes + (lane + j) * ROWS + row, codes[j]);
		}
#endif
	}
}
#undef PATHS
#undef WIDTH
#undef V
#undef VAL
#undef LOAD
#undef STORE
#undef ADD
#undef PLUS
#undef MINUS
#undef MAX
#undef AND
#undef OR
#undef EQ
#undef SIGN
#undef SELECT
#undef TABLE
