// Alice loses the reply for request 42. The archive saves a fence before
// the coordinator crashes. Can the front desk find her correction again?
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "quorumkit/history.hpp"

namespace {
using Id = uint64_t;
using Bytes = std::vector<uint8_t>;

struct Item {
  Id key;
  Id offset;
  Bytes bytes;
};

// Assign the serial number here, before any observation can get lost on
// its way to the checker. Keep a byte with value zero in the second call.
class Tape {
 public:
  void Note(const char* kind, std::initializer_list<Id> fields, const Bytes& bytes = {}) {
    out_ << ++serial_ << ' ' << kind;
    for (Id field : fields) {
      out_ << ' ' << field;
    }
    for (auto byte : bytes) {
      out_ << ' ' << static_cast<unsigned>(byte);
    }
    out_ << '\n';
  }

  std::string Text() const { return out_.str(); }

 private:
  Id serial_ = 0;
  std::ostringstream out_;
};

struct Disk {
  std::vector<Item> saved;
  bool fenced = false;

  bool Flush(const Item& item, Id start) {
    if (fenced || item.offset != start + saved.size()) {
      return false;
    }
    saved.push_back(item);
    return true;
  }
};

struct Segment {
  Id number;
  Id writer;
  Id start;
  std::map<Id, Disk> disks;
  std::map<Id, Id> counts;
  Id committed = 0;

  // One cumulative ACK per replica. An old segment can share two of
  // the new writer's disks without sharing its sequence of ACKs.
  bool Hear(Id source, Id peer, Id count) {
    if (source != number || !disks.contains(peer)) {
      return false;
    }
    counts[peer] = std::max(counts[peer], count);
    return true;
  }

  void Append(Tape& tape, const Item& item) {
    tape.Note("issue", {number, 1, writer, item.offset});
    for (auto& [peer, disk] : disks) {
      if (!disk.Flush(item, start)) {
        throw std::logic_error("disk refused append");
      }
      const auto& saved = disk.saved.back();
      const Id count = disk.saved.size();
      tape.Note("flush", {number, peer, count, saved.key}, saved.bytes);

      Hear(number, peer, count);
      tape.Note("ack", {number, peer, count});
    }

    for (const auto& copy : disks) {
      if (counts[copy.first] <= committed) {
        throw std::logic_error("missing ACK");
      }
    }
    tape.Note("commit", {number, ++committed});
  }
};

struct Partition {
  Id log;
  std::map<Id, Item> results;
  Id first = 0;

  void Submit(Tape& tape, Segment& segment, Id stream, Id sequence, Id key, Bytes bytes, bool lose = false) {
    tape.Note("call", {stream, sequence, key}, bytes);
    if (auto prior = results.find(key); prior != results.end()) {
      if (prior->second.bytes != bytes) {
        throw std::logic_error("request changed bytes");
      }
      tape.Note("reply", {key, log, prior->second.offset});
      return;
    }

    const Item item{key, segment.start + segment.committed, std::move(bytes)};
    segment.Append(tape, item);
    results.emplace(key, item);
    tape.Note("save", {key, log, item.offset});
    if (lose) {
      tape.Note("lost", {key});
    } else {
      tape.Note("reply", {key, log, item.offset});
    }
  }
};

struct Intent {
  Id operation;
  Id writer;
  Id archive;
  Id spare;
};

// The new coordinator gets the intent from metadata. Read the length
// from the archive, since the first coordinator lost the fence report.
Segment Recover(Tape& tape, const Intent& intent, const Segment& old) {
  tape.Note("recover", {intent.operation});
  const auto& archive = old.disks.at(intent.archive);
  if (!archive.fenced) {
    throw std::logic_error("no durable fence");
  }

  const Id count = archive.saved.size();
  tape.Note("report", {intent.operation, old.number, intent.archive, count});
  tape.Note("seal", {intent.operation, old.number, count});

  Segment next{old.number + 1, intent.writer, old.start + count, {}, {}};
  for (Id peer : {intent.writer, intent.archive, intent.spare}) {
    next.disks.try_emplace(peer);
  }
  tape.Note("link",
            {intent.operation, next.start, next.number, 1, next.writer, intent.writer, intent.archive, intent.spare});
  tape.Note("activate", {next.number, next.writer});
  return next;
}

// Use the archive up to the seal, then the new leader's committed tail.
// The consumer never reads the producer's retry table.
void Read(Tape& tape, const Partition& book, const Segment& old, const Segment& current, Id offset, Id count) {
  if (offset < book.first) {
    tape.Note("expired", {book.log, offset, book.first});
    return;
  }

  tape.Note("barrier", {current.number, current.committed});
  const Id end = current.start + current.committed;
  if (offset > end) {
    throw std::logic_error("missing records");
  }
  const Id size = std::min(count, end - offset);
  tape.Note("fresh", {book.log, offset, count, size});

  for (Id index = offset; index < offset + size; ++index) {
    const auto& item = index < current.start ? old.disks.at(3).saved.at(index - old.start)
                                             : current.disks.at(current.writer).saved.at(index - current.start);
    tape.Note("record", {item.offset, item.key}, item.bytes);
  }
}

std::string Run() {
  Tape tape;
  Partition book{7, {}};
  Segment old{0, 1, 0, {{1, {}}, {2, {}}, {3, {}}}, {}};
  tape.Note("open", {book.log, old.number, 1, old.writer, 1, 2, 3});
  book.Submit(tape, old, 10, 1, 41, {41});
  book.Submit(tape, old, 10, 2, 42, {42, 0, 255}, true);

  const Intent intent{8, 2, 3, 4};
  tape.Note("intent", {intent.operation, old.number, 1, intent.writer, intent.writer, intent.archive, intent.spare});
  auto& archive = old.disks.at(intent.archive);
  archive.fenced = true;
  tape.Note("fence", {intent.operation, old.number, intent.archive, archive.saved.size()});
  tape.Note("crash", {intent.operation});
  auto current = Recover(tape, intent, old);

  const auto late = old.counts.at(2);
  if (current.Hear(old.number, 2, late)) {
    throw std::logic_error("counted an old ACK");
  }
  tape.Note("stale-ack", {old.number, 2, late});

  if (archive.Flush({99, current.start, {99}}, old.start)) {
    throw std::logic_error("old writer still active");
  }
  tape.Note("refuse", {old.number, 1, old.writer, intent.archive});

  book.Submit(tape, current, 11, 1, 42, {42, 0, 255});
  book.Submit(tape, current, 11, 2, 43, {43});
  const Id resume = book.results.at(42).offset;
  Read(tape, book, old, current, resume, 2);

  book.first = current.start;
  tape.Note("expire", {old.number, book.first});
  old.disks.clear();
  Read(tape, book, old, current, resume, 1);
  Read(tape, book, old, current, book.first, 1);
  tape.Note("end", {});
  return tape.Text();
}
}  // namespace

int main() {
  const auto recording = Run();
  const auto report = quorumkit::history::CheckHistory(recording);
  std::cout << recording;
  std::cerr << report.message << '\n';
  return report.finding == quorumkit::history::Finding::Pass ? 0 : 1;
}
