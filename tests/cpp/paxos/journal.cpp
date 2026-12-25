#include "quorumkit/paxos/journal.hpp"

#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "batch.hpp"
#include "notebook.hpp"
#include "reader.hpp"

namespace quorumkit::paxos::test {
namespace {

// B writes a promise and a vote. What if only the promise made it
// into current? Check the publication independently and reopen B on
// both sides of the rename. Only one restart can report the vote.
namespace fs = std::filesystem;
const Options kB{"g", 1, {3, 2, 2}, "till/1"};
const std::string kBase = EncodeGeneration(kB, "till/1", 1, {}, {});
const std::string kPromise = journal::EncodePromise(kB, {1, 2}, 6);
const Disk kSale{6, {{1, {6, "Steve"}}}};
const std::string kVote = journal::EncodeVotes(kB, {1, 3}, kSale, 1, 1);
const std::string kCopy = EncodeGeneration(kB, "till/1", 4, {1, "Ada"}, kSale);

struct Home {
  Home() {
    auto name = (fs::temp_directory_path() / "qk-paxos.XXXXXX").string();
    assert(mkdtemp(name.data()));
    path = name;
  }

  ~Home() { fs::remove_all(path); }

  fs::path path;
};

std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  assert(in);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void Write(const fs::path& path, std::string_view data) {
  std::ofstream out(path, std::ios::binary);
  out << data;
  out.close();
  assert(out);
}

void CheckHead(const Home& home, unsigned side, const Journal::Contents& saved) {
  const auto head = Read(home.path / "current");
  assert(head.size() == 67);

  Reader fields(head);
  assert(fields.Bytes() == "PaxosHead1");
  assert(fields.Integer(1) == side);
  assert(fields.Integer(8) == saved.cursor.base);
  assert(fields.Integer(8) == saved.cursor.sequence);
  assert(fields.Integer(8) == saved.segment.size());
  assert(fields.Integer(4) == saved.base.size());
  assert(fields.Integer(8) == Reader::Checksum(saved.base));
  assert(fields.Integer(8) == Reader::Checksum(saved.segment));
  assert(fields.Integer(8) == Reader::Checksum(std::string_view(head).substr(0, 59)));
  assert(fields.Empty());
}

Generation Recover(Journal& store) {
  const auto saved = store.Load().value();
  const auto base = RecoverGeneration(kB, "till/1", saved.base);
  assert(base.number == saved.cursor.base && saved.segment.size() == saved.cursor.bytes);
  return journal::Replay(kB, base, saved.cursor.sequence, saved.segment);
}

void Start(Journal& store) {
  assert(!store.Load());
  store.Save({{1, 1, 0}, kBase});
  store.Save({{1, 2, kPromise.size()}, kPromise});

  const auto back = Recover(store);
  assert(back.number == 2 && back.suffix.promised == 6 && back.suffix.accepted.empty());
}

void Vote(Journal& store) { store.Save({{1, 3, kPromise.size() + kVote.size()}, kVote}); }

void Positions(Journal& store) {
  Start(store);
  Reject<std::invalid_argument>([&] { store.Save({{1, 2, kPromise.size()}, kPromise}); });
  Reject<std::invalid_argument>([&] { store.Save({{1, 3, kPromise.size()}, kVote}); });
  Reject<std::invalid_argument>([&] { store.Save({{4, 4, 0}, kCopy}); });
  Reject<std::invalid_argument>([&] { store.Save({{3, 3, 0}, {}}); });
  assert(Recover(store).number == 2);

  Vote(store);
  Reject<std::invalid_argument>([&] { Vote(store); });
  const auto back = Recover(store);
  assert(back.number == 3 && back.suffix.promised == 6 && back.suffix.accepted.size() == 1);
  assert(std::get<std::string>(back.suffix.accepted.at(1).entry) == "Steve");
}

void Rotation() {
  Home home;
  {
    DirectoryJournal store(home.path);
    Reject<std::system_error>([&] { DirectoryJournal second(home.path / "."); });
    Reject<std::logic_error>([&] { Vote(store); });
    Positions(store);
    CheckHead(home, 0, *store.Load());

    Write(home.path / "base.1", "abandoned");
    Write(home.path / "segment.1", "abandoned");
    Write(home.path / "next", "abandoned");
    assert(Recover(store).number == 3);
    store.Save({{4, 4, 0}, kCopy});
    assert(!fs::exists(home.path / "base.0") && !fs::exists(home.path / "segment.0"));
    CheckHead(home, 1, *store.Load());
  }

  DirectoryJournal back(home.path);
  const auto saved = Recover(back);
  assert(saved.number == 4 && saved.suffix.promised == 6 && saved.suffix.accepted.empty());
  assert(saved.checkpoint.cut == 1 && saved.checkpoint.state == "Ada");

  const auto promise = journal::EncodePromise(kB, {4, 5}, 7);
  back.Save({{4, 5, promise.size()}, promise});
  back.Save({{6, 6, 0}, EncodeGeneration(kB, "till/1", 6, saved.checkpoint, {7, {}})});
  CheckHead(home, 0, *back.Load());
  assert(Recover(back).suffix.promised == 7);
}

void UnpublishedTail() {
  Home home;
  const auto segment = home.path / "segment.0";
  {
    DirectoryJournal store(home.path);
    Start(store);
    fs::create_directory(home.path / "next");
    Reject<std::system_error>([&] { Vote(store); });
    Reject<std::logic_error>([&] { Vote(store); });
    assert(Read(segment) == kPromise + kVote);
  }

  fs::remove(home.path / "next");
  DirectoryJournal back(home.path);
  for (size_t cut = 0; cut <= kVote.size(); ++cut) {
    Write(segment, kPromise + kVote.substr(0, cut));
    assert(Recover(back).suffix.accepted.empty());
  }

  // A shorter promise must leave no bytes from the abandoned vote.
  const auto next = journal::EncodePromise(kB, {1, 3}, 9);
  back.Save({{1, 3, kPromise.size() + next.size()}, next});
  assert(Read(segment) == kPromise + next);
  assert(Recover(back).suffix.promised == 9);
}

void Damage() {
  Home home;
  DirectoryJournal store(home.path);
  Start(store);
  const auto old = Read(home.path / "current");
  Vote(store);
  Write(home.path / "next", old);

  auto broken = [&] { Reject<std::runtime_error>([&] { (void)store.Load(); }); };
  for (const auto* name : {"current", "base.0", "segment.0"}) {
    const auto path = home.path / name;
    const auto bytes = Read(path);
    fs::remove(path);
    broken();

    for (size_t i = 0; i < bytes.size(); ++i) {
      Write(path, bytes.substr(0, i));
      broken();
      auto damaged = bytes;
      damaged[i] ^= 1;
      Write(path, damaged);
      broken();
    }

    Write(path, bytes);
    assert(Recover(store).number == 3);
    fs::create_hard_link(path, home.path / "other");
    broken();
    fs::remove(path);
    fs::create_symlink("other", path);
    broken();
    fs::remove(path);
    fs::rename(home.path / "other", path);
  }

  // A complete batch with the right length can still be the wrong one.
  const auto other = journal::EncodePromise(kB, {1, 2}, 5);
  Write(home.path / "segment.0", other + kVote);
  broken();
  Reject<std::logic_error>([&] { store.Save({{4, 4, 0}, kCopy}); });
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::MemoryJournal memory;
  quorumkit::paxos::test::Positions(memory);
  quorumkit::paxos::test::Rotation();
  quorumkit::paxos::test::UnpublishedTail();
  quorumkit::paxos::test::Damage();
}
