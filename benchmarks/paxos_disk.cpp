#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "batch.hpp"
#include "head.hpp"
#include "transfer.hpp"
#include "watch.hpp"

namespace quorumkit::paxos {
namespace {

// B has eight votes and an 8 MiB checkpoint. How many bytes reach the file
// before B can reply? Expect a 105-byte promise and 67 bytes for current.
// Time the calls from paxos_save.cpp in a private directory, then read
// back each publication through a new directory owner.
using Clock = std::chrono::steady_clock;
using test::watch;
namespace fs = std::filesystem;

struct Times {
  std::vector<int64_t> ns;

  void Stop(Clock::time_point start) {
    const auto elapsed = Clock::now() - start;
    ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
  }

  void Print(std::string_view phase) {
    std::sort(ns.begin(), ns.end());
    std::cout << ' ' << phase << "_p50_ns=" << ns.at(49) << ' ' << phase << "_p99_ns=" << ns.at(98);
  }
};

struct Case {
  std::string_view call;
  Slot live;
  Slot cut;
  size_t bytes;

  bool ReplacesBase() const { return call == "rotate" || call == "checkpoint"; }
  bool PausesReader() const { return ReplacesBase() && cut != 0; }
  size_t Saves() const { return call == "repeat" ? 0 : call == "replace" ? 2 : 1; }

  // A owns ballots 1, 4, 7 and so on. Use its first ballot above 65,537.
  Ballot Promise() const {
    if (call == "rotate") {
      return 65539;
    }
    if (call == "promise" || call == "checkpoint") {
      return 4;
    }
    return call == "replace" ? 2 : 1;
  }

  // Count the bytes for group file without calling the encoder. Each batch includes one ballot.
  // A base gives every vote its own ballot. Each save publishes 67 bytes.
  size_t Written(const Group& group) const {
    const auto header = 99 + group.overhead + group.Format().size();
    if (ReplacesBase()) {
      const auto votes = live - (call == "checkpoint");
      return 67 + header + 3 + bytes + 85 * votes;
    }
    if (call == "repeat") {
      return 0;
    }
    if (call == "replace") {
      return 2 * (67 + header) + 77 * live;
    }
    return 67 + header + (call == "vote" ? 77 : call == "marker" ? 17 : 0);
  }

  void Check(const Group& group) const {
    assert(watch.written == Written(group) && watch.synced == watch.written);
    assert(watch.file_syncs == 2 * Saves() + ReplacesBase());
    assert(watch.directory_syncs == Saves() + ReplacesBase());
    assert(watch.read == 0);
  }
};

// Prepare a closed fixture, including the full segment for rotation.
// Use the production codecs. Setup has no competing writer or reader.
struct Seed {
  std::string base;
  std::string segment;
  std::string current;

  Seed(const Group& b, Case job) {
    Disk disk{1, {}};
    for (Slot i = 1; i <= job.live; ++i) {
      disk.accepted.emplace_hint(disk.accepted.end(), job.cut + i, Vote{1, std::string(64, 'x')});
    }
    base = EncodeGeneration(b, b.Format(), 1, {job.cut, std::string(job.bytes, 's')}, disk);

    uint64_t sequence = 1;
    if (job.call == "rotate") {
      // Leave the last promise to the reader so B can pin its copy.
      const auto count = journal::kMaxBatches - job.PausesReader();
      for (size_t i = 0; i < count; ++i) {
        ++sequence;
        segment += journal::EncodePromise(b, {1, sequence}, sequence);
      }
    }

    const journal::Head head{
        {1, sequence, segment.size()}, 0, base.size(), bytes::Adler32(base), bytes::Adler32(segment)};
    current = head.Encode();
  }

  static void Write(const fs::path& path, const std::string& data) {
    // Flush the fixture before timing the next file sync. Reopen syncs
    // the directory and checks the contents of all three files.
    const auto close = [](FILE* file) { fclose(file); };
    std::unique_ptr<FILE, decltype(close)> file(fopen(path.c_str(), "wb"), close);
    if (!file || fwrite(data.data(), 1, data.size(), file.get()) != data.size() || fflush(file.get()) != 0 ||
        fsync(fileno(file.get())) != 0) {
      throw std::system_error(errno, std::generic_category(), path.string());
    }
  }

  void Start(const fs::path& home) const {
    Write(home / "base.0", base);
    Write(home / "segment.0", segment);
    Write(home / "current", current);
  }
};

struct Home {
  fs::path path;

  Home() {
    auto name = (fs::temp_directory_path() / "qk-measure.XXXXXX").string();
    if (!mkdtemp(name.data())) {
      throw std::system_error(errno, std::generic_category(), "Create benchmark directory");
    }
    path = name;
  }

  ~Home() {
    std::error_code error;
    fs::remove_all(path, error);
    assert(!error);
  }
};

std::string Request(Case job, const Group& a, const Group& c) {
  const auto last = job.cut + job.live;
  if (job.call == "vote") {
    return EncodeMessage(a, {Kind::kAccept, 1, last + 1, std::string(64, 'y')}, a.Format());
  }
  if (job.call == "repeat" || (job.call == "rotate" && job.PausesReader())) {
    return EncodeMessage(a, {Kind::kAccept, job.Promise(), last, std::string(64, 'x')}, a.Format());
  }
  if (job.call == "marker") {
    return EncodeMessage(a, {Kind::kAccept, 1, last + 1, Marker{1}}, a.Format());
  }
  if (job.call == "replace") {
    return EncodeMessage(c, {Kind::kPromise, 2}, c.Format());
  }

  return EncodeMessage(a, {Kind::kPrepare, job.Promise()}, a.Format());
}

// A's fetch stalls. B replaces its base. Can A still get the exact
// copy from the promise? A checkpoint must also keep the next vote page.
struct Reader {
  Fetch fetch{};
  std::string votes;

  void Pause(Driver& b, const Group& a, Case job) {
    const auto prepare = EncodeMessage(a, {Kind::kPrepare, job.Promise()}, a.Format());
    const auto reply = b.Receive(0, prepare);
    const auto row = DecodeMessage(a, 1, reply.outgoing.at(0).bytes, a.Format()).value();
    fetch = {row.copy.value(), 0};
    assert(fetch.copy.cut == job.cut && fetch.copy.size == job.bytes);
    assert((row.kind == Kind::kVotePage) == (job.live > kSendWindow));

    if (job.call == "rotate") {
      // A has finished preparing. A delayed fetch crosses its next vote.
      return;
    }

    if (row.kind == Kind::kVotePage) {
      votes = EncodeMessage(a, {Kind::kFetchVotes, row.ballot, row.votes.rbegin()->first}, a.Format());
    }

    // A's decision from ballot one finally reaches B.
    const Message decision{Kind::kDecision, 1, job.cut + 1, std::string(64, 'x')};
    const auto learned = b.Receive(0, EncodeMessage(a, decision, a.Format()));
    assert(learned.ready.size() == 1);
  }

  void Resume(Driver& b, const Group& a, Case job) const {
    const auto page = b.Receive(0, EncodeTransfer(a, a.Format(), fetch));
    const auto transfer = DecodeTransfer(a, a.Format(), 1, page.outgoing.at(0).bytes).value();
    const auto& chunk = std::get<Chunk>(transfer);
    assert(chunk.request == fetch);
    assert(chunk.bytes == std::string(std::min<size_t>(kChunkBytes, job.bytes), 's'));

    if (!votes.empty()) {
      const auto reply = b.Receive(0, votes);
      const auto row = DecodeMessage(a, 1, reply.outgoing.at(0).bytes, a.Format()).value();
      assert(row.copy == chunk.request.copy && row.last == job.cut + job.live);
      assert(!row.votes.empty() && row.votes.begin()->first == job.cut + kSendWindow + 1);
    }
  }
};

void Measure(Case job, auto policy) {
  const auto options = policy(1);
  const Group a(policy(0)), b(options), c(policy(2));
  const Seed seed(b, job);
  const auto request = Request(job, a, c);
  Times setup, call, restart;
  test::Watch sample;
  size_t recovery = 0;

  const auto begin = Clock::now();
  for (int i = 0; i < 100; ++i) {
    const auto prepare = Clock::now();
    Home home;
    seed.Start(home.path);
    {
      DirectoryJournal disk(home.path);
      auto voter = Driver::Reopen(options, disk);
      Reader reader;
      if (job.PausesReader()) {
        reader.Pause(voter, a, job);
      }

      Checkpoint copy;
      if (job.call == "checkpoint") {
        copy = {job.cut + 1, std::string(job.bytes, 't')};
      }
      setup.Stop(prepare);

      watch = {};
      const auto start = Clock::now();
      if (job.call == "checkpoint") {
        voter.SaveCheckpoint(std::move(copy));
      } else if (job.call == "replace") {
        const auto ask = voter.Prepare();
        const auto accepts = voter.Receive(2, request);
        assert(ask.outgoing.size() == 2 && accepts.outgoing.size() == 2 * std::min(job.live, kSendWindow));
      } else {
        const auto reply = voter.Receive(0, request);
        assert(reply.outgoing.size() == 1);
      }
      call.Stop(start);
      job.Check(b);
      sample = watch;

      if (job.PausesReader()) {
        reader.Resume(voter, a, job);
      }
    }

    watch = {};
    const auto reopen = Clock::now();
    DirectoryJournal disk(home.path);
    const auto back = Driver::Reopen(options, disk);
    restart.Stop(reopen);
    assert(watch.directory_syncs == 1 && watch.written == 0);
    const auto status = back.GetStatus();
    assert(status.cut == job.cut + (job.call == "checkpoint") && status.promised == job.Promise());

    // Every restart reads exactly one head, even after two saves.
    const auto prior = job.ReplacesBase() ? 0 : seed.base.size() + seed.segment.size();
    const auto data = sample.written - 67 * job.Saves();
    recovery = watch.read;
    assert(recovery == 67 + prior + data);
  }

  const auto elapsed = std::chrono::duration<double>(Clock::now() - begin).count();
  struct rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    throw std::system_error(errno, std::generic_category(), "Read peak memory usage");
  }

  const auto peak = usage.ru_maxrss;
#ifdef __APPLE__
  const auto peak_kib = peak / 1024;
#else
  const auto peak_kib = peak;
#endif

  std::cout << job.call << " live=" << job.live << " cut=" << job.cut << " bytes=" << job.bytes
            << " named=" << (b.overhead != 0) << " encoded=" << sample.written - 67 * job.Saves()
            << " written=" << sample.written << " synced=" << sample.synced << " files=" << sample.file_syncs
            << " directories=" << sample.directory_syncs << " read=" << recovery;
  setup.Print("setup");
  call.Print("call");
  restart.Print("restart");
  std::cout << " peak_kib=" << peak_kib << " elapsed_s=" << elapsed << '\n';
}

size_t Number(std::string_view text) {
  size_t n;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, n);
  if (result.ec != std::errc{} || result.ptr != end) {
    throw std::invalid_argument("Expected a nonnegative number");
  }
  return n;
}

int Run(int argc, char** argv) {
  if (argc != 6) {
    std::cerr << "Usage: paxos_disk promise|vote|repeat|marker|replace|rotate|checkpoint live cut bytes counts|sets\n";
    return 2;
  }

  const Case job{argv[1], Number(argv[2]), Number(argv[3]), Number(argv[4])};
  const auto op = job.call;
  if (op != "promise" && op != "vote" && op != "repeat" && op != "marker" && op != "replace" && op != "rotate" &&
      op != "checkpoint") {
    throw std::invalid_argument("Unknown operation");
  }
  if (job.live > kMaxSlots || job.cut > kLastSlot - kMaxSlots || job.bytes > kMaxStateBytes ||
      (!job.cut && job.bytes) || (job.live == kMaxSlots && (op == "vote" || op == "marker")) ||
      (!job.live && (op == "repeat" || op == "replace" || job.PausesReader())) || (op == "checkpoint" && !job.cut)) {
    throw std::invalid_argument("Invalid live window or checkpoint");
  }

  const auto format = job.cut ? std::optional<std::string>("name/1") : std::nullopt;
  const std::string_view policy(argv[5]);
  if (policy == "sets") {
    Measure(job, [&](Peer peer) { return FamilyOptions{"file", peer, 3, {3, 5, 6}, {3, 5, 6}, format}; });
  } else if (policy == "counts") {
    Measure(job, [&](Peer peer) { return Options{"file", peer, {3, 2, 2}, format}; });
  } else {
    throw std::invalid_argument("Expected counts or sets");
  }
  return 0;
}

}  // namespace
}  // namespace quorumkit::paxos

int main(int argc, char** argv) {
  try {
    return quorumkit::paxos::Run(argc, argv);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
