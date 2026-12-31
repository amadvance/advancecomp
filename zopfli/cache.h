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

#ifndef ZOPFLI_CACHE_H_
#define ZOPFLI_CACHE_H_

#include "util.h"

/* Each new longest match supplies the nearest distance for all lengths
after the previous match up to and including this one. Encode lengths
3..258 as 0..255. The first entry contains the number of entries following
it for this position. Distance zero denotes a literal-only position. */
typedef struct ZopfliMatch {
  unsigned short dist;
  unsigned char length;
  unsigned char extra;
} ZopfliMatch;

#define ZOPFLI_MAX_RANGES (ZOPFLI_MAX_MATCH - ZOPFLI_MIN_MATCH + 1)

/* A sequential stream of ranges, read in the same order on every pass.
The long repetition shortcut is recorded as a separate entry (0, 1, 0). */
typedef struct ZopfliLongestMatchCache {
  ZopfliMatch* matches;
  size_t capacity;
} ZopfliLongestMatchCache;

void ZopfliInitCache(size_t blocksize, ZopfliLongestMatchCache* lmc);
void ZopfliCleanCache(ZopfliLongestMatchCache* lmc);

#endif  /* ZOPFLI_CACHE_H_ */
