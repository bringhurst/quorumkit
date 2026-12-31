// The worker pins Bob's fee at index 20. Can the voter publish 21 and
// prune 20 before the archive reaches the other site? Check the original
// saved result after removing both the voter and the worker queue.
#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "file_table.hpp"
#include "files.hpp"
#include "quorumkit/braft/snapshot_download.hpp"

namespace {

namespace fs = std::filesystem;
namespace backup = quorumkit::backup;
namespace compat = quorumkit::braft;
using namespace std::chrono_literals;

constexpr uint64_t kPart = 8 << 20;
constexpr backup::Budget kBudget{256 << 20, 1 << 20};
const backup::Source kFees{"district-2026", "morning", "fees", "receipts/1", 20};
constexpr std::array<unsigned char, 32> kBytes{3, 1, 4};
const backup::Protection kKey{"fixture", kBytes};
const std::string kResult{41, 7, 7};
const std::string kMeta{'a', '\0', 'b'};

backup::Deadline Wait() { return {backup::Deadline::Clock::now() + 30s}; }

template <class Failure, class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const Failure&) {
  }
}

fs::path Private(const fs::path& directory) {
  assert(fs::create_directories(directory));
  fs::permissions(directory, fs::perms::owner_all);
  return directory;
}

void Save(const fs::path& path, std::string_view bytes) {
  std::ofstream out(path, std::ios::binary);
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out << bytes;
  out.close();
}

std::string Read(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  assert(file);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

compat::SnapshotManifest Book(int64_t index) {
  return {index,
          3,
          {"127.0.0.1:5000:0", "127.0.0.1:5001:0"},
          {"127.0.0.1:5000:0"},
          {{"start", {}, {}, {}},
           {"fees/total", kMeta, compat::FileSource::kLocal, "sum"},
           {"fees/empty", "", {}, ""},
           {"fees/results", {}, {}, {}},
           {"end", {}, {}, {}}}};
}

std::unique_ptr<compat::StagedSnapshot> Stage(const fs::path& live, int64_t index, size_t padding) {
  std::error_code ec;
  auto stage = compat::StagedSnapshot::BeginLocal(live, ec);
  assert(stage && !ec);
  const auto& root = stage->Directory();
  Private(root / "fees");
  Save(root / "start", "");
  Save(root / "fees/total", std::string(padding, '\0') + (index == 20 ? '7' : '9'));
  Save(root / "fees/empty", "");
  Save(root / "fees/results", index == 20 ? kResult : kResult + std::string{42, 2, 9});
  Save(root / "end", "");
  assert(!stage->SealLocal(Book(index)));
  return stage;
}

void Check(const fs::path& root, const compat::SnapshotManifest& actual) {
  const auto expected = Book(20);
  assert(actual.index == 20 && actual.term == 3);
  assert(actual.peers == expected.peers && actual.old_peers == expected.old_peers);
  assert(actual.files.size() == expected.files.size());
  for (size_t i = 0; i < actual.files.size(); ++i) {
    const auto& file = actual.files[i];
    const auto& want = expected.files[i];
    assert(file.name == want.name && file.source == want.source);
    assert(file.user_meta == want.user_meta && file.checksum == want.checksum);
    assert(fs::is_regular_file(fs::symlink_status(root / file.name)));
    assert(fs::hard_link_count(root / file.name) == 1);
  }
  assert(Read(root / "start").empty() && Read(root / "end").empty() && Read(root / "fees/empty").empty());
  assert(Read(root / "fees/total") == std::string(kPart, '\0') + '7');
  assert(Read(root / "fees/results") == kResult);
}

// A correct digest alone cannot show that the lengths partition the
// payload. Give each bad table its own matching digest.
void Mapping() {
  namespace detail = backup::detail;
  const detail::FileTable table{Book(20), {0, 1, 0, 3, 0}, backup::Hash("7" + kResult)};
  const auto bytes = detail::EncodeTable(kFees, table);
  const backup::FileCut cut{3, 20, 4, 5, backup::Hash(bytes)};
  const auto decoded = detail::DecodeTable(kFees, cut, bytes);
  assert(decoded.lengths == table.lengths && decoded.payload == table.payload);

  auto bad = [&](std::string_view input) {
    auto expected = cut;
    expected.mapping = backup::Hash(input);
    Reject<std::runtime_error>([&] { (void)detail::DecodeTable(kFees, expected, input); });
  };
  for (size_t i = 0; i < bytes.size(); ++i) bad(std::string_view(bytes).substr(0, i));
  bad(bytes + "x");
  for (const uint64_t size : std::array<uint64_t, 3>{2, 4, UINT64_MAX}) {
    auto wrong = table;
    wrong.lengths[3] = size;
    bad(detail::EncodeTable(kFees, wrong));
  }

  for (const auto* name : {"/fees", "../fees", "fees", "start", "fees/../total", "__raft_snapshot_meta/x"}) {
    auto wrong = table;
    wrong.snapshot.files.back().name = name;
    Reject<std::runtime_error>([&] { (void)detail::EncodeTable(kFees, wrong); });
  }
  auto other = kFees;
  other.instance = "district-2027";
  Reject<std::runtime_error>([&] { (void)detail::DecodeTable(other, cut, bytes); });
}

void Reservations(const fs::path& spool) {
  // A voter with a 1 TiB transfer limit cannot reserve a 512 MiB queue.
  try {
    backup::FileJob job(spool, kFees, {512 << 20, 1 << 20}, backup::kFilePayload);
    assert(false);
  } catch (const backup::InsufficientSpace& error) {
    assert(error.required > backup::kFilePayload && error.available == (512 << 20));
  }
  Reject<std::invalid_argument>([&] { backup::FileJob job(spool, kFees, kBudget, UINT64_MAX); });
  assert(fs::is_empty(spool));
}

void Refusals(const fs::path& live, const fs::path& spool) {
  auto stage = Stage(live, 20, 0);
  Reject<std::runtime_error>(
      [&] { backup::FileJob(spool, kFees, kBudget, 4).Pin({stage->Directory(), stage->Manifest()}); });
  assert(!stage->Publish());
  const compat::PublishedSnapshot source{stage->Directory(), stage->Manifest()};
  auto mismatch = source;
  mismatch.manifest.files[1].user_meta = "other";
  Reject<std::runtime_error>([&] { backup::FileJob(spool, kFees, kBudget, 4).Pin(mismatch); });
  mismatch.manifest.files[1].source = compat::FileSource::kReference;
  assert(!compat::SaveSnapshotManifest(source.directory, mismatch.manifest));
  Reject<std::runtime_error>([&] { backup::FileJob(spool, kFees, kBudget, 4).Pin(mismatch); });
  assert(!compat::SaveSnapshotManifest(source.directory, source.manifest));

  auto attempt = [&](std::string name, size_t limit, backup::Deadline deadline) {
    auto selection = kFees;
    selection.job = name;
    backup::FileJob job(spool, selection, kBudget, limit);
    job.Pin(source);
    Reject<std::system_error>([&] { job.Finish([](const auto&, const auto&) { assert(false); }, deadline); });
    Reject<std::logic_error>([&] { job.Finish(Check, Wait()); });
    assert(!fs::exists(spool / name / "ready"));
  };
  attempt("expired", 4, {backup::Deadline::Clock::now()});
  attempt("short", 3, Wait());
  const auto path = source.directory / "fees/results";
  fs::remove(path);
  fs::create_symlink("total", path);
  attempt("linked", 4, Wait());
  fs::remove(path);
  Save(path, kResult);

  // Leave a failed job in memory while pruning. An exception from the
  // application must release both the reader and the queue lease.
  backup::FileJob refused(spool, kFees, kBudget, 4);
  refused.Pin(source);
  Reject<std::runtime_error>(
      [&] { refused.Finish([](const auto&, const auto&) { throw std::runtime_error("Bad result"); }, Wait()); });
  assert(!fs::exists(spool / kFees.job / "ready"));
  auto replacement = kFees;
  replacement.job = "replacement";
  backup::FileJob reserved(spool, replacement, kBudget, 4);
  auto newer = Stage(live, 21, 0);
  assert(!newer->Publish());
  assert(!compat::PruneSnapshots(live, 21) && !fs::exists(source.directory));
}

void Pin(const fs::path& live, const fs::path& spool) {
  auto first = Stage(live, 20, kPart);
  assert(!first->Publish());
  backup::FileJob job(spool, kFees, kBudget, kPart + 4);
  job.Pin({first->Directory(), first->Manifest()});
  auto next = Stage(live, 21, 0);
  assert(!next->Publish());
  compat::SnapshotPrune pass;
  assert(!compat::PruneSnapshots(live, 21, &pass));
  assert(pass.busy_generations == 1 && fs::exists(first->Directory()));
  job.Finish(Check, Wait());
  assert(!compat::PruneSnapshots(live, 21, &pass));
  assert(!pass.busy_generations && !fs::exists(first->Directory()));
  assert(Read(next->Directory() / "fees/total") == "9");
}

// Even a zero-byte application has a mapping. Put enough file metadata
// in it to make the first part end inside the mapping.
void Empty(const fs::path& root) {
  const auto live = Private(root / "live");
  const auto spool = Private(root / "spool");
  const auto scratch = Private(root / "scratch");
  auto remote = backup::Directory(Private(root / "site"));
  auto manifest = Book(20);
  manifest.files = {{"empty", std::string(kPart, 'a'), {}, {}}};
  std::error_code ec;
  auto stage = compat::StagedSnapshot::BeginLocal(live, ec);
  assert(stage && !ec);
  Save(stage->Directory() / "empty", "");
  assert(!stage->SealLocal(manifest) && !stage->Publish());

  int loads = 0;
  const auto check = [&](const fs::path& directory, const compat::SnapshotManifest& files) {
    assert(files.files.size() == 1 && files.files.front().user_meta == manifest.files.front().user_meta);
    assert(fs::file_size(directory / "empty") == 0);
    ++loads;
  };
  backup::FileJob job(spool, kFees, kBudget, 0);
  job.Pin({stage->Directory(), stage->Manifest()});
  job.Finish(check, Wait());
  const auto plan = backup::FileArchive::Prepare(spool, kFees, kBudget, 1000, kKey, Wait());
  assert(plan.image_bytes > kPart && std::get<backup::FileCut>(plan.cut).payload_bytes == 0);
  backup::Upload(spool, plan, kKey, {"west", *remote, kBudget}, Wait());
  backup::FileArchive(scratch, kBudget).Verify(plan, kKey, *remote, Wait(), check);
  assert(loads == 2 && fs::is_empty(scratch));
}

void Recover(const fs::path& root) {
  const auto live = Private(root / "live");
  const auto spool = Private(root / "spool");
  const auto site = Private(root / "site");
  const auto scratch = Private(root / "scratch");
  const backup::Inventory owner{Private(root / "receipts"), "west", kFees.instance, backup::BraftGroup{}};
  const backup::FileArchive worker(scratch, kBudget);
  Reservations(spool);
  Pin(live, spool);
  fs::remove_all(live);

  const auto prepare = [&] { return backup::FileArchive::Prepare(spool, kFees, kBudget, 1000, kKey, Wait()); };
  const auto plan = prepare();
  assert(prepare().manifest == plan.manifest);
  const auto& cut = std::get<backup::FileCut>(plan.cut);
  assert(cut.index == 20 && cut.term == 3 && cut.files == 5 && cut.payload_bytes == kPart + 4);
  auto store = backup::Directory(site);
  backup::Upload(spool, plan, kKey, {"west", *store, kBudget}, Wait());
  const auto stream = spool / kFees.job / "stream";
  fs::resize_file(stream, fs::file_size(stream) - 1);
  Reject<std::runtime_error>([&] { (void)prepare(); });

  const backup::Inventory native{owner.path, "west", kFees.instance};
  Reject<std::invalid_argument>([&] { (void)worker.Confirm(native, plan, kKey, *store, Wait(), Check); });
  Reject<std::runtime_error>([&] {
    (void)worker.Confirm(owner, plan, kKey, *store, Wait(),
                         [](const auto&, const auto&) { throw std::runtime_error("Missing saved result"); });
  });
  assert(!owner.Latest("fees") && fs::is_empty(scratch));
  assert(worker.Confirm(owner, plan, kKey, *store, Wait(), Check).plan.Through() == 20);
  store.reset();
  fs::remove_all(spool);

  auto recovered = backup::Directory(site);
  auto saved = owner.Latest("fees");
  assert(saved && saved->plan.manifest == plan.manifest);
  Reject<std::runtime_error>([&] { (void)native.Latest("fees"); });
  worker.Verify(saved->plan, kKey, *recovered, Wait(), Check);
  assert(fs::is_empty(scratch));

  // Part zero has already started a file when part one fails. The
  // loader must never see that prefix, even with a valid manifest.
  const auto last = site / "v1" / kFees.instance / kFees.job / "parts/1";
  auto damaged = Read(last);
  damaged.back() ^= 1;
  Save(last, damaged);
  Reject<std::runtime_error>(
      [&] { worker.Verify(saved->plan, kKey, *recovered, Wait(), [](const auto&, const auto&) { assert(false); }); });
  assert(fs::is_empty(scratch));
}

}  // namespace

int main() {
  auto name = (fs::temp_directory_path() / "braft-archive.XXXXXX").string();
  assert(mkdtemp(name.data()));
  const fs::path root(name);
  Mapping();
  Refusals(Private(root / "old"), Private(root / "refused"));
  Empty(root / "empty");
  Recover(root);
  fs::remove_all(root);
}
