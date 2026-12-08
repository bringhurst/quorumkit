#ifndef QUORUMKIT_BRAFT_TESTS_REGISTER_HISTORY_HPP
#define QUORUMKIT_BRAFT_TESTS_REGISTER_HISTORY_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace quorumkit::braft::test {

// The register starts at zero. Each operation occupies a client interval.
// A write without a response may have taken effect. A read without a
// response carries no value and can be omitted from a sequential history.
class RegisterHistory {
 public:
  using Id = std::size_t;
  using Value = uint64_t;

  Id Write(Value value) { return Start({.write = value}); }
  Id Read() { return Start({}); }

  void Complete(Id id, Value result = 0) {
    auto& operation = operations_.at(id);
    if (operation.response) {
      throw std::logic_error("client operation completed twice");
    }

    operation.response = ++clock_;
    operation.result = result;
  }

  bool Completed(Id id) const { return operations_.at(id).response.has_value(); }

  bool Linearizable() const {
    const auto size = operations_.size();
    std::vector<Mask> prerequisites(size);
    Mask required = 0;
    for (Id i = 0; i < size; ++i) {
      if (operations_[i].response) {
        required |= Bit(i);
      }

      for (Id j = 0; j < size; ++j) {
        if (operations_[j].response && *operations_[j].response < operations_[i].invocation) {
          prerequisites[i] |= Bit(j);
        }
      }
    }

    std::set<std::pair<Mask, Value>> visited;
    const auto search = [&](const auto& self, Mask placed, Value value) -> bool {
      if ((placed & required) == required) {
        return true;
      }

      if (!visited.emplace(placed, value).second) {
        return false;
      }

      for (Id i = 0; i < size; ++i) {
        if ((placed & Bit(i)) != 0 || (placed & prerequisites[i]) != prerequisites[i]) {
          continue;
        }

        const auto& operation = operations_[i];
        if (operation.write) {
          if (self(self, placed | Bit(i), *operation.write)) {
            return true;
          }
        } else if (operation.response && operation.result == value && self(self, placed | Bit(i), value)) {
          return true;
        }
      }

      return false;
    };
    return search(search, 0, 0);
  }

 private:
  using Mask = uint64_t;

  struct Operation {
    std::optional<Value> write{};
    std::optional<uint64_t> response{};
    uint64_t invocation = 0;
    Value result = 0;
  };

  static Mask Bit(Id id) { return Mask{1} << id; }

  Id Start(Operation operation) {
    if (operations_.size() == 64) {
      throw std::logic_error("too many operations for the register history check");
    }

    const auto id = operations_.size();
    operation.invocation = ++clock_;
    operations_.push_back(operation);
    return id;
  }

  std::vector<Operation> operations_;
  uint64_t clock_ = 0;
};

}  // namespace quorumkit::braft::test

#endif
