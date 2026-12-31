#include "schedule.hpp"

#include <algorithm>
#include <stdexcept>

#include "../instance.hpp"

namespace quorumkit::backup {
namespace {

uint64_t After(uint64_t now, uint64_t delay) {
  if (delay > UINT64_MAX - now) throw std::overflow_error("Backup clock exhausted");
  return now + delay;
}

// A stable offset keeps groups on one machine from checking together.
// The hash only chooses timing. It never identifies a recovery point.
uint64_t Offset(std::string_view instance, std::string_view destination) {
  uint64_t hash = 14695981039346656037ULL;
  for (const auto name : {instance, destination}) {
    for (const unsigned char byte : name) hash = (hash ^ byte) * 1099511628211ULL;
    hash *= 1099511628211ULL;
  }
  return hash;
}

}  // namespace

Schedule::Schedule(Timing timing, std::string_view instance, std::string_view destination, uint64_t now,
                   uint64_t verified_index, bool overdue)
    : timing_(timing), now_(now), covered_(verified_index) {
  if (instance.empty() || destination.empty() || timing.interval_ms == 0 || !timing.attempt_ms ||
      timing.attempt_ms > timing.job_ms || !timing.retry_ms || timing.retry_ms > timing.max_retry_ms) {
    throw std::invalid_argument("Check the backup schedule and time limits");
  }

  const auto offset = Offset(instance, destination);
  jitter_.seed(offset);
  if (timing.interval_ms) {
    next_check_ = overdue ? now : After(now, offset % *timing.interval_ms);
  }
}

void Schedule::Advance(uint64_t now) {
  if (now < now_) throw std::invalid_argument("Backup time moved backwards");
  now_ = now;
}

void Schedule::Observe(uint64_t now, uint64_t index) {
  Advance(now);
  if (!next_check_ || now < *next_check_) return;

  // Jump directly to the next aligned tick. A missed interval adds no
  // work of its own. Only the latest desired position needs a copy.
  const auto interval = *timing_.interval_ms;
  const auto elapsed = now - *next_check_;
  next_check_ = After(now, interval - elapsed % interval);
  Request(index);
}

void Schedule::Request(uint64_t minimum_index) {
  if (minimum_index <= covered_ || (job_ && minimum_index <= job_->minimum_index)) return;
  pending_ = std::max(pending_.value_or(0), minimum_index);
}

std::optional<Attempt> Schedule::Start(uint64_t now) {
  Advance(now);
  if (stopped_ || running_ || !Pending()) return std::nullopt;

  // Keep the original job during backoff. A newer desired cut waits
  // separately so a retry can use the same prepared bytes and key.
  if (!job_) {
    job_ = Job{*pending_, After(now, timing_.job_ms), now, timing_.retry_ms};
    pending_.reset();
  }
  if (now < job_->retry_at) return std::nullopt;
  if (now >= job_->end) {
    stopped_ = true;
    return std::nullopt;
  }

  const auto left = job_->end - now;
  running_ = Attempt{NewInstance(), job_->minimum_index, now + std::min(timing_.attempt_ms, left)};
  return running_;
}

bool Schedule::Expired(uint64_t now) {
  Advance(now);
  return running_ && now >= running_->deadline_ms;
}

void Schedule::Retry(uint64_t now) {
  const auto delay = job_->backoff - jitter_() % (job_->backoff / 2 + 1);
  if (now >= job_->end || delay >= job_->end - now) {
    stopped_ = true;
    return;
  }

  job_->retry_at = now + delay;
  // Cap before doubling so a large configured ceiling cannot wrap.
  job_->backoff += std::min(job_->backoff, timing_.max_retry_ms - job_->backoff);
}

bool Schedule::Finish(uint64_t now, uint64_t ticket, Outcome outcome, uint64_t verified_index) {
  // An old completion cannot advance the clock or release a new handle.
  if (!running_ || running_->ticket != ticket) return false;
  Advance(now);
  const auto minimum = running_->minimum_index;
  if (outcome == Outcome::kVerified && verified_index < minimum) {
    throw std::invalid_argument("Receipt does not cover the requested cut");
  }

  running_.reset();
  if (outcome == Outcome::kVerified) {
    covered_ = verified_index;
    if (pending_ && *pending_ <= covered_) pending_.reset();
    job_.reset();
  } else if (outcome == Outcome::kTransient) {
    Retry(now);
  } else {
    stopped_ = true;
  }
  return true;
}

}  // namespace quorumkit::backup
