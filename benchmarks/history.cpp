// What does Bob pay to compare two readings after compaction?
#include "quorumkit/history.hpp"

#include <benchmark/benchmark.h>

#include <cstddef>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace quorumkit::history {
namespace {

// Each reader records the same sequence of 64-byte receipts. Alice's
// suffix starts halfway through the log. Bob's starts at three quarters.
constexpr size_t kBytes = 64;

std::vector<std::string> Receipts(size_t count) {
  std::vector<std::string> records;
  records.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    auto& record = records.emplace_back(std::to_string(i));
    record.resize(kBytes, '\0');
  }
  return records;
}

enum class Case { kAgree, kConflict, kMissing };

bool Check(const Verdict& verdict, Case example, size_t count) {
  const size_t cut = count / 2;
  switch (example) {
    case Case::kAgree: {
      const auto* same = std::get_if<Agreement>(&verdict);
      return same && same->length == count;
    }
    case Case::kConflict: {
      const auto* found = std::get_if<Conflict>(&verdict);
      return found && found->offset == cut && found->left.size() == kBytes && found->right.size() == kBytes &&
             found->left.back() == '\0' && found->right.back() == 'x';
    }
    case Case::kMissing: {
      const auto* need = std::get_if<MissingPrefix>(&verdict);
      return need && need->reader == 20 && need->length == 3 * count / 4;
    }
  }
  return false;
}

void CompactedLog(benchmark::State& state) {
  const auto count = static_cast<size_t>(state.range(0));
  const auto example = static_cast<Case>(state.range(1));
  const auto north = Receipts(count);
  auto south = Receipts(count);

  // Alice reads the changed position from her suffix. Bob needs his
  // own prior to show the conflict. Try withholding that same prior.
  if (example != Case::kAgree) south[count / 2].back() = 'x';

  const std::span<const std::string> a(north), b(south);
  const size_t left = count / 2;
  const size_t right = 3 * count / 4;
  const Reading alice{7, 10, a.subspan(left), left, a.first(left)};
  Reading bob{7, 20, b.subspan(right), right, b.first(right)};
  if (example == Case::kMissing) bob.prior = {};

  for (auto _ : state) {
    if (!Check(CheckLog(alice, bob), example, count)) {
      state.SkipWithError("Wrong comparison of compacted readings");
      return;
    }
  }

  // Count payload presented per call. Missing evidence stops the
  // comparison before the C adapter copies records into Lean.
  state.counters["prior_bytes"] = kBytes * (alice.prior.size() + bob.prior.size());
  state.counters["suffix_bytes"] = kBytes * (alice.records.size() + bob.records.size());
  state.counters["missing_records"] = right - bob.prior.size();
}

BENCHMARK(CompactedLog)->Args({16, 0})->Args({16, 1})->Args({16, 2})->Args({4096, 0})->Args({4096, 1})->Args({4096, 2});

}  // namespace
}  // namespace quorumkit::history
