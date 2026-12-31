Name{number}
	advzip - AdvanceCOMP ZIP Compression Utility

Synopsis
	:advzip [-a, --add] [-x, --extract] [-l, --list]
	:	[-z, --recompress] [-t, --test] [-0, --shrink-store]
	:	[-1, --shrink-fast] [-2, --shrink-normal] [-3, --shrink-extra]
	:	[-4, --shrink-insane] [-i, --iter N]
	:	[-k, --keep-file-time] [-p, --pedantic] [-q, --quiet]
	:	[-h, --help] [-V, --version] ARCHIVES... [FILES...]

Description
	The main purpose of this utility is to recompress and test
	the zip archives to get the smallest possible size.

	The default compression level uses libdeflate.
	This implementation generally gives 5-10% more compression
	than the zLib Deflate implementation, and it's also
	generally faster.

	The archives created with the experimental -N option of the
	previous versions are not supported anymore. To convert them, use
	the version 2.6 to recompress them without the -N option.

Options
	-a, --add ARCHIVE FILES...
		Create the specified archive with the specified
		files. You must specify only one archive.

	-x, --extract ARCHIVE
		Extract all the files on the specified archive. You
		must specify only one archive.

	-l, --list ARCHIVES...
		List the content of the specified archives.

	-z, --recompress ARCHIVES...
		Recompress the specified archives. If the -1, -2,
		-3, -4 options are specified, it's used the smallest file
		choice from: the previous compressed data, the new
		compression and the uncompressed format. If the -0
		option is specified the archive is always rewritten
		without any compression.

	-t, --test ARCHIVES...
		Test the specified archives. The tests may be
		extended with the -p option.

	-k, --keep-file-time
		When recompressing with -z keep the .zip file time.

	-p, --pedantic
		Be pedantic on the zip tests. If this flag is
		enabled some more extensive tests on the zip
		integrity are done. These tests are generally not
		done by other zip utilities.

	-0, --shrink-store
		Disable the compression. The file is
		only stored and not compressed. This option is
		very useful to expand the archives of .png and .mp3
		files. These files are already compressed, trying to
		compress them another time is really a waste of time
		and resource.

	-1, --shrink-fast
		Set the compression level to "fast" using the zlib
		compressor.

	-2, --shrink-normal
		Set the compression level to "normal" using the libdeflate
		compressor.
		This is the default level of compression.

	-3, --shrink-extra
		Set the compression level to "extra". Try zmash at level 10
		and libdeflate at its maximum level and keep the smaller
		result. The -i option has no effect at this level.

	-4, --shrink-insane
		Set the compression level to "insane". Try zopfli with
		15 iterations and libdeflate at its maximum level and
		keep the smaller result.

	-i, --iter N
		Set the number of zopfli iterations for -4 only.
		Values below the default of 15 are ignored.
		More iterations usually give a better compression, but may
		require a lot more time.
		Try for example with 20, 30, 50, and so on.

Copyright
	This file is Copyright (C) 2002 Andrea Mazzoleni, Filipe Estima

See Also
	advpng(1), advmng(1), advdef(1)
