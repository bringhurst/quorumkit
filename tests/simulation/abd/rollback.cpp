// A and B helped Bob read Steve. Carol asks B and C after A closes.
// Which name can she see if B reopens an older, intact copy of its disk?
// Check both caller histories without passing tags to the checker.
#include <cassert>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "history.hpp"
#include "quorumkit/abd/register.hpp"

namespace quorumkit::abd::test {
namespace {

struct Disk : Store {
  std::optional<Image> current;

  std::optional<Image> Load() override { return current; }

  void Save(Image next) override {
    assert(next.generation == (current ? current->generation + 1 : 1));
    current = std::move(next);
  }
};

std::string_view To(const Step& sent, Peer destination) {
  for (const auto& packet : sent.outgoing) {
    if (packet.to == destination) return packet.bytes;
  }
  throw std::logic_error("Missing register packet");
}

// ABD section 4. Use the reader's local response plus one other door
// for each majority. The packet bytes live through the receiving call.
ReadResult Read(Register& reader, Peer owner, Register& other, Peer remote) {
  const auto query = reader.BeginRead();
  const auto report = other.Receive(owner, To(query, remote));
  const auto copy = reader.Receive(remote, To(report, owner));
  assert(!copy.completed && reader.GetStatus().phase == Phase::kCopy);

  const auto ack = other.Receive(owner, To(copy, remote));
  const auto done = reader.Receive(remote, To(ack, owner));
  const auto& answer = std::get<ReadResult>(done.completed.value());
  assert(answer.request == query.started.value());
  return answer;
}

void Reject(const Options& options, Image damaged) {
  Disk disk;
  disk.current = damaged;
  try {
    (void)Register::Reopen(options, disk);
    assert(false);
  } catch (const std::runtime_error&) {
    assert(disk.current && disk.current->bytes == damaged.bytes && disk.current->generation == damaged.generation);
  }
}

// A good checksum cannot make a record belong to another door. Keep
// the original image intact through every failed open.
void CheckRecord(const Options& group, const Image& saved, const Image& old) {
  for (size_t n = 0; n < saved.bytes.size(); ++n) {
    Reject(group, {saved.generation, saved.bytes.substr(0, n)});
  }
  Reject(group, {0, saved.bytes});
  Reject(group, {saved.generation, old.bytes});
  Reject(group, {saved.generation, saved.bytes + 'x'});

  auto other = group;
  other.peer = 2;
  Reject(other, saved);

  other = group;
  other.writer = 2;
  Reject(other, saved);

  other = group;
  other.initial = "Shirley";
  Reject(other, saved);

  other = group;
  other.encoding = "name/2";
  Reject(other, saved);
}

void Reopen(std::optional<Peer> writer, bool rollback) {
  const auto group = [writer](Peer peer) { return Options{"sign", peer, 3, writer, "Gale"}; };
  History calls("Gale");
  const Request alice{0, 1}, bob{1, 2}, carol{2, 3};
  Disk a, b, c;
  Image old;
  auto side = Register::Create(group(2), c);

  {
    auto back = Register::Create(group(1), b);
    old = b.current.value();

    calls.BeginWrite(alice, "Steve");
    {
      auto front = Register::Create(group(0), a);
      const auto start = front.BeginWrite("Steve");
      if (!writer) {
        // With several writers A needs B's report before choosing a tag.
        const auto report = back.Receive(0, To(start, 1));
        const auto copy = front.Receive(1, To(report, 0));
        assert(!copy.completed && copy.outgoing.size() == 2);
      }

      // Cut power before either remote copy leaves A.
      assert(front.GetStatus().phase == Phase::kCopy && front.GetStatus().local == (Tag{1, 0}));
    }
    calls.LoseReply(alice);

    auto front = Register::Reopen(group(0), a);
    assert(!front.GetStatus().pending);
    calls.BeginRead(bob);
    const auto result = Read(back, 1, front, 0);
    assert(result.value == "Steve" && result.tag == (Tag{1, 0}));
    calls.Read(bob, result.value);
    assert(std::holds_alternative<Witness>(calls.Check()));
  }

  assert(old.generation < b.current->generation && c.current->generation == 1);
  if (!rollback) CheckRecord(group(1), *b.current, old);

  // Restore the bytes and the generation together. The two agree and
  // neither field records the later save that Bob depended on.
  if (rollback) b.current = old;

  auto back = Register::Reopen(group(1), b);
  calls.BeginRead(carol);
  const auto result = Read(side, 2, back, 1);
  calls.Read(carol, result.value);
  const auto checked = calls.Check();
  if (rollback) {
    assert(result.value == "Gale");
    const auto& conflict = std::get<Conflict>(checked);
    assert(conflict.request == carol && conflict.through == 6);
  } else {
    assert(result.value == "Steve");
    assert(std::holds_alternative<Witness>(checked));
  }

  std::cout << (writer ? "one writer" : "all writers") << (rollback ? ", old B" : ", latest B") << ": Bob Steve, Carol "
            << result.value << (rollback ? ", conflict at event 6\n" : ", legal order\n");
}

}  // namespace
}  // namespace quorumkit::abd::test

int main() {
  for (bool rollback : {false, true}) {
    quorumkit::abd::test::Reopen(0, rollback);
    quorumkit::abd::test::Reopen(std::nullopt, rollback);
  }
}
