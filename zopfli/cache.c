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

#include "cache.h"

void ZopfliInitCache(size_t blocksize, ZopfliLongestMatchCache* lmc) {
  lmc->matches = 0;
  lmc->capacity = 0;
#if defined(ZOPFLI_LONGEST_MATCH_CACHE) && ZOPFLI_CACHE_LENGTH > 0
  /* Leave room for one complete position, including a possible shortcut.
  On allocation failure or a full cache, parsing continues without it. */
  if (blocksize && blocksize <=
      ((size_t)-1 / sizeof(ZopfliMatch) - ZOPFLI_MAX_RANGES - 1) /
      ZOPFLI_CACHE_LENGTH) {
    lmc->capacity = blocksize * ZOPFLI_CACHE_LENGTH + ZOPFLI_MAX_RANGES + 1;
    lmc->matches = (ZopfliMatch*)malloc(lmc->capacity * sizeof(ZopfliMatch));
  }
#else
  (void)blocksize;
#endif
}

void ZopfliCleanCache(ZopfliLongestMatchCache* lmc) {
  free(lmc->matches);
  lmc->matches = 0;
  lmc->capacity = 0;
}
