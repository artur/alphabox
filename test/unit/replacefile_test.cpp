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

/* Unit test of replace_file (src/common/ReplaceFile.hpp), which the Marvel
 * boards' console NVRAM is saved with: new contents take the file's place,
 * and contents that cannot be written leave it as it was. Built with every
 * lane as `replacefile_test`; exit status 0 when every check passes.
 */

#include "ReplaceFile.hpp"

#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <vector>
#if defined(_WIN32)
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#define rmdir _rmdir
#else
#include <unistd.h>
#endif

static int checks = 0, failures = 0;

static void check(bool ok, const char *what) {
  checks++;
  if (!ok) {
    failures++;
    printf("FAIL %s\n", what);
  }
}

static std::string slurp(const std::string &path) {
  std::string s;
  if (FILE *f = fopen(path.c_str(), "rb")) {
    char b[256];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0)
      s.append(b, n);
    fclose(f);
  }
  return s;
}

int main() {
  const char *t = getenv("TMPDIR");
  const std::string path =
      std::string(t && *t ? t : ".") + "/replacefile_test.bin";
  const std::string tmp = path + ".tmp";
  remove(path.c_str());
  remove(tmp.c_str());
  rmdir(tmp.c_str());

  check(replace_file(path, "first", 5), "a new file is written");
  check(slurp(path) == "first", "it holds the bytes");
  check(replace_file(path, "second!", 7), "an existing file is replaced");
  check(slurp(path) == "second!", "it holds the new bytes");
  check(slurp(tmp).empty(), "the temporary file is gone");

  // The new contents cannot be written: a directory is where they would go.
  check(mkdir(tmp.c_str(), 0700) == 0, "(set-up) the blocking directory");
  check(!replace_file(path, "third", 5), "a failed write is reported");
  check(slurp(path) == "second!", "and the file is as it was");
  rmdir(tmp.c_str());

  check(replace_file(path, "", 0), "empty contents are contents");
  check(slurp(path).empty(), "the file is empty");
  remove(path.c_str());

  printf("replacefile: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
