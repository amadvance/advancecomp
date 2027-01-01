/*
 * zmash level 9. Copyright (c) 2026 Parker Loflin. MIT, see COPYING.
 * Find the nearest match of each length from 3 to 16. The operations
 * on groups of positions are defined by the including file.
 */
static void LOOKUP(struct passes* p, size_t from, unsigned size, unsigned bits,
	const uint8_t* sizes)
{
	struct set* table = p->tables;
	unsigned prefix = from ? LONGEST : 0;
	const uint8_t* bytes = p->queue.input + from - prefix;
	unsigned end = prefix + size;
	memset(p->hash, 0, (end + 4 + AHEAD) * sizeof(*p->hash));
	for (unsigned k = 0; k < LONGEST; ++k) {
		/* Extend all hashes by one byte, padding the region with zeros. */
		unsigned i = 0;
		for (; i + k + 16 <= end; i += 16)
			HASH16(p->hash + i, bytes + i + k);
		for (; i < end; ++i) {
			unsigned byte = i + k < end ? bytes[i + k] : 0;
			p->hash[i] = (p->hash[i] + byte) * HASH;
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
		for (i = start; i < stop; i += 4) {
			uint32_t pos = (uint32_t)from + i - prefix + WINDOW + 1 + LONGEST;
			uint16_t off[4];
#if defined(__GNUC__)
			for (unsigned j = 0; j < 4; ++j)
				__builtin_prefetch(&table[p->hash[i + AHEAD + j] >> shift], 1);
#endif
			PUSH4(table, shift, p->hash + i, pos, off);
			if (i >= prefix || k == LONGEST - 1) {
				memcpy(row + i - prefix, off, sizeof(off));
			} else {
				for (unsigned j = 0; j < 4; ++j)
					if (i + j >= prefix)
						row[i + j - prefix] = off[j];
			}
		}
		if (stop == end)
			row[size] = UINT16_MAX;
		table += 32U << (bits + sizes[k]);
	}
}

/* A match of length k+1 also matches k bytes at this and the following
 * position. If the two distances differ, check the missing end byte or
 * fall back to the next longer table. Go backwards in small blocks, to
 * keep all the lengths of a block in the cache. */
static void FILL_ROWS(struct passes* p, size_t from, unsigned size, const uint8_t* sizes)
{
	const uint8_t* input = p->queue.input;
	for (unsigned end = size; end; ) {
		unsigned start = (end - 1) / BLOCK * BLOCK;
		for (unsigned k = MIN_MATCH; k < LONGEST - 1; ++k) {
			unsigned next = k;
			while (!sizes[next])
				++next;
			const uint16_t* prev = offsets(p, k - MIN_MATCH);
			const uint16_t* more = offsets(p, next + 1 - MIN_MATCH);
			uint16_t* row = offsets(p, k + 1 - MIN_MATCH);
			for (unsigned i = start; i < end; i += 8) {
				unsigned differs = MERGE8(prev + i, more + i, row + i);
				if (next == k)
					continue;
				if (end - i < 8)
					differs &= (1U << (end - i)) - 1;
				while (differs) {
					unsigned j = log2_floor(differs);
					differs ^= 1U << j;
					unsigned a = prev[i + j], b = prev[i + j + 1];
					unsigned far = a > b ? a : b;
					unsigned extra = a > b ? k : 0;
					size_t at = from + i + j;
					if (extra < p->queue.size - at && at + extra > far &&
						input[at + extra] == input[at + extra - far - 1])
						row[i + j] = far;
				}
			}
			/* The last group may have written here. */
			if (end == size)
				row[size] = UINT16_MAX;
		}
		for (unsigned i = start; i < end; i += 16)
			SYMBOLS16(p, i);
		end = start;
	}
}
#undef LOOKUP
#undef FILL_ROWS
#undef HASH16
#undef PUSH4
#undef MERGE8
#undef SYMBOLS16
