// Per-session wrapper around Environment::refines (RefineCoordinator) managing
// generation IDs, deadline-bounded waits, and owner synchronization.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

#include "controller/RefineCoordinator.h"
#include "engines/IComposer.h"

namespace ProjectKey {

class RefineSlot {
 public:
  // How long a key that sends the composition waits for its background rerank before sending text as shown.
  static constexpr std::chrono::milliseconds kJoinLimit{30};
  // Hard ceiling when requireSettled is enabled, well below IPC timeouts.
  static constexpr std::chrono::milliseconds kSettledLimit{500};

  uint64_t generation() const { return generation_; }
  void clearGeneration() { generation_ = 0; }

  bool current(const RefineCoordinator& refines) const { return refines.current(generation_); }

  void drop(RefineCoordinator& refines) { refines.drop(std::exchange(generation_, 0)); }

  bool poll(RefineCoordinator& refines) {
    if (!refines.current(generation_)) return false;
    refines.deliver();
    return refines.current(generation_);
  }

  bool submit(RefineCoordinator& refines, IComposer::RefineJob job,
              std::function<void(RefineCoordinator::Apply)> onReady,
              bool incremental, const void* owner) {
    if (!job) return false;
    generation_ = refines.submit(std::move(job), std::move(onReady), incremental, owner);
    return true;
  }

  bool settle(RefineCoordinator& refines,
              const std::function<bool()>& submitFn,
              const std::function<bool()>& syncRefineFn,
              const std::function<bool()>& refinePendingFn,
              const void* owner,
              std::optional<std::chrono::steady_clock::time_point> deadline,
              bool requireSettled) {
    if (!refines.background()) return syncRefineFn();
    if (refines.current(generation_) || submitFn()) {
      const uint64_t gen = std::exchange(generation_, 0);
      const auto now = std::chrono::steady_clock::now();
      const auto limit = deadline ? std::max(*deadline, now) - now : std::chrono::steady_clock::duration(kJoinLimit);
      if (RefineCoordinator::Apply apply = refines.join(gen, limit, !requireSettled)) return apply();
      if (requireSettled) {
        const auto settledDeadline = std::chrono::steady_clock::now() + kSettledLimit;
        if (auto apply = refines.join(gen, kSettledLimit, /*softBidirCutoff=*/true)) return apply();
        if (!refines.current(gen) && refinePendingFn()) {
          const auto remaining = settledDeadline - std::chrono::steady_clock::now();
          if (remaining > std::chrono::milliseconds(0) && submitFn()) {
            const uint64_t retry = std::exchange(generation_, 0);
            if (auto apply = refines.join(retry, remaining, /*softBidirCutoff=*/true)) return apply();
            refines.drop(retry);
          }
        }
      }
      refines.drop(gen);
      return false;
    }
    if (!refinePendingFn()) return false;
    refines.waitOwner(owner);
    return syncRefineFn();
  }

 private:
  uint64_t generation_ = 0;
};

}  // namespace ProjectKey
