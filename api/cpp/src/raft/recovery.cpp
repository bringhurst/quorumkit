#include "quorumkit/raft/recovery.hpp"

#include <utility>

#include "snapshot_index.hpp"

namespace quorumkit::raft {

// A snapshot ends at index 7 in term 3. The log still has an entry at 7
// from term 2. Can we replay entry 8? Its prefix belongs to a different
// history. Verify the snapshot and discard the conflicting log before
// rebuilding the term list (Raft paper, §7 and Figure 13).
std::optional<RecoveredLog> RecoverLog(Storage& storage, LogPosition snapshot, const VerifySnapshot& verify_snapshot,
                                       std::error_code& ec) {
  const auto base = snapshot.index;
  // Only a store with no snapshot uses the zero position.
  if (snapshot.term == 0 ? base != 0 : !detail::ValidSnapshotIndex(base)) {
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

  return RecoveredLog{.term_vote = std::move(durable), .last_log = last, .log_terms = std::move(terms)};
}

}  // namespace quorumkit::raft
