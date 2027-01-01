/*
 * This file is part of the Advance project.
 *
 * Copyright (C) 2002, 2003, 2004, 2005 Andrea Mazzoleni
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
 */

#include "portable.h"

#include "pngex.h"
#include "file.h"
#include "compress.h"
#include "siglock.h"

#include "lib/mng.h"
#include "lib/endianrw.h"

#include <iostream>
#include <iomanip>

using namespace std;

shrink_t opt_level;
bool opt_quiet;
bool opt_force;
bool opt_keep_timestamp;

enum ftype_t {
	ftype_png,
	ftype_mng,
	ftype_gz
};

#define BLOCK_SIZE 4096

struct block_t {
	unsigned char* data;
	block_t* next;
};

/**
 * List of blocks where to store decompressed data of unknown size.
 */
class block_list {
	block_t* base;
	block_t* last;
	unsigned long long full; ///< Total size of all the blocks before the last one.

	block_list(const block_list&);
	block_list& operator=(const block_list&);

	block_t* alloc()
	{
		block_t* b = new block_t;
		b->next = 0;
		try {
			b->data = data_alloc(BLOCK_SIZE);
		} catch (...) {
			delete b;
			throw;
		}
		return b;
	}

	void pop()
	{
		block_t* next = base->next;
		data_free(base->data);
		delete base;
		base = next;
	}

	void check(unsigned long long size) const
	{
		// zlib counts the size with an unsigned long, that may have only 32 bits
		if (size > UINT_MAX)
			throw error_unsupported() << "Data size bigger than 4GB is not supported";
	}
public:
	block_list() : full(0)
	{
		base = last = alloc();
	}

	~block_list()
	{
		while (base)
			pop();
	}

	/**
	 * Set the last block as output of the stream.
	 */
	void output(z_stream& z)
	{
		z.next_out = last->data;
		z.avail_out = BLOCK_SIZE;
	}

	/**
	 * Add a new block when the last one is full, and set it as output of the stream.
	 */
	void grow(z_stream& z)
	{
		check(full + BLOCK_SIZE);
		last->next = alloc();
		last = last->next;
		full += BLOCK_SIZE;
		output(z);
	}

	/**
	 * Move all the data in a single allocation, and free the blocks.
	 */
	void join(const z_stream& z, unsigned char*& res_data, unsigned& res_size)
	{
		unsigned long long size = full + BLOCK_SIZE - z.avail_out;

		check(size);

		res_size = size;
		res_data = data_alloc(res_size);

		unsigned pos = 0;
		while (base) {
			unsigned run = BLOCK_SIZE;
			if (run > res_size - pos)
				run = res_size - pos;
			memcpy(res_data + pos, base->data, run);
			pos += run;
			pop();
		}
	}
};

/**
 * Read some data, and copy it in the output file.
 * If the output file is 0, the data is only read.
 */
void copy_data(adv_fz* f_in, adv_fz* f_out, unsigned char* data, unsigned size)
{
	if (fzread(data, size, 1, f_in) != 1) {
		throw error() << "Error reading";
	}

	if (f_out && fzwrite(data, size, 1, f_out) != 1) {
		throw error() << "Error writing";
	}
}

void copy_zero(adv_fz* f_in, adv_fz* f_out)
{
	unsigned char c;

	do {
		copy_data(f_in, f_out, &c, 1);
	} while (c);
}

void read_idat(adv_fz* f, data_ptr& data, unsigned& size, unsigned& type, unsigned char*& res_data, unsigned& res_size)
{
	z_stream z;
	block_list list;
	int r;
	unsigned char* next_data_ext;
	data_ptr next_data;
	unsigned next_size;
	unsigned next_type;

	memset(&z, 0, sizeof(z));
	z.zalloc = 0;
	z.zfree = 0;
	list.output(z);
	z.next_in = data;
	z.avail_in = size;

	if (adv_png_read_chunk(f, &next_data_ext, &next_size, &next_type) != 0) {
		throw_png_error();
	}
	next_data = next_data_ext;

	r = inflateInit(&z);

	while (r == Z_OK && (next_type == ADV_PNG_CN_IDAT || z.avail_in != 0 || z.avail_out == 0)) {
		// more than one, because inflate() fails without any input, and a chunk can be empty
		while (z.avail_in == 0 && next_type == ADV_PNG_CN_IDAT) {
			data = next_data;
			size = next_size;
			z.next_in = data;
			z.avail_in = size;

			if (adv_png_read_chunk(f, &next_data_ext, &next_size, &next_type) != 0) {
				inflateEnd(&z);
				throw_png_error();
			}
			next_data = next_data_ext;
		}

		if (z.avail_out == 0) {
			try {
				list.grow(z);
			} catch (...) {
				inflateEnd(&z);
				throw;
			}
		}

		r = inflate(&z, Z_NO_FLUSH);
	}

	if (r != Z_STREAM_END) {
		inflateEnd(&z);
		throw error() << "Invalid compressed data";
	}

	r = inflateEnd(&z);
	if (r != Z_OK) {
		throw error() << "Invalid compressed data";
	}

	data = next_data;
	size = next_size;
	type = next_type;

	list.join(z, res_data, res_size);
}

void convert_dat(adv_fz* f_in, adv_fz* f_out, unsigned end)
{
	unsigned char* data_ext;
	unsigned type;
	unsigned size;

	while (1) {
		if (adv_png_read_chunk(f_in, &data_ext, &size, &type) != 0) {
			throw_png_error();
		}

		data_ptr data(data_ext);

		if (type == ADV_PNG_CN_IDAT) {
			unsigned char* res_data_ext;
			unsigned res_size;

			read_idat(f_in, data, size, type, res_data_ext, res_size);

			data_ptr res_data(res_data_ext);

			unsigned cmp_size = oversize_zlib(res_size);
			if (cmp_size < res_size) {
				throw error_unsupported() << "Data size bigger than 4GB is not supported";
			}

			data_ptr cmp_data(data_alloc(cmp_size));

			if (!compress_zlib(opt_level, cmp_data, cmp_size, res_data, res_size)) {
				throw error() << "Error compressing";
			}

			// free it now to use less memory
			res_data = 0;

			if (adv_png_write_chunk(f_out, ADV_PNG_CN_IDAT, cmp_data, cmp_size, 0) != 0) {
				throw_png_error();
			}
		}

		if (adv_png_write_chunk(f_out, type, data, size, 0) != 0) {
			throw_png_error();
		}

		if (type == end)
			break;
	}
}

void convert_png(adv_fz* f_in, adv_fz* f_out)
{
	if (adv_png_read_signature(f_in) != 0) {
		throw_png_error();
	}

	if (adv_png_write_signature(f_out, 0) != 0) {
		throw_png_error();
	}

	convert_dat(f_in, f_out, ADV_PNG_CN_IEND);
}

void convert_mng(adv_fz* f_in, adv_fz* f_out)
{
	if (adv_mng_read_signature(f_in) != 0) {
		throw_png_error();
	}

	if (adv_mng_write_signature(f_out, 0) != 0) {
		throw_png_error();
	}

	convert_dat(f_in, f_out, ADV_MNG_CN_MEND);
}

/**
 * Read the header of a .gz member.
 * If the output file is 0, the header is only read.
 */
void read_gz_header(adv_fz* f_in, adv_fz* f_out)
{
	unsigned char header[10];

	copy_data(f_in, f_out, header, 10);

	if (header[0] != 0x1f || header[1] != 0x8b) {
		throw error() << "Invalid GZ signature";
	}

	if (header[2] != 0x8 /* deflate */) {
		throw error_unsupported() << "Compression method not supported";
	}

	if ((header[3] & 0xE0) != 0) {
		throw error_unsupported() << "Unsupported flag";
	}

	/*
	 * The extra field may describe the compressed data, like the index of
	 * the dictzip and bgzip files, and it won't be valid anymore after
	 * the recompression.
	 */
	if (header[3] & (1 << 2) /* FLG.FEXTRA */) {
		throw error_unsupported() << "Unsupported extra field";
	}

	if (header[3] & (1 << 3) /* FLG.FNAME */) {
		copy_zero(f_in, f_out);
	}

	if (header[3] & (1 << 4) /* FLG.FCOMMENT */) {
		copy_zero(f_in, f_out);
	}

	if (header[3] & (1 << 1) /* FLG.FHCRC */) {
		unsigned char header_crc[2];

		copy_data(f_in, f_out, header_crc, 2);
	}
}

/**
 * Read the compressed data and the footer of a .gz member.
 * The decompressed data is added at the list.
 * At the end the file is positioned just after the member.
 */
void read_gz_data(adv_fz* f_in, off_t file_end, z_stream& z, block_list& list)
{
	unsigned char block[BLOCK_SIZE];
	unsigned char footer[8];
	unsigned crc = crc32(0, 0, 0);
	unsigned size = 0;

	off_t pos = fztell(f_in);
	if (pos < 0) {
		throw error() << "Error reading";
	}

	z.avail_in = 0;

	int r = Z_OK;
	while (r != Z_STREAM_END) {
		if (z.avail_in == 0) {
			unsigned run = BLOCK_SIZE;
			if (pos >= file_end)
				throw error() << "Unexpected end of data";
			if (file_end - pos < (off_t)run)
				run = file_end - pos;
			if (fzread(block, run, 1, f_in) != 1)
				throw error() << "Error reading";
			pos += run;
			z.next_in = block;
			z.avail_in = run;
		}

		if (z.avail_out == 0)
			list.grow(z);

		const unsigned char* out = z.next_out;

		r = inflate(&z, Z_NO_FLUSH);
		if (r != Z_OK && r != Z_STREAM_END)
			throw error() << "Invalid compressed data";

		crc = crc32(crc, out, z.next_out - out);
		size += z.next_out - out;
	}

	// go back at the end of the compressed data
	if (fzseek(f_in, pos - z.avail_in, SEEK_SET) != 0) {
		throw error() << "Error seeking";
	}

	if (fzread(footer, 8, 1, f_in) != 1) {
		throw error() << "Error reading";
	}

	if (crc != le_uint32_read(footer))
		throw error() << "Invalid crc";

	if (size != le_uint32_read(footer + 4))
		throw error() << "Invalid size";
}

/**
 * Check if there is another .gz member.
 */
bool next_gz_member(adv_fz* f_in, off_t file_end)
{
	unsigned char signature[2];

	off_t pos = fztell(f_in);
	if (pos < 0) {
		throw error() << "Error reading";
	}

	if (pos == file_end)
		return false;

	if (file_end - pos < 2
		|| fzread(signature, 2, 1, f_in) != 1
		|| signature[0] != 0x1f
		|| signature[1] != 0x8b) {
		throw error_unsupported() << "Extra " << (unsigned long long)(file_end - pos) << " data at the end";
	}

	if (fzseek(f_in, pos, SEEK_SET) != 0) {
		throw error() << "Error seeking";
	}

	return true;
}

/**
 * Recompress a .gz file.
 * If there are more members, they are joined in a single one, with the header
 * of the first. The decompressed data doesn't change, and it compresses better.
 */
void convert_gz(adv_fz* f_in, adv_fz* f_out)
{
	off_t file_end = fzsize(f_in);
	if (file_end < 0) {
		throw error() << "Error reading";
	}
	if ((unsigned long long)file_end > UINT_MAX) {
		throw error_unsupported() << "File bigger than 4GB is not supported";
	}

	read_gz_header(f_in, f_out);

	z_stream z;
	block_list list;

	memset(&z, 0, sizeof(z));
	list.output(z);

	// windowBits is negative to tell that there is no zlib header
	if (inflateInit2(&z, -15) != Z_OK) {
		throw error() << "Error initializing the decompression";
	}

	try {
		read_gz_data(f_in, file_end, z, list);

		while (next_gz_member(f_in, file_end)) {
			read_gz_header(f_in, 0);

			// it doesn't change the output position
			if (inflateReset(&z) != Z_OK)
				throw error() << "Error initializing the decompression";

			read_gz_data(f_in, file_end, z, list);
		}
	} catch (...) {
		inflateEnd(&z);
		throw;
	}

	inflateEnd(&z);

	unsigned char* res_data_ext;
	unsigned res_size;
	list.join(z, res_data_ext, res_size);

	data_ptr res_data(res_data_ext);

	unsigned cmp_size = oversize_deflate(res_size);
	if (cmp_size < res_size) {
		throw error_unsupported() << "Data size bigger than 4GB is not supported";
	}

	data_ptr cmp_data(data_alloc(cmp_size));

	unsigned crc = crc32(0, res_data, res_size);

	if (!compress_deflate(opt_level, cmp_data, cmp_size, res_data, res_size))
		throw error() << "Error compressing";

	// free it now to use less memory
	res_data = 0;

	if (fzwrite(cmp_data, cmp_size, 1, f_out) != 1)
		throw error() << "Error writing";

	unsigned char footer[8];

	le_uint32_write(footer, crc);
	le_uint32_write(footer + 4, res_size);

	if (fzwrite(footer, 8, 1, f_out) != 1)
		throw error() << "Error writing";
}

void convert_inplace(const string& file, bool keep_timestamp)
{
	string path = file_follow(file);
	adv_fz* f_in;
	adv_fz* f_out;
	struct stat st;

	// temp name of the saved file
	string path_dst;

	f_in = fzopen(path.c_str(), "rb");
	if (!f_in) {
		throw error() << "Failed open for reading " << path;
	}

	if (keep_timestamp) {
		if (fstat(fzfileno(f_in), &st) != 0) {
			fzclose(f_in);
			throw error() << "Failed stat for " << path;
		}
	}

	try {
		// read the header
		unsigned char header[8];
		if (fzread(header, 8, 1, f_in) != 1)
			throw error() << "Error reading " << path;

		// detect the file type
		ftype_t ftype;
		if (header[0] == 0x1f && header[1] == 0x8b) {
			ftype = ftype_gz;
		} else if (header[0] == 0x89 && header[1] == 0x50 && header[2] == 0x4E && header[3] == 0x47) {
			ftype = ftype_png;
		} else if (header[0] == 0x8A && header[1] == 0x4D && header[2] == 0x4E && header[3] == 0x47) {
			ftype = ftype_mng;
		} else {
			throw error() << "File type not supported";
		}

		// restore the file position
		if (fzseek(f_in, 0, SEEK_SET) != 0) {
			throw error() << "Error seeking " << path;
		}

		f_out = png_temp(path, path_dst);

		try {
			switch (ftype) {
			case ftype_png :
				convert_png(f_in, f_out);
				break;
			case ftype_mng :
				convert_mng(f_in, f_out);
				break;
			case ftype_gz :
				convert_gz(f_in, f_out);
				break;
			}
		} catch (...) {
			fzclose(f_out);
			remove(path_dst.c_str());
			throw;
		}

	} catch (...) {
		fzclose(f_in);
		throw;
	}

	fzclose(f_in);

	// the last data is written only now, don't replace the original if it fails
	if (fzclose(f_out) != 0) {
		remove(path_dst.c_str());
		throw error() << "Failed write of " << path_dst;
	}

	// after the close, because any write changes the time
	if (keep_timestamp) {
		try {
			file_utime(path_dst, st);
		} catch (...) {
			remove(path_dst.c_str());
			throw;
		}
	}

	unsigned long long dst_size = file_size(path_dst);
	if (!opt_force && file_size(path) < dst_size) {
		// delete the new file
		remove(path_dst.c_str());
		throw error_unsupported() << "Bigger " << dst_size;
	} else {
		// prevent external signal
		sig_auto_lock sal;

		file_replace(path_dst, path);
	}
}

void rezip_single(const string& file, unsigned long long& total_0, unsigned long long& total_1)
{
	unsigned long long size_0;
	unsigned long long size_1;
	string desc;

	if (!file_exists(file)) {
		throw error() << "File " << file << " doesn't exist";
	}

	try {
		size_0 = file_size(file);

		try {
			convert_inplace(file, opt_keep_timestamp);
		} catch (error_unsupported& e) {
			desc = e.desc_get();
		}

		size_1 = file_size(file);

	} catch (error& e) {
		throw e << " on " << file;
	}
	if (!opt_quiet) {
		cout << setw(12) << size_0 << setw(12) << size_1 << " ";
		if (size_0) {
			unsigned perc = size_1 * 100LL / size_0;
			cout << setw(3) << perc;
		} else {
			cout << "  0";
		}
		cout << "% " << printable(file);
		if (desc.length())
			cout << " (" << desc << ")";
		cout << endl;
	}

	total_0 += size_0;
	total_1 += size_1;
}

void rezip_all(int argc, char* argv[])
{
	unsigned long long total_0 = 0;
	unsigned long long total_1 = 0;

	for (int i = 0; i < argc; ++i)
		rezip_single(argv[i], total_0, total_1);

	if (!opt_quiet) {
		cout << setw(12) << total_0 << setw(12) << total_1 << " ";
		if (total_0) {
			unsigned perc = total_1 * 100LL / total_0;
			cout << setw(3) << perc;
		} else {
			cout << "  0";
		}
		cout << "%" << endl;
	}
}

#if HAVE_GETOPT_LONG
struct option long_options[] = {
	{ "recompress", 0, 0, 'z' },

	{ "shrink-store", 0, 0, '0' },
	{ "shrink-fast", 0, 0, '1' },
	{ "shrink-normal", 0, 0, '2' },
	{ "shrink-extra", 0, 0, '3' },
	{ "shrink-insane", 0, 0, '4' },
	{ "iter", 1, 0, 'i' },

	{ "keep-timestamp", 0, 0, 'k' },
	{ "force", 0, 0, 'f' },
	{ "quiet", 0, 0, 'q' },
	{ "help", 0, 0, 'h' },
	{ "version", 0, 0, 'V' },
	{ 0, 0, 0, 0 }
};
#endif

#define OPTIONS "z01234i:kfqhV"

void version()
{
	cout << PACKAGE " v" VERSION " by Andrea Mazzoleni, " PACKAGE_URL "\n";
}

void usage()
{
	version();

	cout << "Usage: advdef [options] [FILES...]" << endl;
	cout << endl;
	cout << "Modes:" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-z, --recompress    ", "-z") "  Recompress the specified files" << endl;
	cout << "Options:" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-0, --shrink-store  ", "-0") "  Don't compress" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-1, --shrink-fast   ", "-1") "  Compress fast (zmash 4)" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-2, --shrink-normal ", "-2") "  Compress normal (zmash 9)" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-3, --shrink-extra  ", "-3") "  Compress extra (zmash 10)" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-4, --shrink-insane ", "-4") "  Compress extreme (zopfli and zmash 10)" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-k, --keep-timestamp", "-k") "  Keep the original timestamp" << endl;

	cout << "  " SWITCH_GETOPT_LONG("-i N, --iter=N      ", "-i N") "  Zopfli iterations (-4 only, minimum 15)" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-f, --force         ", "-f") "  Force the new file also if it's bigger" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-q, --quiet         ", "-q") "  Don't print on the console" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-h, --help          ", "-h") "  Help of the program" << endl;
	cout << "  " SWITCH_GETOPT_LONG("-V, --version       ", "-V") "  Version of the program" << endl;
}

void process(int argc, char* argv[])
{
	enum cmd_t {
		cmd_unset, cmd_recompress
	} cmd = cmd_unset;

	opt_quiet = false;
	opt_level.level = shrink_normal;
	opt_level.iter = 0;
	opt_force = false;
	opt_keep_timestamp = false;

	if (argc <= 1) {
		usage();
		return;
	}

	int c = 0;

	opterr = 0; // don't print errors

	while ((c =
#if HAVE_GETOPT_LONG
		getopt_long(argc, argv, OPTIONS, long_options, 0))
#else
		getopt(argc, argv, OPTIONS))
#endif
		!= EOF) {
		switch (c) {
		case 'z' :
			if (cmd != cmd_unset)
				throw error() << "Too many commands";
			cmd = cmd_recompress;
			break;
		case '0' :
			opt_level.level = shrink_none;
			opt_force = true;
			break;
		case '1' :
			opt_level.level = shrink_fast;
			break;
		case '2' :
			opt_level.level = shrink_normal;
			break;
		case '3' :
			opt_level.level = shrink_extra;
			break;
		case '4' :
			opt_level.level = shrink_insane;
			break;
		case 'i' :
			opt_level.iter = parse_iterations(optarg);
			break;
		case 'f' :
			opt_force = true;
			break;
		case 'k' :
			opt_keep_timestamp = true;
			break;
		case 'q' :
			opt_quiet = true;
			break;
		case 'h' :
			usage();
			return;
		case 'V' :
			version();
			return;
		default : {
			// not optimal code for g++ 2.95.3
			string opt;
			opt = (char)optopt;
			throw error() << "Unknown option `" << opt << "'";
		}
		}
	}

	switch (cmd) {
	case cmd_recompress :
		rezip_all(argc - optind, argv + optind);
		break;
	case cmd_unset :
		throw error() << "No command specified";
	}
}

int main(int argc, char* argv[])
{
	try {
		process(argc, argv);
	} catch (error& e) {
		cerr << e << endl;
		exit(EXIT_FAILURE);
	} catch (std::bad_alloc&) {
		cerr << "Low memory" << endl;
		exit(EXIT_FAILURE);
	} catch (...) {
		cerr << "Unknown error" << endl;
		exit(EXIT_FAILURE);
	}

	return EXIT_SUCCESS;
}

