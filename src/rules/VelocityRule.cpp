#include "payguard/rules/VelocityRule.h"

#include <stdexcept>

namespace payguard {

VelocityRule::VelocityRule(int maxTxns, std::int64_t windowSeconds, double score,
                           std::int64_t pairWindowSeconds, Money pairMaxAmount)
    : maxTxns_(maxTxns), windowSeconds_(windowSeconds), score_(score),
      pairWindowSeconds_(pairWindowSeconds), pairMaxAmount_(pairMaxAmount) {
    if (maxTxns < 1 || static_cast<std::size_t>(maxTxns) >= CardProfile::kMaxRecentAttempts) {
        throw std::invalid_argument("velocity: max_txns must be between 1 and " +
                                    std::to_string(CardProfile::kMaxRecentAttempts - 1));
    }
    if (windowSeconds < 1 || windowSeconds > CardProfile::kRetentionSeconds) {
        throw std::invalid_argument("velocity: window_seconds must be between 1 and " +
                                    std::to_string(CardProfile::kRetentionSeconds));
    }
    if (pairWindowSeconds < 0 || pairWindowSeconds > windowSeconds ||
        pairMaxAmount < 0 || pairMaxAmount > kMaxAmount ||
        (pairWindowSeconds == 0) != (pairMaxAmount == 0)) {
        throw std::invalid_argument("velocity: pair_window_seconds and pair_max_rupees must "
                                    "both be zero or positive, within the window and amount limits");
    }
}

RuleResult VelocityRule::evaluate(const Transaction& txn, const CardProfile& profile) const {
    // Window is (now - windowSeconds, now]. The current attempt is not yet in
    // the profile, so it triggers once maxTxns earlier attempts are in window.
    const std::int64_t since = txn.timestamp - windowSeconds_ + 1;
    const auto limit = static_cast<std::size_t>(maxTxns_);
    if (profile.countAttemptsSince(since, limit) >= limit) {
        return RuleResult::hit(score_, name());
    }
    const auto& recent = profile.recentAttempts();
    if (pairWindowSeconds_ > 0 && txn.amount <= pairMaxAmount_ && !recent.empty()) {
        const auto& previous = recent.back();
        if (previous.amount <= pairMaxAmount_ && previous.timestamp <= txn.timestamp &&
            previous.timestamp > txn.timestamp - pairWindowSeconds_) {
            return RuleResult::hit(score_, name());
        }
    }
    return RuleResult::pass();
}

}  // namespace payguard
