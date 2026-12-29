#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace quorumkit::abd::test {

// Did the inspection board change twice? Alice lost her reply, Bob read Steve
// and Carol read Gale. Try every place where Alice's write could fit.
// We know only what each caller asked for and when they heard back.
// See Herlihy and Wing, Linearizability, section 2.
struct Request {
  uint64_t client;
  uint64_t sequence;

  auto operator<=>(const Request&) const = default;
};

struct Witness {
  std::vector<Request> order;
};

struct Conflict {
  Request request;
  uint64_t through;  // The first response event with no legal order.
};

// Use one history per register. The caller records events in observation
// order. A lost reply leaves a write free to take effect after a timeout.
class History {
 public:
  explicit History(std::string initial) : initial_(std::move(initial)) {}

  void BeginRead(Request request) { Begin(request, std::nullopt); }
  void BeginWrite(Request request, std::string input) { Begin(request, std::move(input)); }
  void Read(Request request, std::string value) { Finish(request, Outcome::kDone, std::move(value)); }
  void Written(Request request) { Finish(request, Outcome::kDone, std::nullopt); }
  void Reject(Request request) { Finish(request, Outcome::kRejected, std::nullopt); }
  void LoseReply(Request request) { Finish(request, Outcome::kUnknown, std::nullopt); }

  std::variant<Witness, Conflict> Check() const {
    if (auto witness = Search(calls_).Find(initial_)) {
      return *witness;
    }

    // Find the first impossible prefix. Later calls haven't happened yet.
    // A rejection can remove a write that explained an earlier answer.
    for (const auto index : responses_) {
      const auto& response = calls_[index];
      std::vector<Call> prefix;
      for (auto call : calls_) {
        if (call.start > response.end) {
          break;
        }
        if (call.end > response.end) {
          call.outcome = Outcome::kPending;
          call.output.reset();
        }
        prefix.push_back(std::move(call));
      }
      if (!Search(prefix).Find(initial_)) {
        return Conflict{response.request, response.end};
      }
    }
    throw std::logic_error("No conflicting response in a failed register history");
  }

 private:
  enum class Outcome { kPending, kRejected, kUnknown, kDone };

  struct Call {
    Request request;
    uint64_t start;
    std::optional<std::string> input;  // Present for a write, including an empty name.
    uint64_t end = 0;
    Outcome outcome = Outcome::kPending;
    std::optional<std::string> output = std::nullopt;
  };

  void Begin(Request request, std::optional<std::string> value) {
    if (!index_.emplace(request, calls_.size()).second) {
      throw std::logic_error("Repeated register request");
    }
    calls_.push_back({request, ++clock_, std::move(value)});
  }

  void Finish(Request request, Outcome outcome, std::optional<std::string> output) {
    const auto index = index_.at(request);
    auto& call = calls_[index];
    if (call.end != 0 || (outcome == Outcome::kDone && call.input.has_value() == output.has_value())) {
      throw std::logic_error("Unexpected register reply");
    }

    call.end = ++clock_;
    call.outcome = outcome;
    call.output = std::move(output);
    responses_.push_back(index);
  }

  class Search {
   public:
    explicit Search(const std::vector<Call>& calls) : calls_(calls), placed_(calls.size()) {}

    std::optional<Witness> Find(const std::string& initial) {
      if (Visit(initial)) {
        return Witness{std::move(order_)};
      }
      return std::nullopt;
    }

   private:
    bool Visit(const std::string& value) {
      // Place the owner of the earliest response before any later
      // invocation. Once we place every completed call we can stop.
      std::optional<uint64_t> first;
      for (size_t i = 0; i < calls_.size(); ++i) {
        const auto& call = calls_[i];
        if (!placed_[i] && call.outcome == Outcome::kDone && (!first || call.end < *first)) {
          first = call.end;
        }
      }
      if (!first) {
        return true;
      }
      if (!visited_.emplace(placed_, value).second) {
        return false;
      }

      for (size_t i = 0; i < calls_.size(); ++i) {
        const auto& call = calls_[i];
        if (placed_[i] || call.start > *first || call.outcome == Outcome::kRejected) {
          continue;
        }
        if (!call.input && call.output != value) {
          continue;
        }

        placed_[i] = true;
        order_.push_back(call.request);
        if (Visit(call.input ? *call.input : value)) {
          return true;
        }
        order_.pop_back();
        placed_[i] = false;
      }
      return false;
    }

    const std::vector<Call>& calls_;
    std::vector<bool> placed_;
    std::vector<Request> order_;
    std::set<std::pair<std::vector<bool>, std::string>> visited_;
  };

  std::string initial_;
  uint64_t clock_ = 0;
  std::vector<Call> calls_;
  std::map<Request, size_t> index_;
  std::vector<size_t> responses_;
};

}  // namespace quorumkit::abd::test
