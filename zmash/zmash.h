/* zmash levels 4, 9 and 10. Copyright (c) 2026 Parker Loflin. MIT, see COPYING. */
#ifndef ZMASH_H
#define ZMASH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum zmash_result {
	ZMASH_OK,
	ZMASH_NO_SPACE,
	ZMASH_NO_MEMORY
};

/* The buffers must not overlap. *size is the capacity on entry and
 * the number of bytes written on success. */
enum zmash_result zmash4_deflate(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size);
enum zmash_result zmash4_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size);

/* Level 9. */
enum zmash_result zmash9_deflate(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size);
enum zmash_result zmash9_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size);

/* Level 10. */
enum zmash_result zmash_deflate(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size);
enum zmash_result zmash_zlib(const unsigned char* input, size_t len,
	unsigned char* output, size_t* size);

#ifdef __cplusplus
}
#endif
#endif
