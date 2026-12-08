/* SPDX-License-Identifier: Dual BSD/GPL */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "keystone-lease-load.h"

int main(void)
{
  struct keystone_lease_sample old = { 1000000000ULL, 500000000ULL, 1, true };
  struct keystone_lease_sample now = old;
  unsigned int lower = 0, floor = 0, i;

  now.lease_ns += 20000000;
  assert(keystone_lease_busy(&old, &now) == 100);
  now.wait_ns += 20000000;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.wait_ns -= 10000000;
  assert(keystone_lease_busy(&old, &now) == 50);
  now.wait_ns = old.wait_ns + 19999999;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.wait_ns = old.wait_ns + 21000000;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.wait_ns = old.wait_ns - 1;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.wait_ns = old.wait_ns;
  now.entries++;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.entries = old.entries;
  now.active = false;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.active = true;
  now.lease_ns = old.lease_ns;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.lease_ns--;
  assert(keystone_lease_busy(&old, &now) == 0);
  now.lease_ns = old.lease_ns + 1000000000000000000ULL;
  assert(keystone_lease_busy(&old, &now) == 100);
  old.active = false;
  assert(keystone_lease_busy(&old, &now) == 0);

  assert(keystone_lease_target(0, 375000, 1500000, 80) == 0);
  assert(keystone_lease_target(100, 375000, 1500000, 80) == 1500000);
  assert(keystone_lease_target(80, 375000, 1500000, 80) == 1500000);
  assert(keystone_lease_target(50, 375000, 1500000, 80) == 937500);
  assert(keystone_lease_target(100, 375000, 750000, 80) == 750000);
  assert(keystone_lease_target(100, 750000, 375000, 80) == 0);
  assert(keystone_lease_target(50, 750000, 750000, 80) == 750000);

  floor = keystone_lease_filter(floor, 1500000, &lower, 5);
  assert(floor == 1500000 && lower == 0);
  for (i = 0; i < 4; i++) {
    floor = keystone_lease_filter(floor, 0, &lower, 5);
    assert(floor == 1500000);
  }
  floor = keystone_lease_filter(floor, 1500000, &lower, 5);
  assert(lower == 0);
  for (i = 0; i < 5; i++)
    floor = keystone_lease_filter(floor, 0, &lower, 5);
  assert(floor == 0 && lower == 0);
  assert(keystone_lease_filter(1500000, 0, &lower, 1) == 0);
  puts("PASS: residency deltas, resets, long intervals, caps and hysteresis");
  return 0;
}
