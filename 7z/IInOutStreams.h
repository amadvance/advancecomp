#ifndef __IINOUTSTREAMS_H
#define __IINOUTSTREAMS_H

#include "Portable.h"

/*
 * Max size supported by the encoders. The match finder uses signed 32 bits
 * positions, that can go over the end of the data for the size of its buffers.
 */
const UINT32 kEncoderSizeMax = 0x7F000000;

/*
 * The sizes of the streams are unsigned, because INT is signed, and it cannot
 * represent sizes over 2 GB.
 */
class ISequentialInStream
{
	const char* data;
	UINT32 size;
public:
	ISequentialInStream(const char* Adata, UINT32 Asize) : data(Adata), size(Asize) { }

	HRESULT Read(void *aData, INT aSize, INT *aProcessedSize);
};

class ISequentialOutStream
{
	char* data;
	UINT32 size;
	bool overflow;
	UINT32 total;
public:
	ISequentialOutStream(char* Adata, UINT32 Asize) : data(Adata), size(Asize), overflow(false), total(0) { }

	bool overflow_get() const { return overflow; }
	UINT32 size_get() const { return total; }

	HRESULT Write(const void *aData, INT aSize, INT *aProcessedSize);
};

#endif
