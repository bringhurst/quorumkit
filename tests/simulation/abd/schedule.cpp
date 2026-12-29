#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "history.hpp"
#include "quorumkit/abd/register.hpp"

namespace quorumkit::abd::test {
namespace {

// What if A's packet turns up after B restarts? Keep the bytes emitted
// by each named step. Deliver one packet by naming the step and its
// destination. Deliver it again to test a duplicate. Only the real driver
// can create a packet. Only the caller history can explain a receipt.
void Check(bool ok, const std::string& problem) {
  if (!ok) {
    throw std::runtime_error(problem);
  }
}

enum class Cut { kNone, kBefore, kAfter };
struct PowerLoss {};

struct Server : Store {
  std::optional<Image> disk;
  Cut cut = Cut::kNone;
  std::optional<Register> handle;
  std::optional<Request> caller;
  std::optional<abd::Request> pending;

  std::optional<Image> Load() override { return disk; }

  void Save(Image image) override {
    Check(image.generation == (disk ? disk->generation + 1 : 1), "Wrong disk generation");
    const auto failure = std::exchange(cut, Cut::kNone);
    if (failure == Cut::kBefore) {
      throw PowerLoss{};
    }
    disk = std::move(image);
    if (failure == Cut::kAfter) {
      throw PowerLoss{};
    }
  }
};

struct Sent {
  Peer from;
  Step step;

  std::string_view To(Peer to) const {
    for (const auto& packet : step.outgoing) {
      if (packet.to == to) {
        return packet.bytes;
      }
    }
    throw std::logic_error("No packet for the requested peer");
  }
};

class Boards {
 public:
  explicit Boards(uint64_t size, std::optional<Peer> writer = 0) : writer_(writer), servers_(size) {
    for (Peer peer = 0; peer < size; ++peer) {
      auto& server = servers_[peer];
      server.handle.emplace(Register::Create(Group(peer), server));
    }
  }

  // The caller ID belongs to the test. A power cut before reservation
  // can leave the next caller free to use the same protocol sequence.
  void Begin(const std::string& label, Peer peer, std::optional<std::string> value) {
    auto& server = servers_.at(peer);
    Check(!server.caller, "Overlapping calls at one peer");
    server.caller = Request{peer, ++calls_};
    if (value) {
      history_.BeginWrite(*server.caller, *value);
    } else {
      history_.BeginRead(*server.caller);
    }

    Act(label, peer, [&](Register& handle) { return value ? handle.BeginWrite(*value) : handle.BeginRead(); });
    Check(!server.handle || sent_.at(label).step.started.has_value(), "Missing request number");
  }

  void Deliver(const std::string& label, Peer to, const std::string& source) {
    const auto& sent = sent_.at(source);
    Act(label, to, [&](Register& handle) { return handle.Receive(sent.from, sent.To(to)); });
  }

  void Retry(const std::string& label, Peer peer) {
    const auto request = servers_.at(peer).pending;
    Act(label, peer, [](Register& handle) { return handle.Retry(); });
    Check(request && servers_.at(peer).pending == request, "Retry changed the call");
  }

  void Stop(Peer peer) {
    auto& server = servers_.at(peer);
    Check(server.handle.has_value(), "Peer already down");
    server.handle.reset();
    if (server.caller) {
      history_.LoseReply(*server.caller);
      server.caller.reset();
      server.pending.reset();
    }
  }

  void Restart(Peer peer) {
    auto& server = servers_.at(peer);
    Check(!server.handle, "Peer is running");
    server.handle.emplace(Register::Reopen(Group(peer), server));
    Check(!server.handle->GetStatus().pending, "Restart recovered a volatile request");
  }

  void Fail(Peer peer, Cut cut) { servers_.at(peer).cut = cut; }

  void Waiting(Peer peer, const std::string& phase) const {
    const auto& server = servers_.at(peer);
    Check(server.handle && server.pending, "Expected a pending request");
    const auto status = server.handle->GetStatus();
    Check((phase == "query" && status.phase == Phase::kQuery) || (phase == "copy" && status.phase == Phase::kCopy),
          "Unexpected register phase");
  }

  const Step& Result(const std::string& label) const { return sent_.at(label).step; }

  void Finish() const {
    for (const auto& server : servers_) {
      Check(!server.caller && server.cut == Cut::kNone, "Unfinished schedule");
    }
    Check(receipts_ > 0, "Schedule has no receipts");
    CheckHistory();
  }

 private:
  Options Group(Peer peer) const { return {"sign", peer, servers_.size(), writer_, "Gale"}; }

  void CheckHistory() const {
    const auto result = history_.Check();
    if (const auto* conflict = std::get_if<Conflict>(&result)) {
      throw std::runtime_error("No legal order through caller event " + std::to_string(conflict->through));
    }
  }

  template <class Action>
  void Act(const std::string& label, Peer peer, Action action) {
    auto& server = servers_.at(peer);
    Check(server.handle.has_value(), "Peer is down");
    Step step;
    try {
      step = action(*server.handle);
    } catch (const PowerLoss&) {
      Stop(peer);
      return;
    }
    if (step.started) {
      Check(server.caller && !server.pending && step.started->owner == peer, "Unexpected admission");
      server.pending = step.started;
    }
    if (step.completed) {
      Check(server.caller && server.pending, "Completion without a caller");
      if (const auto* answer = std::get_if<ReadResult>(&*step.completed)) {
        Check(answer->request == *server.pending, "Answer to an old read");
        history_.Read(*server.caller, answer->value);
      } else {
        Check(std::get<WriteReceipt>(*step.completed).request == *server.pending, "Receipt for an old write");
        history_.Written(*server.caller);
      }
      ++receipts_;
      server.caller.reset();
      server.pending.reset();
      CheckHistory();
    }
    Check(server.handle->GetStatus().pending == server.pending, "Wrong pending operation");
    Check(sent_.emplace(label, Sent{peer, std::move(step)}).second, "Repeated step name");
  }

  const std::optional<Peer> writer_;
  std::vector<Server> servers_;
  History history_{"Gale"};
  std::map<std::string, Sent> sent_;
  uint64_t calls_ = 0;
  unsigned receipts_ = 0;
};

// Include the last peer in both majorities. With 64 peers that exercises
// the high bit of the sender mask. Hold back the last reply of each trip.
void Fanout(uint64_t size) {
  Boards boards(size);
  const auto reader = size - 1;
  const auto remote = size / 2;
  boards.Begin("update", 0, "Steve");
  Check(boards.Result("update").outgoing.size() == size - 1, "Missing destinations");
  for (Peer i = 0; i < remote; ++i) {
    boards.Waiting(0, "copy");
    const auto id = std::to_string(i);
    boards.Deliver("saved" + id, reader - i, "update");
    boards.Deliver("receipt" + id, 0, "saved" + id);
  }

  boards.Begin("ask", reader, std::nullopt);
  for (Peer i = 0; i < remote; ++i) {
    boards.Waiting(reader, "query");
    const auto id = std::to_string(i);
    boards.Deliver("answer" + id, i, "ask");
    boards.Deliver("copy" + id, reader, "answer" + id);
  }

  const auto copy = "copy" + std::to_string(remote - 1);
  for (Peer i = 0; i < remote; ++i) {
    boards.Waiting(reader, "copy");
    const auto id = std::to_string(i);
    boards.Deliver("ack" + id, i, copy);
    boards.Deliver("read" + id, reader, "ack" + id);
  }
  const auto& step = boards.Result("read" + std::to_string(remote - 1));
  Check(std::get<ReadResult>(step.completed.value()).value == "Steve", "Wrong answer");
  boards.Finish();
}

// Freeze both queries before delivering either copy. Try all four
// deliveries in every order, then all four acknowledgments in every
// order. An acknowledgment can describe a higher tag than the request.
void Race(const std::array<int, 4>& copies, const std::array<int, 4>& acks) {
  Boards boards(3, std::nullopt);
  boards.Begin("alice", 0, "Steve");
  boards.Begin("bob", 1, "Shirley");
  boards.Deliver("aReport", 2, "alice");
  boards.Deliver("bReport", 2, "bob");
  boards.Deliver("aCopy", 0, "aReport");
  boards.Deliver("bCopy", 1, "bReport");

  constexpr std::array<Peer, 4> destinations{1, 2, 0, 2};
  for (int i : copies) {
    boards.Deliver("ack" + std::to_string(i), destinations[i], i < 2 ? "aCopy" : "bCopy");
  }

  std::array<bool, 2> finished{};
  for (int i : acks) {
    const Peer writer = i / 2;
    const auto label = "done" + std::to_string(i);
    boards.Deliver(label, writer, "ack" + std::to_string(i));
    const auto& done = boards.Result(label).completed;
    Check(done.has_value() != finished[writer], "Expected a single receipt on the first reply");
    if (done) {
      Check(std::get<WriteReceipt>(*done).tag == Tag{1, writer}, "Wrong writer on a tied counter");
      finished[writer] = true;
    }
  }

  boards.Stop(0);
  boards.Stop(1);
  boards.Restart(0);
  boards.Restart(1);
  boards.Begin("ask", 2, std::nullopt);
  boards.Deliver("answer", 0, "ask");
  boards.Deliver("copy", 2, "answer");
  boards.Deliver("saved", 1, "copy");
  boards.Deliver("carol", 2, "saved");
  const auto& result = std::get<ReadResult>(boards.Result("carol").completed.value());
  Check(result.value == "Shirley" && result.tag == Tag{1, 1}, "Lost the higher tag");
  boards.Finish();
}

void Race() {
  std::array copies{0, 1, 2, 3};
  do {
    std::array acks{0, 1, 2, 3};
    do {
      Race(copies, acks);
    } while (std::next_permutation(acks.begin(), acks.end()));
  } while (std::next_permutation(copies.begin(), copies.end()));
}

void Event(Boards& boards, std::istringstream& line, const std::string& op) {
  Peer peer = 0;
  std::string label;
  std::string value;
  if (op == "write") {
    line >> label >> peer >> value;
    boards.Begin(label, peer, value);
  } else if (op == "read") {
    line >> label >> peer;
    boards.Begin(label, peer, std::nullopt);
  } else if (op == "deliver") {
    line >> label >> peer >> value;
    boards.Deliver(label, peer, value);
  } else if (op == "retry") {
    line >> label >> peer;
    boards.Retry(label, peer);
  } else if (op == "stop") {
    line >> peer;
    boards.Stop(peer);
  } else if (op == "restart") {
    line >> peer;
    boards.Restart(peer);
  } else if (op == "cut") {
    line >> peer >> value;
    Check(value == "before" || value == "after", "Expected before or after");
    boards.Fail(peer, value == "before" ? Cut::kBefore : Cut::kAfter);
  } else if (op == "waiting") {
    line >> peer >> value;
    boards.Waiting(peer, value);
  } else if (op == "answer") {
    line >> label >> value;
    const auto& done = boards.Result(label).completed.value();
    Check(std::get<ReadResult>(done).value == value, "Wrong name on the sign");
  } else if (op == "receipt") {
    uint64_t counter = 0;
    line >> label >> counter;
    const auto& done = boards.Result(label).completed.value();
    Check(std::get<WriteReceipt>(done).tag.counter == counter, "Unexpected writer counter");
  } else if (op == "sequence") {
    uint64_t sequence = 0;
    line >> label >> sequence;
    Check(boards.Result(label).started.value().sequence == sequence, "Unexpected request number");
  } else {
    throw std::invalid_argument("Unknown event");
  }
}

void Run(const std::string& path) {
  std::ifstream file(path);
  std::string text;
  std::unique_ptr<Boards> boards;
  size_t number = 0;
  while (std::getline(file, text)) {
    ++number;
    std::istringstream line(text);
    std::string op;
    if (!(line >> op) || op.starts_with('#')) {
      continue;
    }
    try {
      if (!boards) {
        uint64_t size = 0;
        line >> size;
        Check((op == "group" || op == "writers") && size > 0 && size <= 64, "Expected group size");
        boards = std::make_unique<Boards>(size, op == "writers" ? std::nullopt : std::optional<Peer>{0});
      } else {
        Event(*boards, line, op);
      }
      Check(!line.fail() && !(line >> op), "Missing or extra argument");
    } catch (const std::exception& error) {
      throw std::runtime_error(path + ":" + std::to_string(number) + ": " + text + ": " + error.what());
    }
  }
  Check(file.eof() && boards, "Cannot read schedule " + path);
  boards->Finish();
}

}  // namespace
}  // namespace quorumkit::abd::test

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--fanout") {
      for (const auto size : {2, 3, 4, 5, 64}) {
        quorumkit::abd::test::Fanout(size);
      }
    } else if (argc == 2 && std::string_view(argv[1]) == "--race") {
      quorumkit::abd::test::Race();
    } else if (argc == 3 && std::string_view(argv[1]) == "--replay") {
      quorumkit::abd::test::Run(argv[2]);
    } else {
      throw std::invalid_argument("Usage: abd_schedule --replay FILE | --fanout | --race");
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
