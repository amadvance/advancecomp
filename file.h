/*
 * This file is part of the Advance project.
 *
 * Copyright (C) 2002, 2004 Andrea Mazzoleni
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

#ifndef __FILE_H
#define __FILE_H

#include "except.h"

#include <string>

bool file_exists(const std::string& file);
bool file_exists(const std::string& file, struct stat& st);
bool file_is_utf8(const std::string& s);
void file_utime(const std::string& path, time_t tod);
void file_utime(const std::string& path, const struct stat& st);
unsigned long long file_size(const std::string& path);
void file_mktree(const std::string& path1);

std::string file_follow(const std::string& path);
FILE* file_create(const std::string& path);
FILE* file_temp(const std::string& path, std::string& path_temp);
void file_replace(const std::string& path_temp, const std::string& path);
std::string file_name(const std::string& file) throw ();
std::string file_dir(const std::string& file) throw ();
std::string file_basename(const std::string& file) throw ();

#endif

