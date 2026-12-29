Name{number}
	advdef - AdvanceCOMP Deflate Compression Utility

Synopsis
	:advdef [-z, --recompress] [-0, --shrink-store]
	:	[-1, --shrink-fast] [-2, --shrink-normal] [-3, --shrink-extra]
	:	[-4, --shrink-insane] [-i, --iter N]
	:	[-f, --force] [-k, --keep-timestamp] [-q, --quiet]
	:	[-h, --help] [-V, --version] FILES...

Description
	The main purpose of this utility is to recompress the
	data present in the .png, .mng, .gz, .tgz and .svgz
	files.

	The internal structure of the files isn't changed.
	Only the compressed data is modified.

	The .gz files with more than one member are converted to a
	single member, keeping only the name and the time of the first.
	The .gz files with an extra field are not supported, and they
	are left unchanged.

Options
	-z, --recompress FILES...
		Recompress the specified files. If the -1, -2, -3, -4
		options are specified it's used the smallest file
		choice from the previous compressed data and the
		new compression. If the -0 option is specified the
		file is always rewritten without any compression.

	-0, --shrink-store
		Disable the compression. The file is
		only stored and not compressed. The file is always
		rewritten also if it's bigger.

	-1, --shrink-fast
		Set the compression level to "fast" using the zlib
		compressor.

	-2, --shrink-normal
		Set the compression level to "normal" using the libdeflate
		compressor.
		This is the default level of compression.

	-3, --shrink-extra
		Set the compression level to "extra" using the zopfli
		compressor with 5 iterations.
		It's a lot slower than -2.
		You can increase the number of iterations with
		the -i, --iter option.

	-4, --shrink-insane
		Set the compression level to "insane" using the zopfli
		compressor with 15 iterations.
		You can increase the number of iterations with
		the -i, --iter option.

	-i, --iter N
		Set the number of iterations of the zopfli compressor
		for the levels -3 and -4. Values lower than the
		default of the level, 5 for -3 and 15 for -4, are ignored.
		More iterations usually give a better compression, but may
		require a lot more time.
		Try for example with 20, 30, 50, and so on.

	-f, --force
		Force the use of the new file also if it's bigger.

	-k, --keep-timestamp
		Keep the original timestamp of the recompressed files.

Limitations
	The advdef program cannot be used to recompress huge files
	because it needs to allocate memory for both the complete
	compressed and uncompressed data.

Copyright
	This file is Copyright (C) 2003, 2004 Andrea Mazzoleni

See Also
	advpng(1), advmng(1), advzip(1), gzip(1), bzip2(1)

