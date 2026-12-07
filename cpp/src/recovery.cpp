#include "quorumkit/recovery.hpp"

#include <limits>
#include <utility>

namespace quorumkit {

std::optional<RecoveredReplica> RecoverReplica(Storage& storage, LogPosition snapshot,
                                               const VerifySnapshot& verify_snapshot, std::error_code& ec) {
  const auto base = snapshot.index;
  if ((base == 0) != (snapshot.term == 0) || base == std::numeric_limits<uint64_t>::max()) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return std::nullopt;
  }

  TermVote durable;
  ec = storage.LoadTermVote(durable);
  if (ec) {
    return std::nullopt;
  }

  const auto first = storage.FirstIndex();
  if (first == 0 || first > base + 1 || snapshot.term > durable.term) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return std::nullopt;
  }

  const auto base_term = storage.Term(base);
  const auto last_on_disk = storage.LastIndex();
  if (first <= base && base <= last_on_disk && !base_term) {
    ec = std::make_error_code(std::errc::illegal_byte_sequence);
    return std::nullopt;
  }

  const bool conflicting = base_term && *base_term != snapshot.term;
  if (conflicting || last_on_disk < base) {
    // Publication can finish before the log catches up to the snapshot.
    // Check the snapshot before discarding entries in recovery.
    ec = verify_snapshot ? verify_snapshot(snapshot) : std::make_error_code(std::errc::invalid_argument);
    if (ec) {
      return std::nullopt;
    }
  }

  if (conflicting) {
    ec = storage.ReplaceSuffix(first - 1, {});
    if (ec) {
      return std::nullopt;
    }
  }

  if (storage.LastIndex() < base) {
    ec = storage.CompactPrefix(base + 1);
    if (ec) {
      return std::nullopt;
    }
  }

  auto last = snapshot;
  std::vector<uint64_t> terms;
  const auto last_index = storage.LastIndex();
  if (last_index < base) {
    ec = std::make_error_code(std::errc::state_not_recoverable);
    return std::nullopt;
  }

  if (last_index - base > terms.max_size()) {
    ec = std::make_error_code(std::errc::file_too_large);
    return std::nullopt;
  }

  terms.reserve(static_cast<std::size_t>(last_index - base));
  while (last.index < last_index) {
    const auto term = storage.Term(last.index + 1);
    if (!term || *term == 0 || *term < last.term || *term > durable.term) {
      ec = std::make_error_code(std::errc::illegal_byte_sequence);
      return std::nullopt;
    }

    last = {.term = *term, .index = last.index + 1};
    terms.push_back(*term);
  }

  // A recovered vote takes slot zero even if its peer left the configuration.
  auto replica =
      Replica::Create({.term = durable.term, .voted_for = 0, .has_vote = durable.voted_for.has_value()}, last);
  if (!replica) {
    ec = std::make_error_code(std::errc::io_error);
    return std::nullopt;
  }

  return RecoveredReplica{
      .replica = std::move(*replica), .term_vote = std::move(durable), .log_terms = std::move(terms)};
}

}  // namespace quorumkit
