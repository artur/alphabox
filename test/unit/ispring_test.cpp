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

/* Unit test of the ISP1040's request ring pointers (isp_ring_index and
 * isp_ring_pending in src/devices/pci/isp1040/Isp1040Regs.hpp), as
 * CIsp1040::run_request_queue walks them: the adapter's out pointer,
 * advanced modulo the ring's length, must meet whatever in pointer the
 * driver wrote, or the queue is replayed for ever. Built with every lane
 * as `ispring_test`; exit status 0 when every check passes.
 */

#include "Isp1040Regs.hpp"

#include <cstdio>
#include <initializer_list>

static int checks = 0, failures = 0;

static void check(bool ok, const char *what, unsigned a = 0, unsigned b = 0) {
  checks++;
  if (!ok) {
    failures++;
    printf("FAIL %s (%u, %u)\n", what, a, b);
  }
}

// The walk of run_request_queue: entries taken until nothing is pending.
static unsigned entries_taken(unsigned out, unsigned in, unsigned length,
                              unsigned limit) {
  unsigned n = 0;
  while (isp_ring_pending(out, in, length) && n < limit) {
    out = (out + 1) % length;
    n++;
  }
  return n;
}

int main() {
  check(!isp_ring_pending(0, 0, 0), "no ring: nothing pending");
  check(!isp_ring_pending(3, 9, 0), "no ring: nothing pending, any pointers");
  check(!isp_ring_pending(5, 5, 16), "equal pointers: empty");
  check(isp_ring_pending(5, 6, 16), "one entry queued");
  check(entries_taken(5, 6, 16, 100) == 1, "one entry is taken once");
  check(entries_taken(14, 2, 16, 100) == 4, "the walk wraps");

  // An in pointer at or past the length: the walk ends, within one turn.
  for (unsigned length : {1u, 2u, 16u, 256u})
    for (unsigned in : {length, length + 1, 2 * length + 3, 0xffffu})
      for (unsigned out : {0u, length - 1}) {
        const unsigned n = entries_taken(out, in, length, 4 * length + 8);
        check(n < length, "an in pointer past the ring is met in one turn",
              in, length);
      }
  check(!isp_ring_pending(0, 16, 16), "in == length is the ring's start");
  check(isp_ring_index(0xffff, 16) == 15, "the index is the remainder");

  printf("ispring: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
