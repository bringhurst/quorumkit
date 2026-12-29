// Which rows does [6,10) touch when the last row ends at zero?
// The index stores that row first. Walk the keys to check the answer.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace {

using Key = uint64_t;

struct Range {
  Key start;
  Key stop;

  bool Contains(Key key) const { return !((start < stop) ^ (key < start) ^ (key < stop)); }
};

// The caller gives us disjoint rows. Each exclusive end identifies one row.
class Index {
 public:
  Index(const std::vector<Range>& rows) {
    for (auto row : rows) {
      ends_.emplace(row.stop, row.start);
    }
  }

  std::optional<Key> Lookup(Key key) const {
    if (ends_.empty()) {
      return std::nullopt;
    }

    auto row = ends_.upper_bound(key);
    if (row == ends_.end()) {
      row = ends_.begin();
    }

    const Range range{row->second, row->first};
    return range.Contains(key) ? std::optional(range.stop) : std::nullopt;
  }

  std::vector<Key> Overlaps(Range query) const {
    std::vector<Key> hits;
    for (auto [stop, start] : ends_) {
      if (query.Contains(start) || Range{start, stop}.Contains(query.start)) {
        hits.push_back(stop);
      }
    }

    return hits;
  }

 private:
  std::map<Key, Key> ends_;
};

// On a small ring we can check every key independently of the index.
constexpr Key kSize = 16;

bool Check(const std::vector<Range>& rows) {
  std::optional<Key> owner[kSize];
  for (auto row : rows) {
    Key key = row.start;
    do {
      owner[key] = row.stop;
      key = (key + 1) % kSize;
    } while (key != row.stop);
  }

  const Index index(rows);
  for (Key start = 0; start < kSize; ++start) {
    if (index.Lookup(start) != owner[start]) {
      std::cerr << "wrong owner at " << start << '\n';
      return false;
    }

    std::set<Key> expected;
    Key key = start;
    do {
      if (owner[key]) {
        expected.insert(*owner[key]);
      }

      key = (key + 1) % kSize;
      if (!std::ranges::equal(index.Overlaps({start, key}), expected)) {
        std::cerr << "wrong rows for [" << start << ',' << key << ")\n";
        return false;
      }
    } while (key != start);
  }

  return true;
}

}  // namespace

int main() {
  for (const std::vector<Range>& rows :
       std::vector<std::vector<Range>>{{}, {{0, 0}}, {{0, 4}, {4, 8}, {8, 0}}, {{0, 4}, {8, 12}}, {{12, 4}, {6, 8}}}) {
    if (!Check(rows)) {
      for (auto row : rows) {
        std::cerr << '[' << row.start << ',' << row.stop << ")\n";
      }

      return 1;
    }
  }

  std::cout << "All keys and ranges agree on five maps.\n";
}
