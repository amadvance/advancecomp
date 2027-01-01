/*
 * This file is part of the Advance project.
 *
 * Copyright (C) 1999, 2000, 2001, 2002, 2003, 2004 Andrea Mazzoleni
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * In addition, as a special exception, Andrea Mazzoleni
 * gives permission to link the code of this program with
 * the MAME library (or with modified versions of MAME that use the
 * same license as MAME), and distribute linked combinations including
 * the two.  You must obey the GNU General Public License in all
 * respects for all of the code used other than MAME.  If you modify
 * this file, you may extend this exception to your version of the
 * file, but you are not obligated to do so.  If you do not wish to
 * do so, delete this exception statement from your version.

 */

#include "portable.h"

#include "mng.h"
#include "png.h"
#include "endianrw.h"
#include "error.h"

/**************************************************************************************/
/* MNG */

static unsigned char MNG_Signature[] = "\x8A\x4D\x4E\x47\x0D\x0A\x1A\x0A";

static adv_error mng_read_signature(adv_fz* f, const char** error)
{
	unsigned char signature[8];

	if (fzread(signature, 8, 1, f) != 1) {
		error_set_r(error, "Error reading the signature");
		return -1;
	}

	if (memcmp(signature, MNG_Signature, 8) != 0) {
		error_set_r(error, "Invalid MNG signature");
		return -1;
	}

	return 0;
}

/**
 * Read the MNG file signature.
 * \param f File to read.
 */
adv_error adv_mng_read_signature(adv_fz* f)
{
	return mng_read_signature(f, 0);
}

/**
 * Write the MNG file signature.
 * \param f File to write.
 * \param count Pointer at the number of bytes written. It may be 0.
 */
adv_error adv_mng_write_signature(adv_fz* f, unsigned* count)
{
	if (fzwrite(MNG_Signature, 8, 1, f) != 1) {
		error_set("Error writing the signature");
		return -1;
	}

	if (count)
		*count += 8;

	return 0;
}

/**
 * Check if the displayed frame is completely inside the working area.
 * The displayed frame is at position dat_x, dat_y of the working area,
 * and it has size frame_width x frame_height. The working area has size
 * dat_width x dat_height, and it may be larger than the frame, for example
 * when it contains a scrolling background.
 * The check is written to avoid any overflow, as all the values come from
 * the file and they may be arbitrary.
 * \return 0 if the frame is inside, -1 if not.
 */
static adv_error mng_check_position(adv_mng* mng)
{
	if (mng->dat_x < 0 || mng->dat_y < 0)
		return -1;
	if (mng->frame_width > mng->dat_width || mng->frame_height > mng->dat_height)
		return -1;
	if ((unsigned)mng->dat_x > mng->dat_width - mng->frame_width)
		return -1;
	if ((unsigned)mng->dat_y > mng->dat_height - mng->frame_height)
		return -1;
	return 0;
}

static adv_error mng_read_ihdr(adv_mng* mng, adv_fz* f, const unsigned char* ihdr, unsigned ihdr_size, const char** error)
{
	int r;
	unsigned type;
	unsigned char* data;
	unsigned size;
	unsigned long dat_size;
	unsigned bit_per_pixel;
	unsigned previous_width = mng->dat_width;
	unsigned previous_height = mng->dat_height;
	unsigned previous_pixel = mng->pixel;

	if (ihdr_size != 13) {
		error_set_r(error, "Invalid IHDR size");
		goto err;
	}

	mng->dat_width = be_uint32_read(ihdr + 0);
	mng->dat_height = be_uint32_read(ihdr + 4);

	/* zero is invalid for the PNG standard, and the unfilter functions expect at least one pixel per row */
	if (mng->dat_width == 0 || mng->dat_height == 0) {
		error_set_r(error, "Invalid image size");
		goto err;
	}

	/* here the size of the working area is known, and it's possible */
	/* to fully check the position set by DEFI, see mng_read_defi() */
	if (mng_check_position(mng) != 0) {
		error_set_r(error, "Frame not complete");
		goto err;
	}

	if (ihdr[8] == 8 && ihdr[9] == 3) { /* color type */
		mng->pixel = 1;
		bit_per_pixel = 8;
	} else if ((ihdr[8] == 1 || ihdr[8] == 2 || ihdr[8] == 4) && ihdr[9] == 3) {
		mng->pixel = 1;
		bit_per_pixel = ihdr[8]; /* convert later to a 1 byte per pixel format */
	} else if (ihdr[8] == 8 && ihdr[9] == 2) {
		mng->pixel = 3;
		bit_per_pixel = 8;
	} else if (ihdr[8] == 8 && ihdr[9] == 6) {
		mng->pixel = 4;
		bit_per_pixel = 8;
	} else {
		error_unsupported_set_r(error, "Unsupported bit depth/color type combination");
		goto err;
	}
	if (ihdr[10] != 0) { /* compression */
		error_unsupported_set_r(error, "Unsupported compression type");
		goto err;
	}
	if (ihdr[11] != 0) { /* filter */
		error_unsupported_set_r(error, "unsupported Filter type");
		goto err;
	}
	if (ihdr[12] != 0) { /* interlace */
		error_unsupported_set_r(error, "Unsupported interlace type");
		goto err;
	}

	if (!mng->dat_ptr) {
		if (UINT_MUL_OVERFLOW(mng->dat_width, mng->pixel)) {
			error_unsupported_set_r(error, "Invalid size");
			goto err;
		}
		mng->dat_line = mng->dat_width * mng->pixel + 1; /* +1 for the filter byte */

		if (mng->dat_line == 0 || UINT_MUL_OVERFLOW(mng->dat_height, mng->dat_line)) {
			error_unsupported_set_r(error, "Invalid size");
			goto err;
		}
		mng->dat_size = mng->dat_height * mng->dat_line;

		mng->dat_ptr = malloc(mng->dat_size);
	} else {
		/*
		 * Compare the dimensions and not the computed sizes, because the
		 * multiplications can overflow, and match the ones of the buffer
		 * already allocated also with a different width.
		 */
		if (mng->dat_width != previous_width
			|| mng->dat_height != previous_height
			|| mng->pixel != previous_pixel) {
			error_unsupported_set_r(error, "Unsupported size change");
			goto err;
		}
	}

	if (mng->pixel == 1) {
		if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
			goto err;

		if (type != ADV_PNG_CN_PLTE) {
			error_set_r(error, "Missing PLTE chunk");
			goto err_data;
		}

		if (size % 3 != 0 || size / 3 > 256) {
			error_set_r(error, "Invalid palette size in PLTE chunk");
			goto err_data;
		}

		mng->pal_size = size;
		memcpy(mng->pal_ptr, data, size);

		free(data);
	} else {
		mng->pal_size = 0;
	}

	if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
		goto err;

	if (type != ADV_PNG_CN_IDAT) {
		error_set_r(error, "Missing IDAT chunk");
		goto err_data;
	}

	if (bit_per_pixel == 8) {
		/* plain read */
		dat_size = mng->dat_size;
		if (uncompress(mng->dat_ptr, &dat_size, data, size) != Z_OK) {
			error_set_r(error, "Corrupt compressed data");
			goto err_data;
		}
	} else {
		unsigned long buf_line;
		unsigned long buf_size;
		unsigned long buf_expected;
		unsigned char* buf_ptr;
		unsigned char* out_ptr;
		unsigned char* in_ptr;
		unsigned y;
		unsigned pixel_per_byte = 8 / bit_per_pixel;

		/* divide the width, because multiplying it by the bits can overflow */
		buf_line = mng->dat_width / pixel_per_byte + (mng->dat_width % pixel_per_byte != 0) + 1; /* +1 for the filter byte */
		buf_expected = mng->dat_height * buf_line;
		buf_ptr = malloc(buf_expected);

		buf_size = buf_expected;
		if (uncompress(buf_ptr, &buf_size, data, size) != Z_OK) {
			free(buf_ptr);
			error_set_r(error, "Corrupt compressed data");
			goto err_data;
		}

		if (buf_size != buf_expected) {
			free(buf_ptr);
			error_set_r(error, "Corrupt compressed data");
			goto err_data;
		}

		/* PNG filters operate on packed bytes, before expanding the palette indices. */
		if (adv_png_unfilter_8(buf_line - 1, mng->dat_height, buf_ptr, buf_line) != 0) {
			free(buf_ptr);
			error_set_r(error, "Invalid filter type");
			goto err_data;
		}

		/* expand */
		out_ptr = mng->dat_ptr;
		in_ptr = buf_ptr;
		for (y = 0; y < mng->dat_height; ++y) {
			/* copy filter byte */
			*out_ptr++ = *in_ptr++;

			if (bit_per_pixel == 1) {
				unsigned count = mng->dat_width;
				while (count >= 8) {
					unsigned char m = *in_ptr++;
					out_ptr[0] = (m >> 7) & 0x1;
					out_ptr[1] = (m >> 6) & 0x1;
					out_ptr[2] = (m >> 5) & 0x1;
					out_ptr[3] = (m >> 4) & 0x1;
					out_ptr[4] = (m >> 3) & 0x1;
					out_ptr[5] = (m >> 2) & 0x1;
					out_ptr[6] = (m >> 1) & 0x1;
					out_ptr[7] = m & 0x1;
					out_ptr += 8;
					count -= 8;
				}
				if (count) {
					unsigned char m = *in_ptr++;
					while (count) {
						*out_ptr++ = (m >> 7) & 0x1;
						m <<= 1;
						--count;
					}
				}
			} else if (bit_per_pixel == 2) {
				unsigned count = mng->dat_width;
				while (count >= 4) {
					unsigned char m = *in_ptr++;
					out_ptr[0] = (m >> 6) & 0x3;
					out_ptr[1] = (m >> 4) & 0x3;
					out_ptr[2] = (m >> 2) & 0x3;
					out_ptr[3] = m & 0x3;
					out_ptr += 4;
					count -= 4;
				}
				if (count) {
					unsigned char m = *in_ptr++;
					while (count) {
						*out_ptr++ = (m >> 6) & 0x3;
						m <<= 2;
						--count;
					}
				}
			} else if (bit_per_pixel == 4) {
				unsigned count = mng->dat_width;
				while (count >= 2) {
					unsigned char m = *in_ptr++;
					out_ptr[0] = (m >> 4) & 0xF;
					out_ptr[1] = m & 0xF;
					out_ptr += 2;
					count -= 2;
				}
				if (count) {
					unsigned char m = *in_ptr++;
					*out_ptr++ = (m >> 4) & 0xF;
				}
			}
		}

		free(buf_ptr);

		/* compute the written size */
		dat_size = out_ptr - mng->dat_ptr;
	}

	free(data);

	if (dat_size != mng->dat_size) {
		error_set_r(error, "Corrupt compressed data");
		goto err;
	}

	r = 0;
	if (mng->pixel == 1 && bit_per_pixel == 8)
		r = adv_png_unfilter_8(mng->dat_width * mng->pixel, mng->dat_height, mng->dat_ptr, mng->dat_line);
	else if (mng->pixel == 3)
		r = adv_png_unfilter_24(mng->dat_width * mng->pixel, mng->dat_height, mng->dat_ptr, mng->dat_line);
	else if (mng->pixel == 4)
		r = adv_png_unfilter_32(mng->dat_width * mng->pixel, mng->dat_height, mng->dat_ptr, mng->dat_line);

	if (r != 0) {
		error_set_r(error, "Invalid filter type");
		goto err;
	}

	if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
		goto err;

	if (adv_png_read_iend_r(f, type, error) != 0)
		goto err_data;

	free(data);

	return 0;

err_data:
	free(data);
err:
	return -1;
}

static adv_error mng_read_defi(adv_mng* mng, unsigned char* defi, unsigned defi_size, const char** error)
{
	unsigned id;

	if (defi_size != 4 && defi_size != 12) {
		error_unsupported_set_r(error, "Unsupported DEFI size");
		return -1;
	}

	id = be_uint16_read(defi + 0);
	if (id != 1) {
		error_unsupported_set_r(error, "Unsupported id number in DEFI chunk");
		return -1;
	}
	if (defi[2] != 0) { /* visible */
		error_unsupported_set_r(error, "Unsupported visible type in DEFI chunk");
		return -1;
	}
	if (defi[3] != 1) { /* concrete */
		error_unsupported_set_r(error, "Unsupported concrete type in DEFI chunk");
		return -1;
	}

	if (defi_size >= 12) {
		mng->dat_x = -(int)be_uint32_read(defi + 4);
		mng->dat_y = -(int)be_uint32_read(defi + 8);
	} else {
		mng->dat_x = 0;
		mng->dat_y = 0;
	}

	/*
	 * The position is inside the working area, that may be larger than
	 * the frame, for example 224x705 for a 224x256 frame with a vertical
	 * scrolling background. So it can't be checked against the frame size.
	 *
	 * If the working area is already known, because a previous IHDR was
	 * read, check the position against it, as a following DHDR will use
	 * it without other checks.
	 *
	 * Otherwise the size of the working area is not yet known, as the IHDR
	 * chunk comes after the DEFI one. In this case only reject negative
	 * positions, and the complete check is done when reading the IHDR in
	 * mng_read_ihdr(), before any use of the position. A DHDR without
	 * a previous IHDR is already rejected by mng_read_delta().
	 */
	if (mng->dat_ptr) {
		if (mng_check_position(mng) != 0) {
			error_set_r(error, "Invalid move");
			return -1;
		}
	} else {
		if (mng->dat_x < 0 || mng->dat_y < 0) {
			error_set_r(error, "Invalid move");
			return -1;
		}
	}

	return 0;
}

static adv_error mng_read_move(adv_mng* mng, adv_fz* f, unsigned char* move, unsigned move_size, const char** error)
{
	unsigned id;

	(void)f;

	if (move_size != 13) {
		error_unsupported_set_r(error, "Unsupported MOVE size in MOVE chunk");
		return -1;
	}

	id = be_uint16_read(move + 0);
	if (id != 1) {
		error_unsupported_set_r(error, "Unsupported id number in MOVE chunk");
		return -1;
	}

	id = be_uint16_read(move + 2);
	if (id != 1) {
		error_unsupported_set_r(error, "Unsupported id number in MOVE chunk");
		return -1;
	}

	if (move[4] == 0) { /* replace */
		mng->dat_x = -(int)be_uint32_read(move + 5);
		mng->dat_y = -(int)be_uint32_read(move + 9);
	} else if (move[4] == 1) { /* adding */
		mng->dat_x += -(int)be_uint32_read(move + 5);
		mng->dat_y += -(int)be_uint32_read(move + 9);
	} else {
		error_unsupported_set_r(error, "Unsupported move type in MOVE chunk");
		return -1;
	}

	if (mng_check_position(mng) != 0) {
		error_set_r(error, "Invalid move");
		return -1;
	}

	return 0;
}

static int mng_delta_replacement(adv_mng* mng, unsigned dlt_size, unsigned pos_x, unsigned pos_y, unsigned width, unsigned height)
{
	unsigned i;
	unsigned bytes_per_run = width * mng->pixel;
	unsigned delta_bytes_per_scanline = bytes_per_run + 1;
	unsigned char* p0 = mng->dat_ptr + pos_y * mng->dat_line + pos_x * mng->pixel + 1;
	unsigned char* p1 = mng->dlt_ptr + 1;

	if (dlt_size != delta_bytes_per_scanline * height)
		return -1;

	for (i = 0; i < height; ++i) {
		memcpy(p0, p1, bytes_per_run);
		p0 += mng->dat_line;
		p1 += delta_bytes_per_scanline;
	}

	return 0;
}

static int mng_delta_addition(adv_mng* mng, unsigned dlt_size, unsigned pos_x, unsigned pos_y, unsigned width, unsigned height)
{
	unsigned i, j;
	unsigned bytes_per_run = width * mng->pixel;
	unsigned delta_bytes_per_scanline = bytes_per_run + 1;
	unsigned char* p0 = mng->dat_ptr + pos_y * mng->dat_line + pos_x * mng->pixel + 1;
	unsigned char* p1 = mng->dlt_ptr + 1;

	if (dlt_size != delta_bytes_per_scanline * height)
		return -1;

	for (i = 0; i < height; ++i) {
		for (j = 0; j < bytes_per_run; ++j) {
			*p0++ += *p1++;
		}
		p0 += mng->dat_line - bytes_per_run;
		p1 += delta_bytes_per_scanline - bytes_per_run;
	}

	return 0;
}

static adv_error mng_read_delta(adv_mng* mng, adv_fz* f, unsigned char* dhdr, unsigned dhdr_size, const char** error)
{
	unsigned type;
	unsigned char* data;
	unsigned size;
	unsigned width;
	unsigned height;
	unsigned pos_x;
	unsigned pos_y;
	unsigned id;
	unsigned ope;

	if (dhdr_size != 4 && dhdr_size != 12 && dhdr_size != 20) {
		error_unsupported_set_r(error, "Unsupported DHDR size");
		goto err;
	}

	id = be_uint16_read(dhdr + 0);
	if (id != 1) { /* object id 1 */
		error_unsupported_set_r(error, "Unsupported id number in DHDR chunk");
		goto err;
	}

	if (dhdr[2] != 1) { /* PNG stream without IHDR header */
		error_unsupported_set_r(error, "Unsupported delta type in DHDR chunk");
		goto err;
	}

	ope = dhdr[3];
	if (ope != 0 && ope != 1 && ope != 4 && ope != 7) {
		error_unsupported_set_r(error, "Unsupported delta operation in DHDR chunk");
		goto err;
	}

	if (!mng->dat_ptr) {
		error_set_r(error, "Invalid delta context in DHDR chunk");
		goto err;
	}

	if (!mng->dlt_ptr) {
		mng->dlt_line = mng->frame_width * mng->pixel + 1; /* +1 for the filter byte */
		mng->dlt_size = mng->frame_height * mng->dlt_line;
		mng->dlt_ptr = malloc(mng->dlt_size);
	}

	if (dhdr_size >= 12) {
		width = be_uint32_read(dhdr + 4);
		height = be_uint32_read(dhdr + 8);
	} else {
		width = mng->frame_width;
		height = mng->frame_height;
	}

	if (dhdr_size >= 20) {
		pos_x = be_uint32_read(dhdr + 12);
		pos_y = be_uint32_read(dhdr + 16);
	} else {
		pos_x = 0;
		pos_y = 0;
	}

	if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
		goto err;

	if (type == ADV_PNG_CN_PLTE) {
		if (mng->pixel != 1) {
			error_set_r(error, "Unexpected PLTE chunk");
			goto err_data;
		}

		if (size % 3 != 0 || size / 3 > 256) {
			error_set_r(error, "Invalid palette size");
			goto err_data;
		}

		mng->pal_size = size;
		memcpy(mng->pal_ptr, data, size);

		free(data);

		if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
			goto err;
	}

	if (type == ADV_MNG_CN_PPLT) {
		unsigned i;
		if (mng->pixel != 1) {
			error_set_r(error, "Unexpected PPLT chunk");
			goto err_data;
		}

		if (size < 1 || data[0] != 0) { /* RGB replacement */
			error_set_r(error, "Unsupported palette operation in PPLT chunk");
			goto err_data;
		}

		i = 1;
		while (i < size) {
			unsigned v0, v1, delta_size;
			if (i + 2 > size) {
				error_set_r(error, "Invalid palette size in PPLT chunk");
				goto err_data;
			}
			v0 = data[i++];
			v1 = data[i++];
			delta_size = (v1 - v0 + 1) * 3;
			if (v1 < v0 || i + delta_size > size) {
				error_set_r(error, "Invalid palette format in PPLT chunk");
				goto err_data;
			}
			memcpy(mng->pal_ptr + v0 * 3, data + i, delta_size);
			i += delta_size;
		}

		free(data);

		if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
			goto err;
	}

	if (type == ADV_PNG_CN_IDAT) {
		unsigned long dlt_size;

		/* use subtractions, because the additions can overflow */
		if (width > mng->dat_width || pos_x > mng->dat_width - width
			|| height > mng->dat_height || pos_y > mng->dat_height - height) {
			error_set_r(error, "Frame not complete in IDAT chunk");
			goto err_data;
		}

		dlt_size = mng->dlt_size;
		if (uncompress(mng->dlt_ptr, &dlt_size, data, size) != Z_OK) {
			error_set_r(error, "Corrupt compressed data in IDAT chunk");
			goto err_data;
		}

		if (ope == 0 || ope == 4) {
			if (mng_delta_replacement(mng, dlt_size, pos_x, pos_y, width, height) != 0) {
				error_unsupported_set_r(error, "Invalid delta");
				goto err_data;
			}
		} else if (ope == 1) {
			if (mng_delta_addition(mng, dlt_size, pos_x, pos_y, width, height) != 0) {
				error_unsupported_set_r(error, "Invalid delta");
				goto err_data;
			}
		} else {
			error_unsupported_set_r(error, "Unsupported delta operation");
			goto err_data;
		}

		free(data);

		if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
			goto err;
	} else {
		if (ope != 7) {
			error_unsupported_set_r(error, "Unsupported delta operation");
			goto err_data;
		}
	}

	if (adv_png_read_iend_r(f, type, error) != 0)
		goto err_data;

	free(data);

	return 0;

err_data:
	free(data);
err:
	return -1;
}

static void mng_import(
	adv_mng* mng,
	unsigned* pix_width, unsigned* pix_height, unsigned* pix_pixel,
	unsigned char** dat_ptr, unsigned* dat_size,
	unsigned char** pix_ptr, unsigned* pix_scanline,
	unsigned char** pal_ptr, unsigned* pal_size,
	adv_bool own)
{
	unsigned char* current_ptr = mng->dat_ptr + mng->dat_x * mng->pixel + mng->dat_y * mng->dat_line + 1;

	*pix_width = mng->frame_width;
	*pix_height = mng->frame_height;
	*pix_pixel = mng->pixel;

	if (mng->pixel == 1) {
		*pal_ptr = malloc(mng->pal_size);
		memcpy(*pal_ptr, mng->pal_ptr, mng->pal_size);
		*pal_size = mng->pal_size;
	} else {
		*pal_ptr = 0;
		*pal_size = 0;
	}

	if (own) {
		*dat_ptr = mng->dat_ptr;
		*dat_size = mng->dat_size;
	} else {
		*dat_ptr = 0;
		*dat_size = 0;
	}

	*pix_ptr = current_ptr;
	*pix_scanline = mng->dat_line;
}

static adv_error mng_read(
	adv_mng* mng,
	unsigned* pix_width, unsigned* pix_height, unsigned* pix_pixel,
	unsigned char** dat_ptr, unsigned* dat_size,
	unsigned char** pix_ptr, unsigned* pix_scanline,
	unsigned char** pal_ptr, unsigned* pal_size,
	unsigned* tick,
	adv_fz* f,
	adv_bool own,
	const char** error)
{
	unsigned type;
	unsigned char* data;
	unsigned size;

	if (mng->end_flag)
		return -1;

	*tick = mng->frame_tick;

	while (1) {
		if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
			goto err;

		switch (type) {
		case ADV_MNG_CN_DEFI :
			if (mng_read_defi(mng, data, size, error) != 0)
				goto err_data;
			free(data);
			break;
		case ADV_MNG_CN_MOVE :
			if (mng_read_move(mng, f, data, size, error) != 0)
				goto err_data;
			free(data);
			break;
		case ADV_PNG_CN_IHDR :
			if (mng_read_ihdr(mng, f, data, size, error) != 0)
				goto err_data;
			free(data);
			mng_import(mng, pix_width, pix_height, pix_pixel, dat_ptr, dat_size, pix_ptr, pix_scanline, pal_ptr, pal_size, own);
			return 0;
		case ADV_MNG_CN_DHDR :
			if (mng_read_delta(mng, f, data, size, error) != 0)
				goto err_data;
			free(data);
			mng_import(mng, pix_width, pix_height, pix_pixel, dat_ptr, dat_size, pix_ptr, pix_scanline, pal_ptr, pal_size, own);
			return 0;
		case ADV_MNG_CN_MEND :
			mng->end_flag = 1;
			free(data);
			return 1;
		case ADV_MNG_CN_FRAM :
			if (size > 1) {
				unsigned i = 1;
				while (i < size && data[i])
					++i;
				if (size >= i + 9) {
					unsigned v = be_uint32_read(data + i + 5);
					if (v < 1)
						v = 1;
					if (data[i + 1] == 1 || data[i + 1] == 2)
						*tick = v;
					if (data[i + 1] == 2)
						mng->frame_tick = v;
				}
			}
			free(data);
			break;
		case ADV_MNG_CN_BACK :
			/* ignored OUTOFSPEC */
			free(data);
			break;
		case ADV_MNG_CN_LOOP :
		case ADV_MNG_CN_ENDL :
		case ADV_MNG_CN_SAVE :
		case ADV_MNG_CN_SEEK :
		case ADV_MNG_CN_TERM :
			/* ignored */
			free(data);
			break;
		default :
			/* ancillary bit. bit 5 of first byte. 0 (uppercase) = critical, 1 (lowercase) = ancillary. */
			if ((type & 0x20000000) == 0) {
				char buf[4];
				be_uint32_write(buf, type);
				if (error)
					*error = "Unsupported critical chunk";
				else
					error_unsupported_set("Unsupported critical chunk '%c%c%c%c'", buf[0], buf[1], buf[2], buf[3]);
				goto err_data;
			}
			/* ignored */
			free(data);
			break;
		}
	}

	free(data);

	return 1;

err_data:
	free(data);
err:
	return -1;
}

/**
 * Read a MNG image.
 * This function returns always a null dat_ptr pointer because the
 * referenced image is stored in the mng context.
 * \param mng MNG context previously returned by mng_init().
 * \param pix_width Where to put the image width.
 * \param pix_height Where to put the image height.
 * \param pix_pixel Where to put the image bytes per pixel.
 * \param dat_ptr Where to put the allocated data pointer.
 * \param dat_size Where to put the allocated data size.
 * \param pix_ptr Where to put pointer at the start of the image data.
 * \param pix_scanline Where to put the length of a scanline in bytes.
 * \param pal_ptr Where to put the allocated palette data pointer. Set to 0 if the image is RGB.
 * \param pal_size Where to put the palette size in number of colors. Set to 0 if the image is RGB.
 * \param tick Where to put the number of tick of the frame. The effective time can be computed dividing by mng_frequency_get().
 * \param f File to read.
 * \param error Where to put the error description. If 0 the error is reported with error_set().
 * \return
 *   - == 0 ok
 *   - == 1 end of the mng stream
 *   - < 0 error
 */
adv_error adv_mng_read_r(
	adv_mng* mng,
	unsigned* pix_width, unsigned* pix_height, unsigned* pix_pixel,
	unsigned char** dat_ptr, unsigned* dat_size,
	unsigned char** pix_ptr, unsigned* pix_scanline,
	unsigned char** pal_ptr, unsigned* pal_size,
	unsigned* tick,
	adv_fz* f,
	const char** error)
{
	return mng_read(mng, pix_width, pix_height, pix_pixel,
			dat_ptr, dat_size, pix_ptr, pix_scanline,
			pal_ptr, pal_size, tick, f, 0, error);
}

/**
 * Like adv_mng_read_r(), reporting the errors with error_set().
 */
adv_error adv_mng_read(
	adv_mng* mng,
	unsigned* pix_width, unsigned* pix_height, unsigned* pix_pixel,
	unsigned char** dat_ptr, unsigned* dat_size,
	unsigned char** pix_ptr, unsigned* pix_scanline,
	unsigned char** pal_ptr, unsigned* pal_size,
	unsigned* tick,
	adv_fz* f)
{
	return adv_mng_read_r(mng, pix_width, pix_height, pix_pixel,
			dat_ptr, dat_size, pix_ptr, pix_scanline,
			pal_ptr, pal_size, tick, f, 0);
}

/**
 * Read a MNG image and implicitely call adv_mng_done().
 * This function returns always a not null dat_ptr pointer.
 * The mng context is always destroyed. Also if an error
 * is returned.
 */
adv_error adv_mng_read_done(
	adv_mng* mng,
	unsigned* pix_width, unsigned* pix_height, unsigned* pix_pixel,
	unsigned char** dat_ptr, unsigned* dat_size,
	unsigned char** pix_ptr, unsigned* pix_scanline,
	unsigned char** pal_ptr, unsigned* pal_size,
	unsigned* tick,
	adv_fz* f)
{
	adv_error r;

	r = mng_read(mng, pix_width, pix_height, pix_pixel,
			dat_ptr, dat_size, pix_ptr, pix_scanline,
			pal_ptr, pal_size, tick, f, 1, 0);

	if (r != 0)
		free(mng->dat_ptr);
	free(mng->dlt_ptr);
	free(mng);

	return r;
}

/**
 * Initialize a MNG reading stream.
 * \param f File to read.
 * \param error Where to put the error description. If 0 the error is reported with error_set().
 * \return Return the MNG context. It must be destroied calling mng_done(). On error return 0.
 */
adv_mng* adv_mng_init_r(adv_fz* f, const char** error)
{
	adv_mng* mng;

	unsigned type;
	unsigned char* data;
	unsigned size;

	mng = malloc(sizeof(adv_mng));
	if (!mng) {
		error_set_r(error, "Low memory");
		goto err;
	}

	mng->end_flag = 0;
	mng->pixel = 0;
	mng->dat_ptr = 0;
	mng->dat_size = 0;
	mng->dat_line = 0;
	mng->dat_x = 0;
	mng->dat_y = 0;
	mng->dat_width = 0;
	mng->dat_height = 0;
	mng->dlt_ptr = 0;
	mng->dlt_size = 0;
	mng->dlt_line = 0;
	mng->pal_size = 0;

	if (mng_read_signature(f, error) != 0)
		goto err_mng;

	if (adv_png_read_chunk_r(f, &data, &size, &type, error) != 0)
		goto err_mng;

	if (type != ADV_MNG_CN_MHDR) {
		error_set_r(error, "Missing MHDR chunk");
		goto err_data;
	}

	if (size != 28) {
		error_set_r(error, "Invalid MHDR size");
		goto err_data;
	}

	mng->frame_width = be_uint32_read(data + 0);
	mng->frame_height = be_uint32_read(data + 4);
	mng->frame_frequency = be_uint32_read(data + 8);
	if (mng->frame_frequency < 1)
		mng->frame_frequency = 1;
	mng->frame_tick = 1;

	free(data);

	return mng;

err_data:
	free(data);
err_mng:
	free(mng);
err:
	return 0;
}

/**
 * Like adv_mng_init_r(), reporting the errors with error_set().
 */
adv_mng* adv_mng_init(adv_fz* f)
{
	return adv_mng_init_r(f, 0);
}

/**
 * Destory a MNG context.
 * \param mng MNG context previously returned by mng_init().
 */
void adv_mng_done(adv_mng* mng)
{
	free(mng->dat_ptr);
	free(mng->dlt_ptr);
	free(mng);
}

/**
 * Get the base frequency of the MNG.
 * This value can be used to convert the number of tick per frame in a time.
 * \param mng MNG context.
 * \return Frequency in Hz.
 */
unsigned adv_mng_frequency_get(adv_mng* mng)
{
	return mng->frame_frequency;
}

/**
 * Get the width of the frame.
 * \param mng MNG context.
 * \return Width in pixel.
 */
unsigned adv_mng_width_get(adv_mng* mng)
{
	return mng->frame_width;
}

/**
 * Get the height of the frame.
 * \param mng MNG context.
 * \return height in pixel.
 */
unsigned adv_mng_height_get(adv_mng* mng)
{
	return mng->frame_height;
}

adv_error adv_mng_write_mhdr(
	unsigned pix_width, unsigned pix_height,
	unsigned frequency, adv_bool is_lc,
	adv_fz* f, unsigned* count)
{
	uint8 mhdr[28];
	unsigned simplicity;

	simplicity = (1 << 0) /* Enable flags */
		| (1 << 6); /* Enable flags */
	if (is_lc)
		simplicity |= (1 << 1); /* Basic features */

	memset(mhdr, 0, 28);
	be_uint32_write(mhdr, pix_width);
	be_uint32_write(mhdr + 4, pix_height);
	be_uint32_write(mhdr + 8, frequency);
	be_uint32_write(mhdr + 24, simplicity);

	if (adv_png_write_chunk(f, ADV_MNG_CN_MHDR, mhdr, 28, count) != 0)
		return -1;

	return 0;
}

adv_error adv_mng_write_mend(adv_fz* f, unsigned* count)
{
	if (adv_png_write_chunk(f, ADV_MNG_CN_MEND, 0, 0, count) != 0)
		return -1;

	return 0;
}

adv_error adv_mng_write_fram(unsigned tick, adv_fz* f, unsigned* count)
{
	uint8 fram[10];
	unsigned fi;

	fi = tick;
	if (fi < 1)
		fi = 1;

	fram[0] = 1; /* Framing_mode: 1 */
	fram[1] = 0; /* Null byte */
	fram[2] = 2; /* Reset delay */
	fram[3] = 0; /* No timeout change */
	fram[4] = 0; /* No clip change */
	fram[5] = 0; /* No sync id change */
	be_uint32_write(fram + 6, fi); /* Delay in tick */

	if (adv_png_write_chunk(f, ADV_MNG_CN_FRAM, fram, 10, count) != 0)
		return -1;

	return 0;
}

