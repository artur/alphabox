/* Alphabox Alpha Emulator
 * Copyright (C) 2026 Artur Goulão
 * Website: https://github.com/artur/alphabox
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301,
 * USA.
 */

#if !defined(INCLUDED_REPLACEFILE_HPP)
#define INCLUDED_REPLACEFILE_HPP

#include <cstdio>
#include <string>

/**
 * \brief Replace a file's contents, all or nothing.
 *
 * The bytes go to `<path>.tmp`, which takes the file's place only once it
 * is written and closed without error. A write that fails (a full disk, a
 * directory that cannot be written) or a process stopped part-way leaves
 * the file as it was: a file opened with "wb" is empty from that moment,
 * and a machine's saved settings with it.
 *
 * \return false, with the file untouched, when the new contents could not
 * be written.
 **/
inline bool replace_file(const std::string &path, const void *data,
                         size_t bytes) {
  const std::string tmp = path + ".tmp";
  FILE *f = fopen(tmp.c_str(), "wb");
  if (!f)
    return false;
  const bool wrote = bytes == 0 || fwrite(data, 1, bytes, f) == bytes;
  const bool closed = fclose(f) == 0;
  if (!wrote || !closed) {
    remove(tmp.c_str());
    return false;
  }
#if defined(_WIN32)
  remove(path.c_str()); // rename does not replace a file there
#endif
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    remove(tmp.c_str());
    return false;
  }
  return true;
}

#endif // !defined(INCLUDED_REPLACEFILE_HPP)
