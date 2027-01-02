// Copyright 2027 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
//
// Included inside mitsume_cpu in the pinned Linux worker. The pool keeps
// its single-dispatch lock, wakeups, nested fallback and worker lifetimes.
// A notification is a hint, not ownership of a particular chunk.
class MozkeyRanges {
 public:
  using Fn = void (*)(void*, int32_t, int32_t);

  // Called by the dispatcher only, after the previous run has completed.
  void Publish(int32_t n, int32_t chunks, Fn fn, void* ctx) {
    n_ = n;
    width_ = 1 + (n - 1) / chunks;
    fn_ = fn;
    ctx_ = ctx;
    remaining_.store(chunks - 1, std::memory_order_relaxed);
    available_.store(chunks - 1, std::memory_order_release);
  }

  // Reserve range zero for the dispatcher. Helpers that have not yet
  // started running need not be scheduled before the operation can finish.
  void Lead() {
    fn_(ctx_, 0, width_);
    while (Help()) {}
  }

  bool Help() {
    int32_t index = available_.load(std::memory_order_relaxed);
    while (index > 0) {
      // Do not read ANY non-atomic job state before a successful claim.
      // A late wakeup may claim a range of a newer job. The acquire pairs
      // with that job's publication, even if its range count is identical.
      if (!available_.compare_exchange_weak(index, index - 1,
                                           std::memory_order_acquire,
                                           std::memory_order_relaxed)) {
        continue;
      }
      const int64_t begin = static_cast<int64_t>(index) * width_;
      if (begin < n_) {
        fn_(ctx_, static_cast<int32_t>(begin),
            static_cast<int32_t>(std::min<int64_t>(n_, begin + width_)));
      }
      // End all accesses to this job before returning the claim.
      remaining_.fetch_sub(1, std::memory_order_acq_rel);
      return true;
    }
    return false;
  }

  bool Done() const { return remaining_.load(std::memory_order_acquire) == 0; }

  void Retire() {
    fn_ = nullptr;
    ctx_ = nullptr;
  }

 private:
  std::atomic<int32_t> available_{0};
  std::atomic<int32_t> remaining_{0};
  int32_t n_ = 0;
  int32_t width_ = 0;
  Fn fn_ = nullptr;
  void* ctx_ = nullptr;
};
