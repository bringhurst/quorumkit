#ifndef QUORUMKIT_EXAMPLES_RECIPES_REVISION_HPP
#define QUORUMKIT_EXAMPLES_RECIPES_REVISION_HPP

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace quorumkit::recipes {

struct Revision {
  uint64_t number = 0;
  std::string value;

  bool operator==(const Revision&) const = default;
};

struct Update {
  uint64_t client;
  uint64_t sequence;
  uint64_t expected;
  std::string value;

  bool operator==(const Update&) const = default;
};

struct Outcome {
  bool changed;
  Revision current;

  bool operator==(const Outcome&) const = default;
};

// One cell and one outstanding request per client. Snapshot the receipts
// with the value. One client ID names the same client across reconnects.
class Cell {
 public:
  [[nodiscard]] std::optional<Outcome> Apply(const Update& request) {
    const auto last = receipts_.find(request.client);
    if (last != receipts_.end() && last->second.request.sequence == request.sequence) {
      if (request != last->second.request) {
        return std::nullopt;
      }

      return last->second.outcome;
    }

    const auto previous = last == receipts_.end() ? 0 : last->second.request.sequence;
    if (request.sequence == 0 || request.sequence - 1 != previous) {
      return std::nullopt;
    }

    const bool changed =
        request.expected == revision_.number && revision_.number != std::numeric_limits<uint64_t>::max();
    if (changed) {
      revision_ = {.number = revision_.number + 1, .value = request.value};
    }

    Outcome outcome{.changed = changed, .current = revision_};
    receipts_.insert_or_assign(request.client, Receipt{.request = request, .outcome = outcome});
    return outcome;
  }

  [[nodiscard]] const Revision& Current() const { return revision_; }

 private:
  struct Receipt {
    Update request;
    Outcome outcome;
  };

  Revision revision_;
  std::map<uint64_t, Receipt> receipts_;
};

// An example external resource. A real resource must check the token and
// write the data in one transaction and persist the highest token it has seen.
class FencedResource {
 public:
  [[nodiscard]] bool Install(uint64_t token) {
    if (token == 0 || token < token_) {
      return false;
    }

    token_ = token;
    return true;
  }

  [[nodiscard]] bool Write(uint64_t token, std::string value) {
    if (token == 0 || token != token_) {
      return false;
    }

    value_ = std::move(value);
    return true;
  }

  [[nodiscard]] const std::string& Value() const { return value_; }

 private:
  uint64_t token_ = 0;
  std::string value_;
};

}  // namespace quorumkit::recipes

#endif
