/*
Copyright 2011 Google Inc. All Rights Reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

Author: lode.vandevenne@gmail.com (Lode Vandevenne)
Author: jyrki.alakuijala@gmail.com (Jyrki Alakuijala)
*/

#include "squeeze.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "blocksplitter.h"
#include "deflate.h"
#include "symbols.h"
#include "tree.h"
#include "util.h"

#ifdef ZOPFLI_SSE2
#include <emmintrin.h>
#elif defined(ZOPFLI_NEON)
#include <arm_neon.h>
#endif

typedef struct SymbolStats {
  /* The literal and length symbols. */
  size_t litlens[ZOPFLI_NUM_LL];
  /* The 32 unique dist symbols, not the 32768 possible dists. */
  size_t dists[ZOPFLI_NUM_D];

  /* Length of each lit/len symbol in bits. */
  double ll_symbols[ZOPFLI_NUM_LL];
  /* Length of each dist symbol in bits. */
  double d_symbols[ZOPFLI_NUM_D];
} SymbolStats;

/* Sets everything to 0. */
static void InitStats(SymbolStats* stats) {
  memset(stats->litlens, 0, ZOPFLI_NUM_LL * sizeof(stats->litlens[0]));
  memset(stats->dists, 0, ZOPFLI_NUM_D * sizeof(stats->dists[0]));

  memset(stats->ll_symbols, 0, ZOPFLI_NUM_LL * sizeof(stats->ll_symbols[0]));
  memset(stats->d_symbols, 0, ZOPFLI_NUM_D * sizeof(stats->d_symbols[0]));
}

static void CopyStats(SymbolStats* source, SymbolStats* dest) {
  memcpy(dest->litlens, source->litlens,
         ZOPFLI_NUM_LL * sizeof(dest->litlens[0]));
  memcpy(dest->dists, source->dists, ZOPFLI_NUM_D * sizeof(dest->dists[0]));

  memcpy(dest->ll_symbols, source->ll_symbols,
         ZOPFLI_NUM_LL * sizeof(dest->ll_symbols[0]));
  memcpy(dest->d_symbols, source->d_symbols,
         ZOPFLI_NUM_D * sizeof(dest->d_symbols[0]));
}

/* Adds the bit lengths. */
static void AddWeighedStatFreqs(const SymbolStats* stats1, double w1,
                                const SymbolStats* stats2, double w2,
                                SymbolStats* result) {
  size_t i;
  for (i = 0; i < ZOPFLI_NUM_LL; i++) {
    result->litlens[i] =
        (size_t) (stats1->litlens[i] * w1 + stats2->litlens[i] * w2);
  }
  for (i = 0; i < ZOPFLI_NUM_D; i++) {
    result->dists[i] =
        (size_t) (stats1->dists[i] * w1 + stats2->dists[i] * w2);
  }
  result->litlens[256] = 1;  /* End symbol. */
}

typedef struct RanState {
  unsigned int m_w, m_z;
} RanState;

static void InitRanState(RanState* state) {
  state->m_w = 1;
  state->m_z = 2;
}

/* Get random number: "Multiply-With-Carry" generator of G. Marsaglia */
static unsigned int Ran(RanState* state) {
  state->m_z = 36969 * (state->m_z & 65535) + (state->m_z >> 16);
  state->m_w = 18000 * (state->m_w & 65535) + (state->m_w >> 16);
  return (state->m_z << 16) + state->m_w;  /* 32-bit result. */
}

static void RandomizeFreqs(RanState* state, size_t* freqs, int n) {
  int i;
  for (i = 0; i < n; i++) {
    if ((Ran(state) >> 4) % 3 == 0) freqs[i] = freqs[Ran(state) % n];
  }
}

static void RandomizeStatFreqs(RanState* state, SymbolStats* stats) {
  RandomizeFreqs(state, stats->litlens, ZOPFLI_NUM_LL);
  RandomizeFreqs(state, stats->dists, ZOPFLI_NUM_D);
  stats->litlens[256] = 1;  /* End symbol. */
}

static void ClearStatFreqs(SymbolStats* stats) {
  size_t i;
  for (i = 0; i < ZOPFLI_NUM_LL; i++) stats->litlens[i] = 0;
  for (i = 0; i < ZOPFLI_NUM_D; i++) stats->dists[i] = 0;
}

/* A length/distance symbol pair always has the same cost within one
iteration. Keep the original addition order and double precision. A null
statistics pointer selects the fixed tree. */
typedef struct CostModel {
  double literal[256];
  double match[30][29];
} CostModel;

static void InitCosts(const SymbolStats* stats, CostModel* model) {
  unsigned i, d;
  for (i = 0; i < 256; i++) {
    model->literal[i] = stats ? stats->ll_symbols[i] : (i <= 143 ? 8 : 9);
  }
  for (d = 0; d < 30; d++) {
    unsigned dbits = ZopfliGetDistSymbolExtraBits(d);
    double dcost = stats ? stats->d_symbols[d] : 5;
    for (i = 0; i < 29; i++) {
      unsigned symbol = i + 257;
      unsigned lbits = ZopfliGetLengthSymbolExtraBits(symbol);
      double lcost = stats ? stats->ll_symbols[symbol] : (symbol <= 279 ? 7 : 8);
      model->match[d][i] = lbits + dbits + lcost + dcost;
    }
  }
}

/* Best incoming edge at each byte offset. A literal has distance zero. */
typedef struct PathStep {
  unsigned short length;
  unsigned short dist;
} PathStep;

static inline void UpdateCost(unsigned k, unsigned dist, double cost,
                              float* costs, PathStep* steps) {
  if (cost < costs[k]) {
    costs[k] = cost;
    steps[k].length = k;
    steps[k].dist = dist;
  }
}

#if defined(ZOPFLI_SSE2) || defined(ZOPFLI_NEON)
/* Starting at length 35, aligned groups of eight lengths have the same
symbol and price. Length 258 has its own symbol and must stay scalar. */
#ifdef ZOPFLI_SSE2
__attribute__((target("sse2")))
#endif
static unsigned UpdateLongMatches(unsigned k, unsigned limit, unsigned dist,
                                  const double* prices, float* costs,
                                  PathStep* steps) {
  unsigned start = k < 35 ? 35 : 35 + ((k - 35 + 7) & ~7u);
  unsigned end = limit == ZOPFLI_MAX_MATCH ? limit - 1 : limit;
  for (; k < start; k++) {
    UpdateCost(k, dist, prices[ZopfliGetLengthSymbol(k) - 257] + costs[0],
               costs, steps);
  }
  for (; k + 7 <= end; k += 8) {
    double cost = prices[ZopfliGetLengthSymbol(k) - 257] + costs[0];
    unsigned i;
#ifdef ZOPFLI_SSE2
    __m128 old = _mm_max_ps(_mm_loadu_ps(costs + k),
                            _mm_loadu_ps(costs + k + 4));
    /* A rounded tie may still improve the cost in double precision. */
    if (!_mm_movemask_ps(_mm_cmpge_ps(old, _mm_set1_ps((float)cost)))) continue;
#else
    float32x4_t old = vmaxq_f32(vld1q_f32(costs + k), vld1q_f32(costs + k + 4));
    float32x2_t pair = vmax_f32(vget_low_f32(old), vget_high_f32(old));
    if (vget_lane_f32(vpmax_f32(pair, pair), 0) <= cost) continue;
#endif
    for (i = k; i < k + 8; i++) UpdateCost(i, dist, cost, costs, steps);
  }
  return k;
}
#endif

/* Store the shortcut together with the ranges for the next position.
This preserves the original hash update order on the first pass. */
static void FindMatches(ZopfliBlockState* s, ZopfliHash* h,
                        const unsigned char* in, size_t instart, size_t inend,
                        size_t i, ZopfliMatch* matches) {
  unsigned short length, dist;
  ZopfliUpdateHash(in, i, inend, h);
#ifdef ZOPFLI_SHORTCUT_LONG_REPETITIONS
  if (h->same[i & ZOPFLI_WINDOW_MASK] > ZOPFLI_MAX_MATCH * 2 &&
      i - instart > ZOPFLI_MAX_MATCH + 1 &&
      inend - i > ZOPFLI_MAX_MATCH * 2 + 1 &&
      h->same[(i - ZOPFLI_MAX_MATCH) & ZOPFLI_WINDOW_MASK] > ZOPFLI_MAX_MATCH) {
    unsigned k;
    matches->dist = 0;
    matches->length = 1;
    matches->extra = 0;
    matches++;
    for (k = 0; k < ZOPFLI_MAX_MATCH; k++) ZopfliUpdateHash(in, ++i, inend, h);
  }
#else
  (void)instart;
#endif
  ZopfliFindLongestMatch(s, h, in, i, inend, ZOPFLI_MAX_MATCH, matches,
                         &dist, &length);
}

/* Find the cheapest incoming edge for every byte. Only the costs change
between passes. On the first pass, save each position's ranges as we go.
If the cache fills up, use scratch space and redo the search on later passes. */
static void GetBestLengths(ZopfliBlockState* s, const unsigned char* in,
                           size_t instart, size_t inend, int reuse,
                           const SymbolStats* stats,
                           PathStep* steps, ZopfliHash* h, float* costs) {
  size_t blocksize = inend - instart;
  size_t i;
  CostModel model;
  ZopfliMatch scratch[ZOPFLI_MAX_RANGES + 1];
  ZopfliMatch* next = s->lmc.matches;

  if (instart == inend) return;
  InitCosts(stats, &model);
  if (!next) reuse = 0;
  if (!reuse) {
    size_t windowstart = instart > ZOPFLI_WINDOW_SIZE
        ? instart - ZOPFLI_WINDOW_SIZE : 0;
    ZopfliResetHash(ZOPFLI_WINDOW_SIZE, h);
    ZopfliWarmupHash(in, windowstart, inend, h);
    for (i = windowstart; i < instart; i++) ZopfliUpdateHash(in, i, inend, h);
  }

  for (i = 1; i <= blocksize; i++) costs[i] = ZOPFLI_LARGE_FLOAT;
  costs[0] = 0;
  for (i = instart; i < inend; i++) {
    size_t j = i - instart;
    unsigned k, r;
    double literal;
    ZopfliMatch* matches;

    if (!reuse) {
      if (next && (size_t)(next - s->lmc.matches) + ZOPFLI_MAX_RANGES + 1 >
                  s->lmc.capacity) {
        ZopfliCleanCache(&s->lmc);
        next = 0;
      }
      FindMatches(s, h, in, instart, inend, i, next ? next : scratch);
    }
    matches = next ? next : scratch;
#ifdef ZOPFLI_SHORTCUT_LONG_REPETITIONS
    if (!matches->dist && matches->length) {
      double symbolcost = model.match[0][28];
      for (k = 0; k < ZOPFLI_MAX_MATCH; k++, i++, j++) {
        costs[j + ZOPFLI_MAX_MATCH] = costs[j] + symbolcost;
        steps[j + ZOPFLI_MAX_MATCH].length = ZOPFLI_MAX_MATCH;
        steps[j + ZOPFLI_MAX_MATCH].dist = 1;
      }
      matches++;
    }
#endif
    if (next) next = matches + matches->extra + 1;

    literal = model.literal[in[i]] + costs[j];
    if (literal < costs[j + 1]) {
      costs[j + 1] = literal;
      steps[j + 1].length = 1;
      steps[j + 1].dist = 0;
    }
    if (!matches->dist) continue;

    k = ZOPFLI_MIN_MATCH;
    for (r = 0; r <= matches->extra; r++) {
      unsigned limit = matches[r].length + ZOPFLI_MIN_MATCH;
      unsigned dist = matches[r].dist;
      const double* prices = model.match[ZopfliGetDistSymbol(dist)];
#if defined(ZOPFLI_SSE2) || defined(ZOPFLI_NEON)
      if (limit >= 42 && limit - k >= 15
#if defined(ZOPFLI_SSE2) && !defined(__SSE2__)
          && __builtin_cpu_supports("sse2")
#endif
      ) {
        k = UpdateLongMatches(k, limit, dist, prices, costs + j, steps + j);
      }
#endif
      for (; k <= limit; k++) {
        double cost = prices[ZopfliGetLengthSymbol(k) - 257] + costs[j];
        UpdateCost(k, dist, cost, costs + j, steps + j);
      }
    }
  }
  assert(costs[blocksize] >= 0);
  assert(costs[blocksize] < ZOPFLI_LARGE_FLOAT);
}

/* Compact the chosen edges into the tail of steps. Each edge moves back
at least one byte, so this cannot overwrite an unread predecessor. */
static void FollowPath(const unsigned char* in, size_t instart, size_t inend,
                       PathStep* steps, ZopfliLZ77Store* store) {
  size_t size = inend - instart;
  size_t index = size, first = size;
  size_t pos = instart;
  while (index) {
    PathStep step = steps[index];
    assert(step.length && step.length <= index);
    steps[first--] = step;
    index -= step.length;
  }
  for (index = first + 1; index <= size; index++) {
    PathStep step = steps[index];
    if (step.dist) {
      ZopfliVerifyLenDist(in, inend, pos, step.dist, step.length);
    }
    ZopfliStoreLitLenDist(step.dist ? step.length : in[pos], step.dist,
                           pos, store);
    pos += step.length;
  }
  assert(pos == inend);
}

/* Calculates the entropy of the statistics */
static void CalculateStatistics(SymbolStats* stats) {
  ZopfliCalculateEntropy(stats->litlens, ZOPFLI_NUM_LL, stats->ll_symbols);
  ZopfliCalculateEntropy(stats->dists, ZOPFLI_NUM_D, stats->d_symbols);
}

/* Appends the symbol statistics from the store. */
static void GetStatistics(const ZopfliLZ77Store* store, SymbolStats* stats) {
  size_t i;
  for (i = 0; i < store->size; i++) {
    if (store->dists[i] == 0) {
      stats->litlens[store->litlens[i]]++;
    } else {
      stats->litlens[ZopfliGetLengthSymbol(store->litlens[i])]++;
      stats->dists[ZopfliGetDistSymbol(store->dists[i])]++;
    }
  }
  stats->litlens[256] = 1;  /* End symbol. */

  CalculateStatistics(stats);
}

void ZopfliLZ77Optimal(ZopfliBlockState *s,
                       const unsigned char* in, size_t instart, size_t inend,
                       int numiterations,
                       ZopfliLZ77Store* store) {
  size_t blocksize = inend - instart;
  PathStep* steps = (PathStep*)malloc(sizeof(*steps) * (blocksize + 1));
  ZopfliLZ77Store currentstore;
  ZopfliHash hash;
  ZopfliHash* h = &hash;
  SymbolStats stats, beststats, laststats;
  int i;
  float* costs = (float*)malloc(sizeof(float) * (blocksize + 1));
  double cost;
  double bestcost = ZOPFLI_LARGE_FLOAT;
  double lastcost = 0;
  /* Try randomizing the costs a bit once the size stabilizes. */
  RanState ran_state;
  int lastrandomstep = -1;

  if (!costs) exit(-1); /* Allocation failed. */
  if (!steps) exit(-1); /* Allocation failed. */

  InitRanState(&ran_state);
  InitStats(&stats);
  ZopfliInitLZ77Store(in, &currentstore);
  ZopfliAllocHash(ZOPFLI_WINDOW_SIZE, h);

  /* Do regular deflate, then loop multiple shortest path runs, each time using
  the statistics of the previous run. */

  /* Initial run. */
  ZopfliLZ77Greedy(s, in, instart, inend, &currentstore, h);
  GetStatistics(&currentstore, &stats);

  /* Repeat statistics with each time the cost model from the previous stat
  run. */
  for (i = 0; i < numiterations; i++) {
    ZopfliCleanLZ77Store(&currentstore);
    ZopfliInitLZ77Store(in, &currentstore);
    GetBestLengths(s, in, instart, inend, i != 0, &stats, steps, h, costs);
    FollowPath(in, instart, inend, steps, &currentstore);
    cost = ZopfliCalculateBlockSize(&currentstore, 0, currentstore.size, 2);
    if (s->options->verbose_more || (s->options->verbose && cost < bestcost)) {
      fprintf(stderr, "Iteration %d: %d bit\n", i, (int) cost);
    }
    if (cost < bestcost) {
      /* Copy to the output store. */
      ZopfliCopyLZ77Store(&currentstore, store);
      CopyStats(&stats, &beststats);
      bestcost = cost;
    }
    CopyStats(&stats, &laststats);
    ClearStatFreqs(&stats);
    GetStatistics(&currentstore, &stats);
    if (lastrandomstep != -1) {
      /* This makes it converge slower but better. Do it only once the
      randomness kicks in so that if the user does few iterations, it gives a
      better result sooner. */
      AddWeighedStatFreqs(&stats, 1.0, &laststats, 0.5, &stats);
      CalculateStatistics(&stats);
    }
    if (i > 5 && cost == lastcost) {
      CopyStats(&beststats, &stats);
      RandomizeStatFreqs(&ran_state, &stats);
      CalculateStatistics(&stats);
      lastrandomstep = i;
    }
    lastcost = cost;
  }

  free(steps);
  free(costs);
  ZopfliCleanLZ77Store(&currentstore);
  ZopfliCleanHash(h);
}

void ZopfliLZ77OptimalFixed(ZopfliBlockState *s,
                            const unsigned char* in,
                            size_t instart, size_t inend,
                            ZopfliLZ77Store* store)
{
  size_t blocksize = inend - instart;
  PathStep* steps = (PathStep*)malloc(sizeof(*steps) * (blocksize + 1));
  ZopfliHash hash;
  ZopfliHash* h = &hash;
  float* costs = (float*)malloc(sizeof(float) * (blocksize + 1));

  if (!costs) exit(-1); /* Allocation failed. */
  if (!steps) exit(-1); /* Allocation failed. */

  ZopfliAllocHash(ZOPFLI_WINDOW_SIZE, h);

  s->blockstart = instart;
  s->blockend = inend;

  /* Shortest path for fixed tree This one should give the shortest possible
  result for fixed tree, no repeated runs are needed since the tree is known. */
  GetBestLengths(s, in, instart, inend, 0, 0, steps, h, costs);
  FollowPath(in, instart, inend, steps, store);

  free(steps);
  free(costs);
  ZopfliCleanHash(h);
}
