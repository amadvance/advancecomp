Name
	advcomp - History For AdvanceCOMP

AdvanceCOMP Version 3.0 2027/01
	) The -1, -2 and -3 options now use a C port of zmash at levels 4,
		9 and 10 respectively, optimized with SSE4.1 and NEON. The
		default is still -2. Removed the old 7z library and libdeflate.
		The -4 option now uses zopfli with 15 iterations instead of 5,
		and also tries zmash at level 10 and keeps the smaller result.
		The -i option now applies only to -4.
	) Faster advmng recompression. A fast compression test chooses between
		the delta and the replacement image of each frame, avoiding in most
		cases to compress both, and almost halving the compression time.
	) Faster advmng scroll detection using SSE2 and NEON.
	) Fixed advmng scroll detection for RGBA images.
	) Fixed reading of MNG files with a scrolling area larger than the
		frame, rejected with an "Invalid move" error since version 2.4.
	) Added a new advdef --keep-timestamp option [squeeze69].
	) Added support for grayscale PNG images, with and without
		alpha [Wolf].
	) Preserve the palette and color key transparency of the PNG images
		when creating MNG files with advmng -a.
	) Store the not ASCII names in advzip archives as UTF-8, and convert
		them to the local encoding when listing and extracting.
	) Faster loading of ZIP archives with the files stored in a different
		order than the one of the central directory.
	) The -k option of advzip now keeps the access and modification times
		at full precision.
	) Removed the experimental -N option of advzip. The archives created
		with it can be converted with the version 2.6, recompressing
		them without the -N option.
	) Update zopfli to 1.0.3 and to its most recent commit ccf9f05.
	) Fixed a misaligned memory access in zopfli.
	) Fixed out of bounds memory accesses in advmng with invalid MNG files
		having a second IHDR of a different size, a delta image out of
		the frame, or a reversed palette range [Anuragh K.P].
	) Fixed an out of bounds memory read in advzip with invalid ZIP files
		having different sizes for a stored file [Anuragh K.P].
	) Fixed other out of bounds memory accesses in advpng and advmng with
		incomplete palettes, too big images, and images with zero width
		or height [Anuragh K.P].
	) Fixed an out of bounds memory read in advpng and advmng with invalid
		filter types, that could copy unrelated memory in the output.
	) Fixed advzip -x to never write files outside the current directory.
		Absolute paths are extracted as relative ones, and archives with
		".." in the paths are refused.
	) Fixed advzip -a to never store absolute paths when a directory is
		specified with an ending slash, and to not create an empty archive
		when the directory is "." or "..".
	) Fixed the temporary files to never overwrite existing files or follow
		symbolic links created by other users in the same directory.
	) Fixed out of bounds memory reads in the advmng scroll detection with
		images smaller than the scroll range, or of different sizes.
	) Fixed advdef to never drop data from .gz files with more than one
		member. They are now joined in a single member.
	) Fixed advdef to never recompress .gz files with an extra field, like
		the dictzip ones, because it may contain an index of the compressed
		data. They are now left unchanged.
	) Fixed all the tools to never replace the original file with a truncated
		one if the disk is full, and to report the error.
	) Fixed all the tools to recompress the file pointed to by a symbolic
		link, instead of replacing the link with a new file.
	) Fixed advmng -x and advzip -x to never write through an existing
		symbolic link with the name of an extracted file. Now they fail.
	) Keep the permissions, and if possible the owner, of the recompressed
		files. In Windows keep the access control list.
	) Fixed the handling of files bigger than 4GB, of ZIP archives with more
		than 65535 files, and of PNG chunks bigger than 2GB. They are not
		supported, and now they are refused, without any change to the
		original file.
	) Print the control chars present in file names and chunk types in a
		readable form, instead of sending them to the terminal.
	) Build with -O3 if supported by the compiler.
	) Fixed advzip to not delete archives containing only empty files or
		directories, and to create them with the -a option [bug #234].
	) Fixed advzip -x to extract empty files, instead of stopping with
		an error.
	) Fixed advzip -x to check the CRC of the extracted files.
	) Fixed advzip to store the local time in the archives, as expected by
		the other programs, and not the UTC one. Fixed also the listed and
		extracted times, wrong by one hour with the daylight saving time.
	) Fixed the ratio printed by advzip -l when the compressed data is
		bigger than the original.
	) Fixed the RGB images written by advmng with the --lc and --vlc
		options. All the frames after the first had a wrong color type.
	) Fixed advmng -z to not write an invalid file when recompressing a
		MNG without frames.
	) Fixed advmng -a to not delete an existing output file on error.
	) Fixed advmng -x with the -n option to remove the alpha channel also
		from the RGBA images.
	) Accept PNG files with empty IDAT chunks.
	) Accept RGB PNG files with a suggested palette in advpng and advmng -a.
		The palette is ignored and not kept.
	) Check the CRC of the chunks read from PNG and MNG files.
	) Replace the original files with a single atomic operation in Linux
		and in the other POSIX systems.
	) Fixed SourceForge bugs #258, #259, #271, #272, #277, #278, #280,
		#283, #284, #285, #293, #294, #295, #296, #297, #298, #299,
		#311, #312.

AdvanceCOMP Version 2.6 2023/10
	) Update libdeflate to 1.19 [Darik Horn]

AdvanceCOMP Version 2.5 2023/01
	) Fix segmentation fault on invalid MNG size

AdvanceCOMP Version 2.4 2022/11
	) Fix CVE-2022-35014, CVE-2022-35015, CVE-2022-35016, CVE-2022-35017,
		CVE-2022-35018, CVE-2022-35019, CVE-2022-35020
	) Update libdeflate to 1.14

AdvanceCOMP Version 2.3 2022/04
	) Fix compatibility with modern C++ compilers.

AdvanceCOMP Version 2.2 2019/03
	) Fixed multiple crash conditions with invalid PNG/MNG files.

AdvanceCOMP Version 2.1 2018/02
	) Support ZIPs with data descriptor signature.
	) Fixed a crash condition with invalid ZIP data.

AdvanceCOMP Version 2.0 2017/06
	) Added support for reading MNG files with depth of 1, 2, and 4 bits.
	) Added 64 bits binary for Windows.
	) Updated to libdeflate 29-May-2017.
		From https://github.com/ebiggers/libdeflate
		at commit 1726e9e87fb6f98682dfdea2356d5ee58881fe7b.

AdvanceCOMP Version 1.23 2016/11
	) Fixed build issue from source code due missing libdeflate header.

AdvanceCOMP Version 1.22 2016/11
	) Enabled again the command line wildcard expansion in the Windows
		builds. The new MingW compiler was disabling it by default.

AdvanceCOMP Version 1.21 2016/11
	) Added libdeflate support. It's the new default because it provides
		better performance and compression than 7z.
		From https://github.com/ebiggers/libdeflate
		at commit 28cc14994b8b57f590d31a7340c8fffc5cc37d88.
	) Update to the latest zopfli library.
		From https://github.com/google/zopfli
		at commit 6818a0859063b946094fb6f94732836404a0d89a.
	) Windows binaries built with MingW 4.9.3 using the MXE cross compiler at
		commit 62bcdbee56e87c81f1faa105b8777a5879d4e2e with targets
		i686-w64-mingw32 and x86_64-w64-mingw32.
	) DOS binaries built with DJGPP 4.8.5 from
		https://github.com/andrewwutw/build-djgpp

AdvanceCOMP Version 1.20 2015/08
	) Fixed .gz recompression of data bigger than 400 MB.
	) Fixed .gz recompression with -0 and -1 options.
	) Updated to the latest zopfli [Aaron Kaluszka].
	) Preserve the EFS flag in .zip files [Jason Penney].

AdvanceCOMP Version 1.19 2014/03
	) Limited the iterations number to 255 with the -3 option.
	) Added a new -k, --keep-file-time option to advzip [Marco Banfi].
	) Made the Windows binary again compatible with old 686 processors.

AdvanceCOMP Version 1.18 2013/11
	) Added build support for new powerpc architectures.
	) Fixed build with BZIP.

AdvanceCOMP Version 1.17 2013/03
	) Changed to GPL3.
	) Added zopfli support. It's enabled using -4, --shrink-insane.
		You can control the number of iterations with the
		new -i, --iter option.
		Thanks to Darik Horn for the patches.

AdvanceCOMP Version 1.16 2013/03
	) Allowed recompression with files with zero length.
	) Some other minor bugfixes.
	) Now in git repository.

AdvanceCOMP Version 1.15 2005/10
	) Fixed the date displayed with the -l advzip command.
	) The advdef utility now detects the file type from the file
		header instead of using the extension.
	) Fixed a lot of bugs in the 64 bits platforms.

AdvanceCOMP Version 1.14 2005/02
	) Relaxed a consistency check for the local header in zip files.
		The crc and size entries are allowed to contain the real
		value also if a data descriptor is present.
	) Fixed the conversion of RGB images with less than 256 color
		with transparency data.
	) Minor fixes at the documentation.

AdvanceCOMP Version 1.13 2004/11
	) Added support for .svgz files at advdef [rener].
	) Fixed the 8 bit color reduction of 32 bit png files.

AdvanceCOMP Version 1.12 2004/09
	) Fixed a compilation problem with gcc 3.4.

AdvanceCOMP Version 1.11 2004/07
	) Fixed a FreeBSD libc compatibility issue recompressing
		.gz files [Radim Kolar].
	) Fixed a segmentation fault when some invalid
		compressed .zip files are tested.

AdvanceCOMP Version 1.10 2004/04
	) Added support for alpha channel and the new -n option
		at advmng.
	) Fixed the uncompressing error "Invalid compressed data in ..."
		with some GZIP files [Christian Lestrade].

AdvanceCOMP Version 1.9 2003/11
	) Added support for .tgz files at advdef.
	) Added the -a option at advmng to create .mng files from
		a sequence of .png files.

AdvanceCOMP Version 1.8 2003/10
	) Added support for .gz files at advdef.
	) Fixed support for .png files with splitted IDATs.

AdvanceCOMP Version 1.7 2003/08
	) Fixed a Segmentation Fault bug on the advmng -r option on
		the latest gcc.
	) Better and faster (MMX) move recognition in the advmng scroll
		compression.
	) The frame reduction of the advmng utility is now done only if possible.
		The compression process never fails.
	) Added a new -S (--scroll-square) option at advmng.
	) Added a new -v (--verbose) option at advmng to show the
		compression status.
	) Changed the internal ID for the bzip2 and LZMA compression.
		The bzip2 ID is now compatible with the PKWARE specification.
	) Added support for RGB images with alpha channel at the advpng utility.
	) Updated with automake 1.7.6.

AdvanceCOMP Version 1.6 2003/05
	) Added the `-x' option at the advmng utility to export .png files
		from a .mng clip. Useful to compress it in an MPEG file.
	) Fixed the support for zips with additional data descriptors.
	) Updated with autoconf 2.57 and automake 1.7.4.
	) Some fixes for the gcc 3.3 compiler.

AdvanceCOMP Version 1.5 2003/01
	) Splitted from AdvanceSCAN
	) Added the `advdef' compression utility.

AdvanceSCAN Version 1.4 2002/12
	) Fixed a bug in the advmng utility when it was called with
		more than one file in the command line. The program
		was incorrectly adding a PLTE chunk at rgb images.

AdvanceSCAN Version 1.3 2002/11
	) Added the support for the transparency tRNS chunk at the
		advpng utility.
	) Upgraded at the latest Advance Library.
	) Fixes at the docs. [Filipe Estima]
	) Minor changes at the autoconf/automake scripts.

AdvanceSCAN Version 1.2 2002/08
	) Added the advpng utility to compress the PNG files.
	) Added the advmng utility to compress the MNG files.
	) Added a Windows version.
	) Other minor fixes.

AdvanceSCAN Version 1.1 2002/06
	) Fixed an infinite loop bug testing some small damaged zips.
	) Removed some warning compiling with gcc 3.1.

AdvanceSCAN Version 1.0 2002/05
	) First public release.
	) Fixed the compression percentage computation on big files.
	) Added the --pedantic option at the advzip utility. These
		tests are only done if requested.

AdvanceSCAN Version 0.6-beta 2002/05
	) Added the AdvanceZIP utility.
