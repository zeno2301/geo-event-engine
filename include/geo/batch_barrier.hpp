#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>

namespace geo {

// Reusable cyclic barrier. std::barrier is C++20 <barrier> but is not
// available in every toolchain we target (libstdc++ before GCC 11), and
// this version adds a bounded wait, which std::barrier does not offer.
//
// IMPORTANT: the blocking arrive_and_wait() requires that *every* party
// calls it in every cycle — otherwise the waiters hang forever. In a
// worker pool where a worker may legitimately skip a cycle (no batch
// available), use arrive_and_wait_for(): on timeout it releases the
// remaining parties and reports failure, so a skipped cycle degrades
// alignment instead of deadlocking the pool. This is exactly the bug the
// multi-worker soak test guards against.
class BatchBarrier {
public:
    explicit BatchBarrier(std::size_t parties)
        : parties_(parties == 0 ? 1 : parties) {}

    // Blocks until all parties arrive. Only safe when participation is
    // guaranteed for every cycle.
    void arrive_and_wait() {
        std::unique_lock lock(mutex_);
        const std::uint64_t generation = generation_;
        if (++arrived_ == parties_) {
            release(lock, /*completed=*/true);
            return;
        }
        cv_.wait(lock, [&] { return generation != generation_; });
    }

    // Bounded variant. Returns true if the full party count was reached,
    // false if the timeout expired first — in which case the barrier
    // still releases everyone so no caller can block indefinitely.
    template <class Rep, class Period>
    bool arrive_and_wait_for(std::chrono::duration<Rep, Period> timeout) {
        std::unique_lock lock(mutex_);
        const std::uint64_t generation = generation_;
        if (++arrived_ == parties_) {
            release(lock, /*completed=*/true);
            return true;
        }
        cv_.wait_for(lock, timeout, [&] { return generation != generation_; });

        // NOTE: every waiter wakes on the *same* generation bump, so a
        // waiter cannot infer success from "generation changed" — that
        // would report true to parties whose cycle was actually broken
        // by a timeout. The recorded outcome is authoritative.
        if (cycle_completed_) return true;

        // Timed out (or woken by a broken cycle): break it defensively
        // so a party that skipped this cycle cannot strand the others.
        if (generation == generation_) release(lock, /*completed=*/false);
        return false;
    }

private:
    void release(std::unique_lock<std::mutex>& lock, bool completed) {
        cycle_completed_ = completed;
        arrived_ = 0;
        ++generation_;
        lock.unlock();
        cv_.notify_all();
    }

    const std::size_t parties_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::size_t arrived_ = 0;
    std::uint64_t generation_ = 0;
    bool cycle_completed_ = false;  // outcome of the most recent cycle
};

} // namespace geo
