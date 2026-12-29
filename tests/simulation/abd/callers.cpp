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

// A loses power during a race with B. Can the callers explain both
// reads? Give the checker the names and the order of calls and replies.
// It never sees the tags, disks or packets. See Herlihy and Wing, §2.
using Call = quorumkit_abd_sim_call;
using Result = quorumkit_abd_sim_result;

quorumkit_abd_bytes Bytes(std::string_view name) {
  return {reinterpret_cast<const uint8_t*>(name.data()), name.size()};
}

// A call at the counter has its own number. Leave the driver's numbers
// to the simulator, including the one that disappears with A.
struct Caller {
  Request number;
  Call call;
};

class Boards {
 public:
  Boards(uint64_t size, uint64_t seed) {
    assert(quorumkit_abd_sim_open(size, QUORUMKIT_ABD_ALL_WRITERS, Bytes("Gale"), seed, &sim_) == QUORUMKIT_ABD_OK);
  }

  Boards(const Boards&) = delete;
  Boards& operator=(const Boards&) = delete;
  ~Boards() { quorumkit_abd_sim_close(sim_); }

  Caller Write(uint64_t peer, const std::string& name) {
    Caller update{{peer, ++next_}, {}};
    history_.BeginWrite(update.number, name);
    assert(quorumkit_abd_sim_begin_write(sim_, peer, Bytes(name), &update.call) == QUORUMKIT_ABD_OK);
    return update;
  }

  Caller Read(uint64_t peer) {
    Caller reader{{peer, ++next_}, {}};
    history_.BeginRead(reader.number);
    assert(quorumkit_abd_sim_begin_read(sim_, peer, &reader.call) == QUORUMKIT_ABD_OK);
    return reader;
  }

  bool Wait(Caller caller, uint64_t ms = 100) {
    Result answer;
    const auto status = quorumkit_abd_sim_wait(sim_, caller.call, ms, &answer);
    if (status == QUORUMKIT_ABD_INCOMPLETE) {
      return false;
    }

    assert(status == QUORUMKIT_ABD_OK);
    if (answer.kind == QUORUMKIT_ABD_READ) {
      history_.Read(caller.number, {reinterpret_cast<const char*>(answer.value.data), answer.value.size});
    } else {
      assert(answer.kind == QUORUMKIT_ABD_WRITTEN);
      history_.Written(caller.number);
    }

    return true;
  }

  void Crash(Caller caller, bool replied) {
    if (!replied) {
      history_.LoseReply(caller.number);
    }

    assert(quorumkit_abd_sim_crash(sim_, caller.number.client) == QUORUMKIT_ABD_OK);
  }

  void Restart(uint64_t peer) { assert(quorumkit_abd_sim_restart(sim_, peer) == QUORUMKIT_ABD_OK); }

  void Check() {
    assert(std::holds_alternative<Witness>(history_.Check()));

    // The last completed write erased the sign. Give the next caller
    // yesterday's name. Even a lost Steve receipt cannot explain Gale.
    const Request late{0, ++next_};
    history_.BeginRead(late);
    history_.Read(late, "Gale");
    assert(std::get<Conflict>(history_.Check()).request == late);
  }

 private:
  quorumkit_abd_simulation* sim_ = nullptr;
  History history_{"Gale"};
  uint64_t next_ = 0;
};

bool Race(uint64_t size, uint64_t seed) {
  Boards boards(size, seed);
  const auto alice = boards.Write(0, "Steve");
  const auto bob = boards.Write(1, "Shirley");
  const auto carol = boards.Read(2);

  const bool replied = boards.Wait(alice, 1 + seed % 56);
  boards.Crash(alice, replied);
  assert(boards.Wait(bob));
  assert(boards.Wait(carol));
  assert(boards.Wait(boards.Read(1)));

  boards.Restart(0);
  assert(boards.Wait(boards.Read(0)));
  assert(boards.Wait(boards.Write(0, "Steve")));
  assert(boards.Wait(boards.Read(2)));
  assert(boards.Wait(boards.Write(1, "")));
  assert(boards.Wait(boards.Read(0)));
  boards.Check();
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
