#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <variant>

#include "history.hpp"
#include "quorumkit/abd/simulation.h"

namespace quorumkit::abd::test {
namespace {

// A loses power during a race with B. Can the customers explain both
// reads? Give the checker the names and the order of calls and replies.
// It never sees the tags, disks or packets. See Herlihy and Wing, §2.
using Call = quorumkit_abd_sim_call;
using Result = quorumkit_abd_sim_result;

quorumkit_abd_bytes Bytes(std::string_view name) {
  return {reinterpret_cast<const uint8_t*>(name.data()), name.size()};
}

// A call at the counter has its own number. Leave the driver's numbers
// to the simulator, including the one that disappears with A.
struct Customer {
  Request number;
  Call call;
};

class Shop {
 public:
  Shop(uint64_t size, uint64_t seed) {
    assert(quorumkit_abd_sim_open(size, QUORUMKIT_ABD_ALL_WRITERS, Bytes("Moon"), seed, &sim_) == QUORUMKIT_ABD_OK);
  }

  Shop(const Shop&) = delete;
  Shop& operator=(const Shop&) = delete;
  ~Shop() { quorumkit_abd_sim_close(sim_); }

  Customer Write(uint64_t peer, const std::string& name) {
    Customer sale{{peer, ++next_}, {}};
    history_.BeginWrite(sale.number, name);
    assert(quorumkit_abd_sim_begin_write(sim_, peer, Bytes(name), &sale.call) == QUORUMKIT_ABD_OK);
    return sale;
  }

  Customer Read(uint64_t peer) {
    Customer reader{{peer, ++next_}, {}};
    history_.BeginRead(reader.number);
    assert(quorumkit_abd_sim_begin_read(sim_, peer, &reader.call) == QUORUMKIT_ABD_OK);
    return reader;
  }

  bool Wait(Customer customer, uint64_t ms = 100) {
    Result answer;
    const auto status = quorumkit_abd_sim_wait(sim_, customer.call, ms, &answer);
    if (status == QUORUMKIT_ABD_INCOMPLETE) {
      return false;
    }

    assert(status == QUORUMKIT_ABD_OK);
    if (answer.kind == QUORUMKIT_ABD_READ) {
      history_.Read(customer.number, {reinterpret_cast<const char*>(answer.value.data), answer.value.size});
    } else {
      assert(answer.kind == QUORUMKIT_ABD_WRITTEN);
      history_.Written(customer.number);
    }

    return true;
  }

  void Crash(Customer customer, bool replied) {
    if (!replied) {
      history_.LoseReply(customer.number);
    }

    assert(quorumkit_abd_sim_crash(sim_, customer.number.client) == QUORUMKIT_ABD_OK);
  }

  void Restart(uint64_t peer) { assert(quorumkit_abd_sim_restart(sim_, peer) == QUORUMKIT_ABD_OK); }

  void Check() {
    assert(std::holds_alternative<Witness>(history_.Check()));

    // The last completed write erased the sign. Give the next customer
    // yesterday's name. Even a lost Steve receipt cannot explain Moon.
    const Request late{0, ++next_};
    history_.BeginRead(late);
    history_.Read(late, "Moon");
    assert(std::get<Conflict>(history_.Check()).request == late);
  }

 private:
  quorumkit_abd_simulation* sim_ = nullptr;
  History history_{"Moon"};
  uint64_t next_ = 0;
};

bool Race(uint64_t size, uint64_t seed) {
  Shop shop(size, seed);
  const auto ada = shop.Write(0, "Steve");
  const auto bo = shop.Write(1, "Shirley");
  const auto charlie = shop.Read(2);

  const bool replied = shop.Wait(ada, 1 + seed % 56);
  shop.Crash(ada, replied);
  assert(shop.Wait(bo));
  assert(shop.Wait(charlie));
  assert(shop.Wait(shop.Read(1)));

  shop.Restart(0);
  assert(shop.Wait(shop.Read(0)));
  assert(shop.Wait(shop.Write(0, "Steve")));
  assert(shop.Wait(shop.Read(2)));
  assert(shop.Wait(shop.Write(1, "")));
  assert(shop.Wait(shop.Read(0)));
  shop.Check();
  return replied;
}

}  // namespace
}  // namespace quorumkit::abd::test

int main() {
  for (const auto size : {3, 4, 5}) {
    unsigned replies = 0;
    for (uint64_t seed = 0; seed < 112; ++seed) {
      replies += quorumkit::abd::test::Race(size, seed);
    }

    assert(replies > 0 && replies < 112);
    std::cout << size << " doors: " << replies << " receipts, " << 112 - replies << " lost replies\n";
  }
}
