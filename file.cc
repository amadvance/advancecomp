/*
 * This file is part of the Advance project.
 *
 * Copyright (C) 2002, 2004, 2005 Andrea Mazzoleni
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

#if defined(__WIN32__)
#include <windows.h>
#endif

#include "file.h"

#include <zlib.h>

using namespace std;

/**
 * Get the length of the UTF-8 multibyte char at the specified position.
 * \return 0 if it's not a valid one.
 */
static size_t utf8_length(const string& s, size_t pos)
{
	unsigned char c = s[pos];
	size_t len;

	if (c >= 0xC2 && c <= 0xDF)
		len = 2;
	else if (c >= 0xE0 && c <= 0xEF)
		len = 3;
	else if (c >= 0xF0 && c <= 0xF4)
		len = 4;
	else
		return 0;

	if (len > s.length() - pos)
		return 0;

	for (size_t i = 1; i < len; ++i)
		if (((unsigned char)s[pos + i] & 0xC0) != 0x80)
			return 0;

	// Exclude overlong sequences, surrogates and values above U+10FFFF.
	unsigned char next = s[pos + 1];
	if ((c == 0xE0 && next < 0xA0) || (c == 0xED && next >= 0xA0)
		|| (c == 0xF0 && next < 0x90) || (c == 0xF4 && next >= 0x90))
		return 0;

	return len;
}

bool file_is_utf8(const string& s)
{
	for (size_t i = 0; i < s.length(); ) {
		size_t len = (unsigned char)s[i] < 0x80 ? 1 : utf8_length(s, i);
		if (!len)
			return false;
		i += len;
	}
	return true;
}

string printable(const string& s)
{
	string r;

	for (size_t i = 0; i < s.length(); ++i) {
		unsigned char c = s[i];

		if (c < 0x20 || c == 0x7F) {
			r += '^';
			r += (char)(c ^ 0x40);
			continue;
		}

#if !defined(__WIN32__) && !defined(__MSDOS__)
		// the control chars from 0x80 to 0x9F, as single bytes or encoded in UTF-8.
		// In Windows and DOS they are instead normal letters of the console code page.
		size_t len = utf8_length(s, i);
		if (len == 2 && c == 0xC2 && (unsigned char)s[i + 1] < 0xA0) {
			r += '?';
			++i;
			continue;
		}
		if (len != 0) {
			r.append(s, i, len);
			i += len - 1;
			continue;
		}
		if (c >= 0x80 && c < 0xA0) {
			r += '?';
			continue;
		}
#endif

		r += (char)c;
	}

	return r;
}

crc_t crc_compute(const char* data, unsigned len)
{
	return crc32(0, (unsigned char*)data, len);
}

crc_t crc_compute(crc_t pred, const char* data, unsigned len)
{
	return crc32(pred, (unsigned char*)data, len);
}

filepath::filepath()
{
}

filepath::filepath(const filepath& A)
	: file(A.file)
{
}

filepath::filepath(const string& Afile)
	: file(Afile)
{
}

filepath::~filepath()
{
}

void filepath::file_set(const string& Afile)
{
	file = Afile;
}

infopath::infopath()
{
	readonly = true;
	good = false;
	size = 0;
}

infopath::infopath(const infopath& A)
	: filepath(A), good(A.good), size(A.size), readonly(A.readonly)
{
}

infopath::infopath(const string& Afile, bool Agood, unsigned Asize, bool Areadonly)
	: filepath(Afile), good(Agood), size(Asize), readonly(Areadonly)
{
}

infopath::~infopath()
{
}

void infopath::good_set(bool Agood)
{
	good = Agood;
}

void infopath::size_set(unsigned Asize)
{
	size = Asize;
}

void infopath::readonly_set(bool Areadonly)
{
	readonly = Areadonly;
}

/**
 * Check if a file exists.
 */
bool file_exists(const string& path)
{
	struct stat s;
	return file_exists(path, s);
}

bool file_exists(const string& path, struct stat& s)
{
	if (stat(path.c_str(), &s) != 0) {
		if (errno != ENOENT)
			throw error() << "Failed stat file " << path;

		return false;
	}

	return !S_ISDIR(s.st_mode);
}

/**
 * Write a whole file.
 */
void file_write(const string& path, const char* data, unsigned size)
{
	FILE* f = fopen(path.c_str(), "wb");
	if (!f)
		throw error() << "Failed open for write file " << path;

	if (fwrite(data, size, 1, f) != 1) {
		fclose(f);

		remove(path.c_str());

		throw error() << "Failed write file " << path;
	}

	if (fclose(f) != 0) {
		remove(path.c_str());

		throw error() << "Failed write file " << path;
	}
}

/**
 * Read a whole file.
 */
void file_read(const string& path, char* data, unsigned size)
{
	file_read(path, data, 0, size);
}

/**
 * Read a whole file.
 */
void file_read(const string& path, char* data, unsigned offset, unsigned size)
{
	FILE* f = fopen(path.c_str(), "rb");
	if (!f)
		throw error() << "Failed open for read file " << path;

	if (fseek(f, offset, SEEK_SET) != 0) {
		fclose(f);

		throw error() << "Failed seek file " << path;
	}

	if (fread(data, size, 1, f) != 1) {
		fclose(f);

		throw error() << "Failed read file " << path;
	}

	fclose(f);
}

/**
 * Set the time of a file.
 */
void file_utime(const string& path, time_t tod)
{
	struct utimbuf u;

	u.actime = tod;
	u.modtime = tod;

	if (utime(path.c_str(), &u) != 0)
		throw error() << "Failed utime file " << path;
}

/**
 * Set the access and modification time of a file, taking them from another one.
 * The precision is less than a second only if supported by the system.
 */
void file_utime(const string& path, const struct stat& st)
{
#if HAVE_UTIMENSAT && HAVE_STRUCT_STAT_ST_MTIM
	struct timespec tv[2];

	tv[0] = st.st_atim;
	tv[1] = st.st_mtim;

	if (utimensat(AT_FDCWD, path.c_str(), tv, AT_SYMLINK_NOFOLLOW) != 0)
		throw error() << "Failed utime file " << path;
#else
	struct utimbuf u;

	u.actime = st.st_atime;
	u.modtime = st.st_mtime;

	if (utime(path.c_str(), &u) != 0)
		throw error() << "Failed utime file " << path;
#endif
}

/**
 * Get the size of a file.
 */
unsigned long long file_size(const string& path)
{
	struct stat s;
	if (stat(path.c_str(), &s) != 0)
		throw error() << "Failed stat file " << path;

	return s.st_size;
}

/**
 * Get the crc of a file.
 */
crc_t file_crc(const string& path)
{
	unsigned long long size = file_size(path);
	if (size > UINT_MAX)
		throw error_unsupported() << "File bigger than 4GB is not supported " << path;

	char* data = (char*)operator new(size);

	try {
		file_read(path, data, size);
	} catch (...) {
		operator delete(data);
		throw;
	}

	crc_t crc = crc_compute(data, size);

	operator delete(data);

	return crc;
}

/**
 * Copy a file.
 */
void file_copy(const string& path1, const string& path2)
{
	unsigned long long size = file_size(path1);
	if (size > UINT_MAX)
		throw error_unsupported() << "File bigger than 4GB is not supported " << path1;

	char* data = (char*)operator new(size);

	try {
		file_read(path1, data, size);
		file_write(path2, data, size);
	} catch (...) {
		operator delete(data);
		throw;
	}

	operator delete(data);
}

/**
 * Move a file.
 */
void file_move(const string& path1, const string& path2)
{
	if (rename(path1.c_str(), path2.c_str()) != 0
		&& errno == EXDEV) {

		try {
			file_copy(path1, path2);
		} catch (...) {
			try {
				file_remove(path2);
			} catch (...) {
			}
			throw error() << "Failed move of " << path1 << " to " << path2;
		}

		file_remove(path1);
	}
}

/**
 * Remove a file.
 */
void file_remove(const string& path1)
{
	if (remove(path1.c_str()) != 0) {
		throw error() << "Failed remove of " << path1;
	}
}

/**
 * Rename a file.
 */
void file_rename(const string& path1, const string& path2)
{
	if (rename(path1.c_str(), path2.c_str()) != 0) {
		throw error() << "Failed rename of " << path1 << " to " << path2;
	}
}

/**
 * Randomize a name file.
 */
string file_randomize(const string& path, int n) throw ()
{
	ostringstream os;

	size_t pos = path.rfind('.');

	if (pos == string::npos)
		os << path << ".";
	else
		os << string(path, 0, pos + 1);

	os << n << ends;

	return os.str();
}

#if HAVE_FCHMOD && HAVE_FCHOWN && !defined(__MSDOS__)
#define USE_FILE_MODE 1
#endif

#if USE_FILE_MODE
/**
 * Give to an open file the owner and the permissions of another one.
 * The new file is never accessible by more users than the other one.
 * \return 0 on success.
 */
static int file_mode_copy(int fd, const struct stat& st)
{
	// not the setuid, setgid and sticky bits
	mode_t mode = st.st_mode & (S_IRWXU | S_IRWXG | S_IRWXO);

	// usually only root can change the owner, but any user can change the group to another of its own
	if (fchown(fd, st.st_uid, st.st_gid) != 0
		&& fchown(fd, (uid_t)-1, st.st_gid) != 0) {
		// the group is a different one, so allow it only what is allowed to everyone
		mode &= ~S_IRWXG | ((mode & S_IRWXO) << 3);
	}

	// after changing the owner, because it can reset the mode
	return fchmod(fd, mode);
}
#endif

/**
 * If the path is a symbolic link, get the path of the file it points to.
 * It must be called only one time, before reading a file that is going to be replaced,
 * to replace the same file that was read, and not the link.
 * Any other path is returned unchanged, also if it doesn't exist.
 */
string file_follow(const string& path)
{
#if !defined(__WIN32__) && !defined(__MSDOS__)
	struct stat st;

	if (lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
		char* real = realpath(path.c_str(), 0);
		if (!real)
			throw error() << "Failed to follow the symbolic link " << path;

		string r = real;
		free(real);
		return r;
	}
#endif

	return path;
}

/**
 * Create and open for writing an extracted file.
 * An existing file is overwritten, but a symbolic link is never followed, because
 * it may point to any other file.
 * \return The opened file, or 0 on error.
 */
FILE* file_create(const string& path)
{
	int flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_BINARY
	flags |= O_BINARY;
#endif
#ifdef O_NOFOLLOW
	flags |= O_NOFOLLOW;
#endif

	int fd = open(path.c_str(), flags, 0666);
	if (fd < 0)
		return 0;

	FILE* f = fdopen(fd, "wb");
	if (!f)
		close(fd);

	return f;
}

/**
 * Create and open for writing a new temporary file in the same directory of the specified path.
 * An existing file is never opened, and a symbolic link is never followed, because
 * other users may be able to write in the same directory, and the name is predictable.
 * If the file to replace exists, the temporary one gets the same owner and permissions
 * before writing any data.
 * \param path Path of the file that the temporary one is going to replace.
 * \param path_temp Where to put the path of the temporary file.
 * \return The opened file.
 */
FILE* file_temp(const string& path, string& path_temp)
{
	int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_BINARY
	flags |= O_BINARY;
#endif

	// without a file to replace use the same permissions of fopen()
	mode_t mode = 0666;

#if USE_FILE_MODE
	struct stat st;
	if (stat(path.c_str(), &st) == 0) {
		// never replace a device or a pipe
		if (!S_ISREG(st.st_mode))
			throw error() << "Not a regular file " << path;
		mode = 0600;
	} else {
		if (errno != ENOENT)
			throw error() << "Failed stat file " << path;
	}
#endif

	for (unsigned i = 0; i < 1000; ++i) {
		ostringstream os;

		os << path << ".tmp" << time(0);
		if (i)
			os << "." << i;

		int fd = open(os.str().c_str(), flags, mode);
		if (fd < 0) {
			if (errno == EEXIST)
				continue;
			throw error() << "Failed open for writing " << os.str();
		}

#if USE_FILE_MODE
		if (mode == 0600 && file_mode_copy(fd, st) != 0) {
			close(fd);
			remove(os.str().c_str());
			throw error() << "Failed setting the permissions of " << os.str();
		}
#endif

		FILE* f = fdopen(fd, "wb");
		if (!f) {
			close(fd);
			remove(os.str().c_str());
			throw error() << "Failed open for writing " << os.str();
		}

		path_temp = os.str();
		return f;
	}

	throw error() << "Failed creation of a temporary file for " << path;
}

/**
 * Replace a file with a temporary one created with file_temp().
 * If the old file cannot be replaced it's kept, and the temporary one is removed.
 * \param path_temp Path of the temporary file, already closed.
 * \param path Path of the file to replace. It may not exist.
 */
void file_replace(const string& path_temp, const string& path)
{
#if defined(__WIN32__)
	if (access(path.c_str(), F_OK) == 0) {
		// keeps the access control list and the attributes of the old file
		if (ReplaceFileA(path.c_str(), path_temp.c_str(), 0, 0, 0, 0))
			return;

		// it may fail after having already removed the old file, and then the temporary one is the only copy
		if (access(path.c_str(), F_OK) == 0) {
			remove(path_temp.c_str());
			throw error() << "Failed replace of " << path;
		}
	}
#elif defined(__MSDOS__)
	if (access(path.c_str(), F_OK) == 0) {
		// delete the old file, because rename() may not replace it
		if (remove(path.c_str()) != 0) {
			remove(path_temp.c_str());
			throw error() << "Failed delete of " << path;
		}
	}
#endif

	// rename the new version with the correct name, replacing the old one in a single operation if it still exists
	if (rename(path_temp.c_str(), path.c_str()) != 0) {
#if !defined(__WIN32__) && !defined(__MSDOS__)
		remove(path_temp.c_str());
#endif
		throw error() << "Failed rename of " << path_temp << " to " << path;
	}
}

/**
 * Get the directory from a path.
 */
string file_dir(const string& path) throw ()
{
	size_t pos = path.rfind('/');
	if (pos == string::npos) {
		return "";
	} else {
		return string(path, 0, pos + 1);
	}
}

/**
 * Get the file name from a path.
 */
string file_name(const string& path) throw ()
{
	size_t pos = path.rfind('/');
	if (pos == string::npos) {
		return path;
	} else {
		return string(path, pos + 1);
	}
}

/**
 * Get the basepath (path without extension) from a path.
 */
string file_basepath(const string& path) throw ()
{
	size_t dot = path.rfind('.');
	if (dot == string::npos)
		return path;
	else
		return string(path, 0, dot);
}

/**
 * Get the basename (name without extension) from a path.
 */
string file_basename(const string& path) throw ()
{
	string name = file_name(path);
	size_t dot = name.rfind('.');
	if (dot == string::npos)
		return name;
	else
		return string(name, 0, dot);
}

/**
 * Get the extension from a path.
 */
string file_ext(const string& path) throw ()
{
	string name = file_name(path);
	size_t dot = name.rfind('.');
	if (dot == string::npos)
		return "";
	else
		return string(name, dot);
}

/**
 * Compare two path.
 */
int file_compare(const string& path1, const string& path2) throw ()
{
	return strcasecmp(path1.c_str(), path2.c_str());
}

/**
 * Convert a path to the C format.
 */
string file_adjust(const string& path) throw ()
{
	string r;
	for (unsigned i = 0; i < path.length(); ++i) {
		if (path[i] == '\\' || path[i] == '/') {
			if (i + 1 < path.length())
				r.insert(r.length(), 1, '/');
		} else {
			r.insert(r.length(), 1, path[i]);
		}

	}
	return r;
}

/**
 * Make a drectory tree.
 */
void file_mktree(const std::string& path)
{
	string dir = file_dir(path);
	string name = file_name(path);

	if (dir.length() && dir[dir.length() - 1] == '/')
		dir.erase(dir.length() - 1, 1);

	if (dir.length()) {
		file_mktree(dir);

		struct stat s;
		if (stat(dir.c_str(), &s) != 0) {
			if (errno != ENOENT)
				throw error() << "Failed stat dir " << dir;
#if HAVE_FUNC_MKDIR_ONEARG
			if (mkdir(dir.c_str()) != 0)
#else
			if (mkdir(dir.c_str(), S_IRUSR | S_IWUSR | S_IXUSR | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH) != 0)
#endif
				throw error() << "Failed mkdir " << dir;
		} else {
			if (!S_ISDIR(s.st_mode))
				throw error() << "Failed mkdir " << dir << " because a file with the same name exists";
		}
	}
}

