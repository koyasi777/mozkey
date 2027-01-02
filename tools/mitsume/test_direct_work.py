# Copyright 2027 Mozkey contributors
# SPDX-License-Identifier: BSD-3-Clause
"""Exercise the Linux range scheduler without weights or model dependencies."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

PROGRAM = r"""
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <thread>
#include <vector>
#include "direct_work.h"

struct Job {
  int size = 0;
  std::array<std::atomic<int>, 129> counts{};
  void check() {
    for (int i = 0; i < 129; ++i) assert(counts[i].exchange(0) == (i < size));
  }
  static void visit(void* opaque, int32_t first, int32_t last) {
    auto& job = *static_cast<Job*>(opaque);
    assert(0 <= first && first < last && last <= job.size);
    for (int i = first; i < last; ++i) ++job.counts[i];
  }
};

int main() {
  MozkeyRanges work;
  Job jobs[2];
  assert(!work.Help());
  // Even with no helpers scheduled, no range is left behind.
  for (int n = 1; n <= 129; ++n) {
    for (int width = 1; width <= std::min(n, 32); ++width) {
      jobs[0].size = n;
      work.Publish(n, width, Job::visit, jobs);
      work.Lead();
      assert(work.Done());
      work.Retire();
      assert(!work.Help());
      jobs[0].check();
    }
  }
  // A claimed callback still owns its context until it finishes.
  struct Gate { std::atomic<bool> entered{false}, leave{false}; } gate;
  work.Publish(2, 2, [](void* data, int32_t first, int32_t) {
    if (!first) return;
    auto* g = static_cast<Gate*>(data);
    g->entered = true;
    while (!g->leave) std::this_thread::yield();
  }, &gate);
  std::thread delayed([&]{ assert(work.Help()); });
  while (!gate.entered) std::this_thread::yield();
  work.Lead();
  assert(!work.Done());
  gate.leave = true;
  delayed.join();
  assert(work.Done());
  work.Retire();

  // Helpers can be late, including across publications with equal counts.
  std::atomic<bool> done{false};
  std::vector<std::thread> helpers;
  for (int i = 0; i < 7; ++i) helpers.emplace_back([&]{
    while (!done.load()) if (!work.Help()) std::this_thread::yield();
  });
  for (int i = 0; i < 20000; ++i) {
    Job& job = jobs[i % 2];
    job.size = 1 + ((i * 43) % 129);
    work.Publish(job.size, std::min(8, job.size), Job::visit, &job);
    work.Lead();
    while (!work.Done()) std::this_thread::yield();
    work.Retire();
    job.check();
  }
  done = true;
  for (auto& t : helpers) t.join();
}
"""


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("c++"),
                     "Linux C++ compiler required")
class DirectWorkTest(unittest.TestCase):
    def test_partition_and_completion(self):
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "direct-work"
            subprocess.run(["c++", "-std=c++17", "-O2", "-pthread", "-Wall",
                            "-Wextra", "-Werror", "-I", str(Path(__file__).parent),
                            "-x", "c++", "-", "-o", exe],
                           input=PROGRAM, text=True, check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=60)
