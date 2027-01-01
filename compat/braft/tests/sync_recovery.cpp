#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../configuration_record.hpp"
#include "../segment_records.hpp"
#include "../snapshot_cursor.hpp"
#include "../storage/proto_file.hpp"
#include "../storage/segment_storage.hpp"
#include "child_process.hpp"
#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/log_metadata.hpp"
#include "quorumkit/braft/segment_log.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace {

namespace compat = quorumkit::braft;

std::filesystem::path TempDirectory() {
  auto path = (std::filesystem::temp_directory_path() / "quorumkit-reopen-sync.XXXXXX").string();
  assert(mkdtemp(path.data()) != nullptr);
  return path;
}

void ReleaseDirectoryLock() {
  const auto directory = TempDirectory();
  std::vector<compat::detail::File> locks;
  assert(!compat::detail::LockDirectory(directory, locks));

  // Closing the child's copy cannot release its parent's lock.
  const pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    locks.clear();
    _exit(0);
  }

  int status = 0;
  assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);

  // Keep a reference to the open file after its owner closes the store.
  const compat::detail::File pinned(dup(locks.front().Get()));
  assert(pinned.Get() >= 0);
  assert(compat::detail::LockDirectory(directory, locks) == std::errc::resource_unavailable_try_again);
  locks.clear();

  assert(!compat::detail::LockDirectory(directory, locks));
  locks.clear();
  std::filesystem::remove_all(directory);
}

void SyncLogBeforeReopen() {
  const auto directory = TempDirectory();
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec);

  // The entry reached the file, but its directory entry was not synced.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  const compat::LogRecord record{1, compat::EntryType::kData, "command"};
  assert(log->ReplaceSuffix(0, {&record, 1}) == std::errc::io_error);
  assert(!log->BytesThrough(0) && !log->BytesThrough(1));
  log.reset();

  assert(!compat::SegmentLog::Open(directory, {}, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec && log->LastIndex() == 1);

  log.reset();
  std::filesystem::remove_all(directory);
}

compat::FollowerOptions Registry(const std::filesystem::path& directory) {
  // Each header takes 24 bytes. The opening no-op and Dave fill the
  // first segment. The voter must rotate before it can write Steve.
  const std::string local = "127.0.0.1:5000:0";
  return {.data_directory = directory,
          .group_id = "registry",
          .local_peer = local,
          .snapshot_voters = {{local}, {}},
          .log_options = {.max_entry_bytes = 5, .segment_bytes = 52}};
}

void WriteAcrossSegments(const std::filesystem::path& directory, std::string_view cut) {
  using Proposal = compat::Driver::Proposal;
  std::error_code ec;
  const auto apply = [](uint64_t, const compat::StoredLogRecord& record) {
    // Every cut happens before the first data entry can reach the application.
    assert(record.type == compat::EntryType::kNoOp);
    return std::error_code{};
  };
  auto driver = compat::Driver::Open(Registry(directory), {.election_jitter_ms = 0}, 0, apply, ec);
  assert(driver && !ec && !driver->Tick(1000));
  compat::ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready && view.applied == 1);
  const auto term = view.status.hard_state.term;
  quorumkit::raft::LogPosition last{};

  // The store has a tighter limit than the transport. Check the last
  // payload before assigning an index to the first one.
  const std::array invalid{Proposal{term, "Dave"}, Proposal{term, "Shirley"}};
  assert(driver->SubmitBatch(1001, invalid, last) == std::errc::message_size);
  assert(last.index == 0 && !driver->GetView(view) && view.status.last_log.index == 1);

  if (cut != "after") {
    assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", (directory / "log").c_str(), 1) == 0);
    if (cut == "before") {
      assert(setenv("QUORUMKIT_EXIT_BEFORE_DIRECTORY_SYNC", "1", 1) == 0);
    }
  }

  const std::array changes{Proposal{term, "Dave"}, Proposal{term, "Steve"}, Proposal{term, "filed"}};
  const auto appended = [&](quorumkit::raft::LogPosition first) {
    // Kill the voter at its first notification. The last record must be
    // durable even though its host callback has yet to run.
    assert(cut == "after" && first.term == term && first.index == 2 && last.index == 4);
    _exit(0);
  };
  assert(driver->SubmitBatch(1002, changes, last, appended) == std::errc::io_error);
  assert(cut == "error" && last.index == 0 && driver->AppliedIndex() == 1);
  assert(driver->Tick(1003) == std::errc::io_error && driver->TakeRequests().empty());
}

void RecoverQueuedWrites(const char* binary, std::string_view cut) {
  const auto directory = TempDirectory();
  for (const auto* name : {"log", "raft_meta", "snapshot"}) {
    std::filesystem::create_directory(directory / name);
  }

  compat::test::RunChild(binary, {"batch", directory.string(), std::string(cut)});

  // The old term's entries only reach the application when the new
  // leader commits its opening barrier. Replay each surviving byte once.
  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const compat::StoredLogRecord& record) {
    if (record.type == compat::EntryType::kData) {
      assert(index == applied.size() + 2);
      applied.push_back(record.payload);
    }

    return std::error_code{};
  };

  std::error_code ec;
  auto driver = compat::Driver::Open(Registry(directory), {.election_jitter_ms = 0}, 0, apply, ec);
  assert(driver && !ec && applied.empty() && !driver->Tick(1000));
  const auto expected =
      cut == "after" ? std::vector<std::string>{"Dave", "Steve", "filed"} : std::vector<std::string>{"Dave"};
  assert(applied == expected && driver->AppliedIndex() == expected.size() + 2);
  driver.reset();
  std::filesystem::remove_all(directory);
}

void CheckAppendLimits() {
  const auto directory = TempDirectory();
  for (const auto* name : {"log", "raft_meta", "snapshot"}) {
    std::filesystem::create_directory(directory / name);
  }

  const std::string local = "127.0.0.1:5000:0";
  const std::string leader = "127.0.0.1:5001:0";
  const auto bytes = local.size() + leader.size();
  const compat::FollowerOptions replica{.data_directory = directory,
                                        .group_id = "g",
                                        .local_peer = local,
                                        .snapshot_voters = {.peers = {local, leader}, .old_peers = {}},
                                        .log_options = {.max_entry_bytes = bytes}};
  const compat::DriverOptions limits{
      .max_entries_per_append = 2, .max_bytes_per_append = bytes, .max_voters_per_append = 2};

  std::error_code ec;
  auto driver = compat::Driver::Open(
      replica, limits, 0, [](uint64_t, const compat::StoredLogRecord&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  compat::AppendEntriesRequest append{.group_id = "g",
                                      .server_id = leader,
                                      .peer_id = local,
                                      .term = 1,
                                      .prev_log_term = 0,
                                      .prev_log_index = 0,
                                      .committed_index = 0,
                                      .entries = {}};

  const auto receive = [&] {
    compat::RpcPacket packet, response;
    assert(!compat::EncodeAppendEntries(append, packet.body, packet.attachment));
    return driver->Receive(1, compat::RpcMethod::kAppendEntries, packet, response);
  };

  const compat::AppendEntry noop{1, compat::EntryType::kNoOp, {}, {}, {}};
  append.entries = {noop, noop, noop};
  assert(receive() == std::errc::message_size);

  const std::string oversized(bytes + 1, 'x');
  append.entries = {{1, compat::EntryType::kData, oversized, {}, {}}};
  assert(receive() == std::errc::message_size);

  // Count both voter lists even when all the names fit.
  append.entries = {{1, compat::EntryType::kConfiguration, {}, {"a:1:0", "b:2:0"}, {"a:1:0"}}};
  assert(receive() == std::errc::message_size);

  // The two names use the entire byte budget.
  append.entries = {{1, compat::EntryType::kConfiguration, {}, {local}, {leader}},
                    {1, compat::EntryType::kData, "x", {}, {}}};
  assert(receive() == std::errc::message_size);

  quorumkit::raft::Status status;
  assert(!driver->GetStatus(status) && status.last_log.index == 0);

  const std::string fits(bytes, 'x');
  append.entries = {noop, {1, compat::EntryType::kData, fits, {}, {}}};
  assert(!receive());
  assert(!driver->GetStatus(status) && status.last_log.index == 2);
  driver.reset();

  auto follower = compat::FollowerReceiver::Open(replica, ec, limits.AppendLimits());
  assert(follower && !ec);

  append.entries = {noop, noop, noop};
  compat::RpcPacket packet;
  assert(!compat::EncodeAppendEntries(append, packet.body, packet.attachment));

  std::string response;
  assert(follower->AppendEntries(packet.body, packet.attachment, response) == std::errc::message_size);
  assert(!follower->GetStatus(status) && status.last_log.index == 2);

  follower.reset();
  std::filesystem::remove_all(directory);
}

// Place the second header across a 64 KiB read, then repeat with the
// payload crossing instead. The third record spans two whole reads.
void RecoverAcrossReads(std::size_t left) {
  const auto directory = TempDirectory();
  const auto file = directory / "log_inprogress_00000000000000000001";
  constexpr std::size_t block = 64 * 1024;
  constexpr std::size_t header = 24;
  const std::string first(block - header - left, 'a');
  const std::string large(2 * block + 1, 'b');
  const compat::LogRecord entries[] = {{1, compat::EntryType::kData, first},
                                       {2, compat::EntryType::kData, "Steve"},
                                       {2, compat::EntryType::kData, large},
                                       {3, compat::EntryType::kNoOp, {}}};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec && !log->ReplaceSuffix(0, entries));
  log.reset();

  // A local size limit cannot turn a complete record into a torn tail.
  const auto size = std::filesystem::file_size(file);
  assert(!compat::SegmentLog::Open(directory, {.max_entry_bytes = large.size() - 1}, ec));
  assert(ec == std::errc::message_size && std::filesystem::file_size(file) == size);

  log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec && log->LastIndex() == 4);
  int64_t index = 0;
  for (const auto& entry : entries) {
    compat::StoredLogRecord read;
    ++index;
    assert(log->Term(index) == entry.term && log->Type(index) == entry.type);
    assert(!log->Read(index, read) && read.payload == entry.payload);
  }
  log.reset();

  // Lose the last byte of the large payload. Keep the correction and
  // truncate through the last complete record, even after reading ahead.
  std::filesystem::resize_file(file, size - header - 1);
  log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec && log->LastIndex() == 2);
  const auto end = block - left + header + 5;
  assert(std::filesystem::file_size(file) == end);
  log.reset();

  // A complete record with a bad checksum must fail the open in place.
  std::fstream damaged(file, std::ios::binary | std::ios::in | std::ios::out);
  damaged.seekp(end - 1).put('X');
  damaged.close();
  assert(damaged && !compat::SegmentLog::Open(directory, {}, ec));
  assert(ec == std::errc::illegal_byte_sequence && std::filesystem::file_size(file) == end);
  std::filesystem::remove_all(directory);
}

void ReadCurrentSegment() {
  const auto directory = TempDirectory();
  const auto file = directory / "log_inprogress_00000000000000000001";
  const auto previous = directory / "previous";
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, {}, ec);
  const compat::LogRecord entries[] = {{1, compat::EntryType::kData, "Dave"}, {2, compat::EntryType::kData, "Steve"}};
  assert(log && !ec && !log->ReplaceSuffix(0, entries));

  // Simulate losing the name after the first read. The descriptor can
  // still read Steve. A missing segment must stop the replay.
  compat::StoredLogRecord record;
  assert(!log->Read(1, record) && record.payload == "Dave");
  std::filesystem::rename(file, previous);
  assert(log->Read(2, record) == std::errc::no_such_file_or_directory);
  assert(record.payload == "Dave");
  std::filesystem::rename(previous, file);

  // Repeat with a damaged replacement under the original name. Then
  // damage the same inode in place. Both reads must check the checksum.
  assert(!log->Read(1, record));
  std::filesystem::rename(file, previous);
  std::filesystem::copy_file(previous, file);
  const auto damage = [&] {
    std::fstream out(file, std::ios::in | std::ios::out | std::ios::binary);
    out.seekp(-1, std::ios::end).put('X');
    out.close();
    assert(out);
  };
  damage();
  assert(log->Read(2, record) == std::errc::illegal_byte_sequence);
  std::filesystem::rename(previous, file);
  assert(!log->Read(1, record));
  damage();
  assert(log->Read(2, record) == std::errc::illegal_byte_sequence);

  // Replacing the suffix under the directory lock must also drop the
  // current reader. Reuse its next index for a different command.
  assert(!log->Read(1, record));
  const compat::LogRecord replacement{3, compat::EntryType::kData, "Shirley"};
  assert(!log->ReplaceSuffix(1, {&replacement, 1}));
  assert(!log->Read(2, record) && record.payload == "Shirley" && record.term == 3);
  log.reset();
  std::filesystem::remove_all(directory);
}

void RecoverAfterInterruptedSegmentCut(bool background) {
  const auto directory = TempDirectory();
  const auto log_path = directory / "log";
  const auto metadata = directory / "raft_meta";
  for (const auto& path : {log_path, metadata, directory / "snapshot"}) {
    std::filesystem::create_directory(path);
  }

  const std::string local = "127.0.0.1:5000:0";
  const std::string old_leader = "127.0.0.1:5001:0";
  const std::string leader = "127.0.0.1:5002:0";
  const compat::FollowerOptions options{.data_directory = directory,
                                        .group_id = "g",
                                        .local_peer = local,
                                        .snapshot_voters = {.peers = {local, old_leader, leader}, .old_peers = {}},
                                        .log_options = {.segment_bytes = 1}};
  std::error_code ec;
  assert(!compat::SaveHardState(metadata, {.term = 1, .voted_for = old_leader}));
  {
    auto log = compat::SegmentLog::Open(log_path, options.log_options, ec);
    const std::array records{compat::LogRecord{1, compat::EntryType::kData, "kept"},
                             compat::LogRecord{1, compat::EntryType::kData, "old second"},
                             compat::LogRecord{1, compat::EntryType::kData, "old third"}};
    assert(log && !ec && !log->ReplaceSuffix(0, records));
  }

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t, const compat::StoredLogRecord& record) {
    applied.push_back(record.payload);
    return std::error_code{};
  };
  auto driver = compat::Driver::Open(options, {}, 0, apply, ec);
  assert(driver && !ec);
  compat::AppendEntriesRequest append{.group_id = "g",
                                      .server_id = old_leader,
                                      .peer_id = local,
                                      .term = 1,
                                      .prev_log_term = 1,
                                      .prev_log_index = 1,
                                      .committed_index = 1,
                                      .entries = {}};
  compat::RpcPacket request, response;
  assert(!compat::EncodeAppendEntries(append, request.body, request.attachment));

  const auto receive = [&](compat::TimeMs now) {
    if (!background) {
      return driver->Receive(now, compat::RpcMethod::kAppendEntries, request, response);
    }

    // Free the RPC packet before the worker sees it. The heartbeat has
    // no disk work. Both attempts at the replacement need a new suffix.
    quorumkit::raft::AppendWrite write;
    assert(!driver->PrepareAppend(now, compat::RpcPacket(request), write));
    assert(write.NeedsStorage() == (now != 1));
    assert(driver->Tick(now) == std::errc::operation_in_progress);
    auto result = std::async(std::launch::async, [job = std::move(write)]() mutable { return std::move(job).Run(); });
    return driver->CompleteAppend(now, result.get(), response);
  };
  assert(!receive(1));
  assert(applied == std::vector<std::string>{"kept"});

  // The sync after unlinking the third segment fails. The planned cut is
  // at one, so the second segment has not been removed yet.
  append.term = 2;
  append.server_id = leader;
  append.committed_index = 2;
  append.entries.push_back(
      {.term = 2, .type = compat::EntryType::kData, .data = "replacement", .peers = {}, .old_peers = {}});
  assert(!compat::EncodeAppendEntries(append, request.body, request.attachment));
  response = {};
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", log_path.c_str(), 1) == 0);
  assert(receive(2) == std::errc::io_error);
  assert(response.body.empty() && response.attachment.empty());
  assert(applied == std::vector<std::string>{"kept"});
  assert(driver->Receive(3, compat::RpcMethod::kAppendEntries, request, response));
  driver.reset();
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);

  compat::HardState hard;
  assert(!compat::LoadHardState(metadata, hard) && hard.term == 2 && !hard.voted_for);
  {
    auto log = compat::SegmentLog::Open(log_path, options.log_options, ec);
    assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 2);
    compat::StoredLogRecord record;
    assert(!log->Read(1, record) && record.term == 1 && record.payload == "kept");
    assert(!log->Read(2, record) && record.term == 1 && record.payload == "old second");
  }

  applied.clear();
  driver = compat::Driver::Open(options, {}, 4, apply, ec);
  assert(driver && !ec && applied.empty());
  quorumkit::raft::Status status;
  assert(!driver->GetStatus(status) && status.last_log.index == 2 && status.last_log.term == 1);
  assert(!receive(5));
  compat::AppendEntriesResponse reply;
  assert(!compat::DecodeAppendResponse(response.body, reply) && reply.success);
  const std::vector<std::string> expected{"kept", "replacement"};
  assert(applied == expected);

  driver.reset();
  std::filesystem::remove_all(directory);
}

// Give each fee its own file. The last one stays open.
void FiveSegments(const std::filesystem::path& directory) {
  const auto options = compat::SegmentLog::Options{.segment_bytes = 1};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec);
  for (int64_t i = 1; i <= 5; ++i) {
    const auto value = std::to_string(i);
    const compat::LogRecord record{i, compat::EntryType::kData, value};
    assert(!log->ReplaceSuffix(i - 1, {&record, 1}));
  }
}

compat::detail::LogInventory Inventory(const std::filesystem::path& directory, uint64_t cut,
                                       std::optional<uint64_t> receipt = std::nullopt) {
  std::vector<compat::detail::File> locks;
  assert(!compat::detail::LockDirectory(directory, locks));
  compat::detail::LogInventory result;
  assert(!compat::detail::InspectSegments(directory, locks.front().Get(), compat::SegmentLog::Options{}.max_entry_bytes,
                                          {cut, receipt}, result));

  // Check the allocated blocks against the directory entries still on
  // disk. The marker and the operator's notes are outside this count.
  uint64_t allocated = 0;
  for (const auto& file : std::filesystem::directory_iterator(directory)) {
    const auto name = file.path().filename();
    if (name == "log_meta" || name == "notes" || name == "old-link" || name == "log_7.tmp") continue;
    struct stat info{};
    assert(lstat(file.path().c_str(), &info) == 0 && S_ISREG(info.st_mode));
    allocated += static_cast<uint64_t>(info.st_blocks) * 512;
  }
  assert(result.allocated_bytes == allocated);
  return result;
}

// Full scan for the oracle. The live query uses only indexed offsets.
void CheckBytes(const compat::SegmentLog& log) {
  const auto first = log.FirstIndex();
  const auto last = log.LastIndex();
  assert(!log.BytesThrough(first - 2));
  assert(log.BytesThrough(first - 1) == 0);
  if (last != INT64_MAX) assert(!log.BytesThrough(last + 1));

  uint64_t bytes = 0;
  for (auto index = first - 1; index < last;) {
    ++index;
    compat::StoredLogRecord record;
    assert(!log.Read(index, record));
    bytes += 24 + record.payload.size();
    assert(log.BytesThrough(index) == bytes);
  }
}

// Put the cut on a file boundary, in a closed segment and in the open
// file. Replacing a suffix must also change the count when the last index
// stays the same. Reopen after each edit to check the rebuilt index.
void VisibleBytes(std::size_t segment_bytes) {
  const auto directory = TempDirectory();
  const compat::SegmentLog::Options options{.segment_bytes = segment_bytes};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec);
  const auto reopen = [&] {
    CheckBytes(*log);
    const auto total = log->BytesThrough(log->LastIndex());
    log.reset();
    assert(Inventory(directory, 0).live_bytes == total);
    log = compat::SegmentLog::Open(directory, options, ec);
    assert(log && !ec);
    CheckBytes(*log);
  };

  using Type = compat::EntryType;
  const compat::LogRecord fees[] = {{1, Type::kNoOp, {}},
                                    {1, Type::kData, "7"},
                                    {1, Type::kData, "2"},
                                    {2, Type::kNoOp, {}},
                                    {2, Type::kData, "123"}};
  CheckBytes(*log);
  assert(!log->ReplaceSuffix(0, fees));
  reopen();
  assert(log->BytesThrough(5) == 125);
  assert(!log->CompactPrefix(2));
  reopen();
  assert(log->BytesThrough(5) == 101);

  const compat::LogRecord replacement[] = {{3, Type::kData, "12345"}, {3, Type::kNoOp, {}}, {3, Type::kData, "6"}};
  assert(!log->ReplaceSuffix(2, replacement));
  reopen();
  assert(log->BytesThrough(5) == 103);
  assert(!log->CompactPrefix(4));
  assert(!log->CompactPrefix(4));
  reopen();
  assert(log->BytesThrough(5) == 49);

  const compat::LogRecord later[] = {{3, Type::kData, "12"}, {3, Type::kData, "123"}};
  assert(!log->ReplaceSuffix(3, later));
  assert(log->BytesThrough(3) == 0 && log->BytesThrough(4) == 26 && log->BytesThrough(5) == 53);
  reopen();

  assert(!log->ReplaceSuffix(3, {}));
  reopen();
  assert(!log->Reset(INT64_MAX));
  assert(!log->ReplaceSuffix(INT64_MAX - 1, std::span{fees, 1}));
  reopen();
  assert(log->BytesThrough(INT64_MAX) == 24);
  log.reset();
  std::filesystem::remove_all(directory);
}

// A crash after replacing log_meta can leave any of the old files.
// Inspection must preserve the directory. Recovery owns the cleanup.
void InterruptedPrefix(unsigned survivors) {
  const auto directory = TempDirectory();
  FiveSegments(directory);
  const auto options = compat::SegmentLog::Options{.segment_bytes = 1};
  const auto closed = [&](int64_t index) { return directory / compat::detail::ClosedSegmentName(index, index); };
  std::error_code ec;
  assert(!compat::SaveFirstLogIndex(directory, 4));
  for (unsigned i = 1; i <= 3; ++i) {
    if (!(survivors & (1u << (i - 1)))) {
      assert(std::filesystem::remove(closed(i)));
    }
  }
  std::ofstream(directory / "notes") << "unrelated";
  std::filesystem::create_symlink("missing-target", directory / "old-link");
  std::ofstream(directory / "log_7.tmp") << "private";
  {
    std::vector<compat::detail::File> locks;
    assert(!compat::detail::LockDirectory(directory, locks));
    uint64_t last = 0;
    assert(!compat::detail::InspectLog(directory, locks.front().Get(), options.max_entry_bytes, last));
    assert(last == 5);
  }

  const auto before = Inventory(directory, 4, 3);
  // Even a surviving file for entry three has no live receipt term.
  assert(!before.receipt_term);
  const auto count = static_cast<uint64_t>(std::popcount(survivors));
  assert(before.first == 4 && before.last == 5 && before.first_term == 4 && before.last_term == 5);
  assert(before.cut_term == 4 && before.obsolete_files == count && before.obsolete_bytes == 25 * count);
  assert(before.live_bytes == 50 && !before.overlap_bytes && !before.tail_bytes);
  assert(before.other_names == 3);

  // The directory sync makes a rename from the previous process
  // durable. A failed sync leaves the old prefix available.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  assert(!compat::SegmentLog::Open(directory, options, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  for (unsigned i = 1; i <= 3; ++i) {
    assert(std::filesystem::exists(closed(i)) == bool(survivors & (1u << (i - 1))));
  }

  for (int pass = 0; pass < 2; ++pass) {
    auto log = compat::SegmentLog::Open(directory, options, ec);
    assert(log && !ec && log->FirstIndex() == 4 && log->LastIndex() == 5);
    for (auto i : {4, 5}) {
      compat::StoredLogRecord saved;
      assert(log->Term(i) == i && !log->Read(i, saved) && saved.payload == std::to_string(i));
    }
    assert(!log->Term(3));
    for (auto i : {1, 2, 3}) {
      assert(!std::filesystem::exists(closed(i)));
    }
    assert(std::filesystem::exists(directory / "notes"));
    log.reset();
    const auto after = Inventory(directory, 3);
    assert(!after.cut_term && after.live_bytes == 50 && !after.obsolete_files && !after.obsolete_bytes);
    assert(after.other_names == 3 && std::filesystem::is_symlink(directory / "old-link"));
    assert(std::filesystem::file_size(directory / "log_7.tmp") == 7);
  }

  auto log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && !log->CompactPrefix(6));
  log.reset();
  log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && log->FirstIndex() == 6 && log->LastIndex() == 5);
  assert(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator{}) == 4);
  log.reset();
  const auto empty = Inventory(directory, 5);
  assert(empty.other_names == 3);
  assert(empty.first == 6 && empty.last == 5 && !empty.first_term && !empty.last_term && !empty.cut_term);
  assert(!empty.live_bytes && !empty.allocated_bytes && !empty.obsolete_files);
  std::filesystem::remove_all(directory);
}

// The marker writer cannot create its temporary file. Nothing in the
// old prefix is eligible for removal on this open or the next one.
void FailBeforeMarker() {
  const auto directory = TempDirectory();
  FiveSegments(directory);
  const auto temp = directory / "log_meta.quorumkit.tmp";
  assert(std::filesystem::create_directory(temp));

  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec && log->CompactPrefix(4));
  log.reset();
  assert(std::filesystem::remove(temp));

  for (int pass = 0; pass < 2; ++pass) {
    log = compat::SegmentLog::Open(directory, {}, ec);
    assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 5);
    for (int i = 1; i <= 5; ++i) {
      compat::StoredLogRecord record;
      assert(!log->Read(i, record) && record.term == i && record.payload == std::to_string(i));
    }
    log.reset();
  }
  std::filesystem::remove_all(directory);
}

// The child stops on one side of a directory sync during the cut.
// The parent observes the names before the next recovery can run.
void StopDuringCut(const std::filesystem::path& directory, const char* number, bool after) {
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, {}, ec);
  assert(log && !ec);

  assert(setenv("QUORUMKIT_PREFIX_SYNC", number, 1) == 0);
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  if (after) {
    assert(setenv("QUORUMKIT_AFTER_SYNC", "1", 1) == 0);
  }
  assert(!log->CompactPrefix(4));
  assert(false);  // The selected sync did not happen.
}

void CheckCut(const char* binary, int number, bool after) {
  const auto directory = TempDirectory();
  FiveSegments(directory);
  compat::test::RunChild(binary, {"prefix", directory.string(), std::to_string(number), after ? "after" : "before"});

  // The first sync follows the marker rename. The next three follow
  // the unlinks, advancing one file at a time.
  for (int i = 1; i <= 4; ++i) {
    const auto file = directory / compat::detail::ClosedSegmentName(i, i);
    assert(std::filesystem::exists(file) == (i >= number));
  }
  std::optional<int64_t> first;
  assert(!compat::LoadFirstLogIndex(directory, first) && first == 4);

  for (int pass = 0; pass < 2; ++pass) {
    std::error_code ec;
    auto log = compat::SegmentLog::Open(directory, {}, ec);
    assert(log && !ec && log->FirstIndex() == 4 && log->LastIndex() == 5);
    for (int i : {4, 5}) {
      compat::StoredLogRecord record;
      assert(!log->Read(i, record) && record.term == i && record.payload == std::to_string(i));
    }
    assert(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator{}) == 3);
  }
  std::filesystem::remove_all(directory);
}

// A failed close on the temporary marker must leave both the previous
// marker and every log entry available on the next open.
void FailMarkerClose() {
  const auto directory = TempDirectory();
  const compat::SegmentLog::Options options{.segment_bytes = 1};
  const std::array records{compat::LogRecord{1, compat::EntryType::kData, "7"},
                           compat::LogRecord{2, compat::EntryType::kData, "2"}};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && !log->ReplaceSuffix(0, records));

  const auto marker = directory / "log_meta.quorumkit.tmp";
  assert(setenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE", marker.c_str(), 1) == 0);
  assert(log->CompactPrefix(2) == std::errc::io_error);
  assert(!log->BytesThrough(1) && !log->BytesThrough(2));
  assert(unsetenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE") == 0);
  log.reset();

  assert(!std::filesystem::exists(marker));
  for (int restart = 0; restart < 2; ++restart) {
    log = compat::SegmentLog::Open(directory, options, ec);
    assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 2);
    compat::StoredLogRecord record;
    assert(!log->Read(1, record) && record.term == 1 && record.payload == "7");
    assert(!log->Read(2, record) && record.term == 2 && record.payload == "2");
    log.reset();
  }
  std::filesystem::remove_all(directory);
}

void PublicationState() {
  using compat::detail::Publication;
  using compat::detail::WriteProtoFile;
  const auto directory = TempDirectory();
  const auto temporary = directory / "image.quorumkit.tmp";
  const auto current = [&] {
    std::optional<std::string> bytes;
    assert(!compat::detail::ReadProtoFile(directory, "image", 32, bytes) && bytes);
    return *bytes;
  };

  const auto first = WriteProtoFile(directory, "image", "7");
  assert(first.state == Publication::kPublished && !first.error && current() == "7");
  assert(setenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE", temporary.c_str(), 1) == 0);
  const auto closed = WriteProtoFile(directory, "image", "9");
  assert(unsetenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE") == 0);
  assert(closed.state == Publication::kUnchanged && closed.error == std::errc::io_error);
  assert(current() == "7" && !std::filesystem::exists(temporary));

  // Both rename outcomes report EIO. The owner has to stop and read
  // the published file again before using the cut.
  assert(setenv("QUORUMKIT_RENAME_IO_ERROR", directory.c_str(), 1) == 0);
  const auto before = WriteProtoFile(directory, "image", "9");
  assert(before.state == Publication::kUncertain && before.error == std::errc::io_error);
  assert(current() == "7" && std::filesystem::exists(temporary));
  assert(setenv("QUORUMKIT_ERROR_AFTER_RENAME", "1", 1) == 0);
  const auto after = WriteProtoFile(directory, "image", "9");
  assert(unsetenv("QUORUMKIT_ERROR_AFTER_RENAME") == 0);
  assert(unsetenv("QUORUMKIT_RENAME_IO_ERROR") == 0);
  assert(after.state == Publication::kUncertain && after.error == std::errc::io_error);
  assert(current() == "9" && !std::filesystem::exists(temporary));

  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  const auto unsynced = WriteProtoFile(directory, "image", "10");
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  assert(unsynced.state == Publication::kUncertain && unsynced.error == std::errc::io_error);
  assert(current() == "10");
  std::filesystem::remove_all(directory);
}

void FailVoteClose() {
  const auto directory = TempDirectory();
  const std::string voter = "127.0.0.1:5000:0";
  assert(!compat::SaveHardState(directory, {.term = 1, .voted_for = voter}));

  const auto pending = directory / "raft_meta.quorumkit.tmp";
  assert(setenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE", pending.c_str(), 1) == 0);
  assert(compat::SaveHardState(directory, {.term = 2, .voted_for = {}}) == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE") == 0);
  assert(!std::filesystem::exists(pending));
  compat::HardState vote;
  assert(!compat::LoadHardState(directory, vote) && vote.term == 1 && vote.voted_for == voter);
  std::filesystem::remove_all(directory);
}

// A segment can straddle the cut. Keep all its bytes until the last
// entry in it falls below the durable first index.
void KeepOverlappingPrefix() {
  const auto directory = TempDirectory();
  const compat::SegmentLog::Options options{.segment_bytes = 28};
  const std::array records{compat::LogRecord{1, compat::EntryType::kData, "one"},
                           compat::LogRecord{2, compat::EntryType::kData, "two"},
                           compat::LogRecord{3, compat::EntryType::kData, "three"}};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && !log->ReplaceSuffix(0, records));
  log.reset();

  const auto overlap = directory / compat::detail::ClosedSegmentName(1, 2);
  const auto bytes = std::filesystem::file_size(overlap);
  assert(!compat::SaveFirstLogIndex(directory, 2));
  const auto open = directory / compat::detail::OpenSegmentName(3);
  std::ofstream(open, std::ios::app) << "torn";
  const auto report = Inventory(directory, 3, 2);
  assert(report.receipt_term == 2 && !Inventory(directory, 3, 1).receipt_term);
  assert(report.first == 2 && report.last == 3 && report.cut_term == 3);
  assert(report.overlap_bytes == 27 && report.live_bytes == 56 && report.tail_bytes == 4);
  assert(!report.obsolete_files && std::filesystem::file_size(open) == 33);

  log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && !log->Term(1) && log->Term(2) == 2 && log->Term(3) == 3);
  assert(std::filesystem::file_size(overlap) == bytes);
  log.reset();

  // This time the cut covers the open file as well. A sync failure
  // leaves both files in place until the marker survives a restart.
  assert(!compat::SaveFirstLogIndex(directory, 4));
  const auto stale = Inventory(directory, 3);
  assert(stale.obsolete_files == 2 && stale.obsolete_bytes == 83 && !stale.live_bytes && !stale.tail_bytes);
  const auto tail = directory / compat::detail::OpenSegmentName(3);
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  assert(!compat::SegmentLog::Open(directory, options, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  assert(std::filesystem::exists(overlap) && std::filesystem::exists(tail));
  log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && log->FirstIndex() == 4 && log->LastIndex() == 3);
  assert(!std::filesystem::exists(overlap) && !std::filesystem::exists(tail));
  log.reset();
  std::filesystem::remove_all(directory);
}

// Recovery must finish checking the directory and the live chain
// before acting on any candidate it found earlier in the scan.
void CheckBeforeCleanup() {
  const auto directory = TempDirectory();
  const compat::SegmentLog::Options options{.segment_bytes = 1};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, options, ec);
  const std::array records{compat::LogRecord{1, compat::EntryType::kData, "old"},
                           compat::LogRecord{2, compat::EntryType::kData, "live"},
                           compat::LogRecord{3, compat::EntryType::kData, "tail"}};
  assert(log && !ec && !log->ReplaceSuffix(0, records));
  log.reset();
  assert(!compat::SaveFirstLogIndex(directory, 2));

  const auto old = directory / compat::detail::ClosedSegmentName(1, 1);
  const auto live = directory / compat::detail::ClosedSegmentName(2, 2);
  const auto other = directory / "log_unrecognized";
  std::ofstream(other) << "foreign";
  assert(!compat::SegmentLog::Open(directory, options, ec) && ec == std::errc::illegal_byte_sequence);
  assert(std::filesystem::exists(old) && std::filesystem::remove(other));

  const auto saved = directory / "outside";
  std::filesystem::rename(old, saved);
  std::filesystem::create_symlink(live, old);
  assert(!compat::SegmentLog::Open(directory, options, ec) && ec == std::errc::illegal_byte_sequence);
  assert(std::filesystem::is_symlink(old) && std::filesystem::exists(live));
  std::filesystem::remove(old);
  std::filesystem::rename(saved, old);

  std::filesystem::resize_file(live, 1);
  assert(!compat::SegmentLog::Open(directory, options, ec) && ec == std::errc::illegal_byte_sequence);
  assert(std::filesystem::exists(old) && std::filesystem::file_size(live) == 1);
  std::filesystem::remove_all(directory);
}

// A second name for a segment lets a different store see our tail
// repair. Reject the chain before touching the tail or the old prefix.
void SharedSegment() {
  const auto directory = TempDirectory();
  FiveSegments(directory);
  const compat::SegmentLog::Options options{.segment_bytes = 1};
  assert(!compat::SaveFirstLogIndex(directory, 4));
  const auto old = directory / compat::detail::ClosedSegmentName(1, 1);
  const auto live = directory / compat::detail::ClosedSegmentName(4, 4);
  const auto tail = directory / compat::detail::OpenSegmentName(5);
  const auto alias = directory / "other-book";
  std::ofstream(tail, std::ios::app) << "torn";
  assert(std::filesystem::file_size(tail) == 29);

  std::error_code ec;
  for (const auto& segment : {tail, live, old}) {
    std::filesystem::create_hard_link(segment, alias);
    {
      std::vector<compat::detail::File> locks;
      assert(!compat::detail::LockDirectory(directory, locks));
      compat::detail::LogInventory report;
      auto error = compat::detail::InspectSegments(directory, locks.front().Get(), options.max_entry_bytes, {}, report);
      assert(error == std::errc::illegal_byte_sequence);
    }

    auto log = compat::SegmentLog::Open(directory, options, ec);
    assert(std::filesystem::file_size(tail) == 29 && std::filesystem::exists(old));
    assert(!log && ec == std::errc::illegal_byte_sequence);
    assert(std::filesystem::equivalent(segment, alias));
    assert(std::filesystem::remove(alias));
  }

  for (int pass = 0; pass < 2; ++pass) {
    auto log = compat::SegmentLog::Open(directory, options, ec);
    assert(log && !ec && log->FirstIndex() == 4 && log->LastIndex() == 5);
    assert(std::filesystem::file_size(tail) == 25 && !std::filesystem::exists(old));
    CheckBytes(*log);
  }
  std::filesystem::remove_all(directory);
}

void ResetLogAfterIncompleteRemoval() {
  const auto directory = TempDirectory();
  const auto options = compat::SegmentLog::Options{.segment_bytes = 1};
  std::error_code ec;
  auto log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec);

  const std::array records{compat::LogRecord{1, compat::EntryType::kData, "old"},
                           compat::LogRecord{2, compat::EntryType::kData, "new"}};
  assert(!log->ReplaceSuffix(0, records));
  const auto old = directory / "log_00000000000000000001_00000000000000000001";
  const auto saved = directory / "saved";
  assert(std::filesystem::copy_file(old, saved));
  assert(!log->CompactPrefix(2));
  log.reset();

  log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && log->FirstIndex() == 2 && log->LastIndex() == 2);
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  assert(log->Reset(1) == std::errc::io_error);
  assert(!log->Term(2));
  log.reset();

  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && log->FirstIndex() == 2 && log->LastIndex() == 1);
  // Give Reset a stale file outside the live index. It must scan the
  // directory again before moving the first index backwards.
  std::filesystem::rename(saved, old);
  assert(std::filesystem::exists(old));
  assert(!log->Reset(1));
  assert(!std::filesystem::exists(old));
  log.reset();

  log = compat::SegmentLog::Open(directory, options, ec);
  assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 0);
  log.reset();
  std::filesystem::remove_all(directory);
}

void SyncVoteBeforeReopen() {
  const auto directory = TempDirectory();
  const auto metadata = directory / "raft_meta";
  std::filesystem::create_directory(metadata);
  std::filesystem::create_directory(directory / "log");
  std::filesystem::create_directory(directory / "snapshot");
  assert(!compat::SaveHardState(metadata, {.term = 1, .voted_for = {}}));

  const std::string peer = "127.0.0.1:5000:0";
  const compat::FollowerOptions options{.data_directory = directory,
                                        .group_id = "g",
                                        .local_peer = peer,
                                        .snapshot_voters = {.peers = {peer}, .old_peers = {}}};
  const compat::DriverOptions timing{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};
  const auto apply = [](uint64_t, const compat::StoredLogRecord&) { return std::error_code{}; };
  std::error_code ec;
  auto driver = compat::Driver::Open(options, timing, 0, apply, ec);
  assert(driver && !ec);

  // The rename can succeed even though the directory sync fails.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", metadata.c_str(), 1) == 0);
  assert(driver->Tick(40) == std::errc::io_error);
  driver.reset();

  assert(!compat::Driver::Open(options, timing, 41, apply, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  driver = compat::Driver::Open(options, timing, 42, apply, ec);
  assert(driver && !ec);

  compat::HardState vote;
  assert(!compat::LoadHardState(metadata, vote) && vote.term == 2 && vote.voted_for == peer);
  driver.reset();
  std::filesystem::remove_all(directory);
}

// A final range can arrive in full and still fail to reach the file.
// The receiver must discard that stage before another download starts.
void FailPayloadClose() {
  using Cursor = compat::detail::SnapshotCursor;
  const auto root = TempDirectory();
  const auto source = root / "source";
  const auto target = root / "target";
  std::filesystem::create_directory(source);
  std::filesystem::create_directory(target);
  std::error_code ec;
  auto image = compat::StagedSnapshot::CaptureLocal(
      source, {.index = 2, .term = 1, .peers = {"127.0.0.1:5000:0"}},
      [](const auto& directory, auto& files) {
        std::ofstream(directory / "fees") << "7/41:7";
        files.push_back({.name = "fees", .user_meta = {}, .source = {}, .checksum = {}});
        return std::error_code{};
      },
      ec);
  assert(image && !ec && !image->Publish());
  auto reader = compat::SnapshotFiles::Open(image->Directory(), {.reader_id = 1}, ec);
  assert(reader && !ec);
  const auto fetch = [&](const auto& request, auto& reply) { return reader->GetFile(request, reply); };

  Cursor cursor(target, &image->Manifest(), 1, {.chunk_bytes = 4});
  assert(!cursor.Step(fetch) && cursor.Next() == Cursor::Phase::kOpen);
  assert(!cursor.Step(fetch) && cursor.Next() == Cursor::Phase::kRange);
  assert(!cursor.Step(fetch) && cursor.Offset() == 4);
  assert(!cursor.Step(fetch) && cursor.Next() == Cursor::Phase::kClose && cursor.Offset() == 6);
  assert(!cursor.Take());

  const auto payload = std::filesystem::directory_iterator(target)->path() / "fees";
  assert(std::filesystem::file_size(payload) == 6);
  assert(setenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE", payload.c_str(), 1) == 0);
  assert(cursor.Step(fetch) == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE") == 0);
  assert(cursor.Next() == Cursor::Phase::kFailed && !cursor.Take() && std::filesystem::is_empty(target));
  assert(cursor.Step(fetch) == std::errc::operation_not_permitted);

  auto retry = compat::StagedSnapshot::Download(target, image->Manifest(), 1, {.chunk_bytes = 4}, fetch, ec);
  assert(retry && !ec && !retry->Publish());
  reader.reset();
  std::filesystem::remove_all(root);
}

// The same EIO can leave the complete snapshot under either name.
// Only a fresh owner can decide whether to load it or replay the fee.
void UncertainSnapshotRename(bool moved, bool background) {
  const auto root = TempDirectory();
  const auto snapshots = root / "snapshot";
  for (const auto& path : {root / "raft_meta", root / "log", snapshots}) {
    std::filesystem::create_directory(path);
  }
  assert(!compat::SaveHardState(root / "raft_meta", {.term = 1, .voted_for = {}}));

  const std::string peer = "127.0.0.1:5000:0";
  const compat::FollowerOptions options{.data_directory = root,
                                        .group_id = "fees",
                                        .local_peer = peer,
                                        .snapshot_voters = {.peers = {peer}, .old_peers = {}}};
  const compat::DriverOptions timing{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};
  int total = 0;
  const auto apply = [&](uint64_t index, const compat::StoredLogRecord& record) {
    if (record.type != compat::EntryType::kData) return std::error_code{};
    assert(index == 2 && record.payload == "7");
    total += 7;
    return std::error_code{};
  };
  std::filesystem::path stage;
  const auto save = [&](const auto& directory, auto& files) {
    stage = directory;
    std::ofstream(directory / "fees") << total;
    files.push_back({.name = "fees", .user_meta = {}, .source = {}, .checksum = {}});
    return std::error_code{};
  };

  std::error_code ec;
  auto driver = compat::Driver::Open(options, timing, 0, apply, ec);
  assert(driver && !ec && !driver->Tick(40));
  quorumkit::raft::LogPosition fee;
  assert(!driver->Submit(41, 2, "7", fee) && fee.index == 2 && total == 7);
  assert(setenv("QUORUMKIT_RENAME_IO_ERROR", snapshots.c_str(), 1) == 0);
  if (moved) assert(setenv("QUORUMKIT_ERROR_AFTER_RENAME", "1", 1) == 0);
  if (background) {
    compat::SnapshotWrite write;
    assert(!driver->PrepareSnapshot(42, write) && !write.Run(save));
    assert(driver->PublishSnapshot(42, write) == std::errc::io_error);
    assert(driver->PublishSnapshot(42, write) == std::errc::invalid_argument);
  } else {
    assert(driver->SaveSnapshot(42, save) == std::errc::io_error);
  }

  assert(unsetenv("QUORUMKIT_RENAME_IO_ERROR") == 0);
  assert(unsetenv("QUORUMKIT_ERROR_AFTER_RENAME") == 0);
  assert(std::filesystem::exists(snapshots / "snapshot_00000000000000000002") == moved);
  assert(std::filesystem::exists(stage / "fees") == !moved);
  assert(driver->Tick(43));
  driver.reset();

  // No failed publication can authorize a cut. A new election commits
  // the surviving log in the run that has no published image.
  auto log = compat::SegmentLog::Open(root / "log", options.log_options, ec);
  assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 2);
  log.reset();
  unsigned restores = 0;
  const compat::Driver::StartupCallbacks startup{.prepare = {}, .load = [&](const auto& path, const auto& image) {
                                                   assert(image.index == 2 && image.term == 2 && total == 0);
                                                   assert(std::ifstream(path / "fees") >> total);
                                                   ++restores;
                                                   return std::error_code{};
                                                 }};
  for (const int now : {100, 200}) {
    total = 0;
    driver = compat::Driver::Open(options, timing, now, apply, ec, &startup);
    assert(driver && !ec && total == (moved ? 7 : 0));
    assert(!driver->Tick(now + 40) && total == 7);
    driver.reset();
  }
  assert(restores == (moved ? 2u : 0u));
  std::filesystem::remove_all(root);
}

void SyncSnapshotBeforeRecovery() {
  const auto directory = TempDirectory();
  const auto metadata = directory / "raft_meta";
  const auto log_path = directory / "log";
  const auto snapshots = directory / "snapshot";
  for (const auto& path : {metadata, log_path, snapshots}) {
    std::filesystem::create_directory(path);
  }
  assert(!compat::SaveHardState(metadata, {.term = 1, .voted_for = {}}));

  const std::string peer = "127.0.0.1:5000:0";
  std::error_code ec;
  auto checkpoint = compat::StagedSnapshot::BeginLocal(snapshots, ec);
  assert(checkpoint && !ec);
  assert(checkpoint->Publish() == std::errc::operation_not_permitted);
  assert(checkpoint->Publication() == compat::SnapshotPublication::kUnchanged);
  assert(!checkpoint->SealLocal({.index = 1, .term = 1, .peers = {peer}, .old_peers = {}, .files = {}}));

  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", snapshots.c_str(), 1) == 0);
  assert(checkpoint->Publish() == std::errc::io_error);
  assert(checkpoint->Publication() == compat::SnapshotPublication::kUncertain);
  assert(checkpoint->Publish() == std::errc::operation_not_permitted);
  checkpoint.reset();

  const compat::FollowerOptions options{.data_directory = directory,
                                        .group_id = "g",
                                        .local_peer = peer,
                                        .snapshot_voters = {.peers = {peer}, .old_peers = {}}};
  unsigned restores = 0;
  const compat::Driver::StartupCallbacks startup{.prepare = {}, .load = [&](const auto&, const auto& manifest) {
                                                   assert(manifest.index == 1 && manifest.term == 1);
                                                   ++restores;
                                                   return std::error_code{};
                                                 }};
  const auto apply = [](uint64_t, const compat::StoredLogRecord&) { return std::error_code{}; };
  assert(!compat::Driver::Open(options, {}, 0, apply, ec, &startup) && ec == std::errc::io_error && restores == 0);
  {
    auto log = compat::SegmentLog::Open(log_path, {}, ec);
    assert(log && !ec && log->FirstIndex() == 1);
  }

  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  auto driver = compat::Driver::Open(options, {}, 1, apply, ec, &startup);
  assert(driver && !ec && driver->AppliedIndex() == 1 && restores == 1);
  driver.reset();

  auto log = compat::SegmentLog::Open(log_path, {}, ec);
  assert(log && !ec && log->FirstIndex() == 2);
  log.reset();
  std::filesystem::remove_all(directory);
}

void RecoverAfterInterruptedSnapshotCut(std::size_t old_length) {
  const auto directory = TempDirectory();
  const auto metadata = directory / "raft_meta";
  const auto log_path = directory / "log";
  const auto snapshots = directory / "snapshot";
  for (const auto& path : {metadata, log_path, snapshots}) {
    std::filesystem::create_directory(path);
  }

  const std::string local = "127.0.0.1:5000:0";
  const std::string leader = "127.0.0.1:5001:0";
  const std::vector<std::string> old_voters{local, leader, "127.0.0.1:5002:0"};
  const std::vector<std::string> new_voters{local, leader, "127.0.0.1:5003:0"};
  const compat::FollowerOptions options{.data_directory = directory,
                                        .group_id = "g",
                                        .local_peer = local,
                                        .snapshot_voters = {.peers = old_voters, .old_peers = {}},
                                        .log_options = {.segment_bytes = 1}};
  std::error_code ec;
  assert(!compat::SaveHardState(metadata, {.term = 1, .voted_for = local}));
  {
    auto log = compat::SegmentLog::Open(log_path, options.log_options, ec);
    std::string config;
    assert(!compat::detail::EncodeConfiguration(old_voters, {}, 1024, config));
    std::vector<compat::LogRecord> old(old_length, {1, compat::EntryType::kData, "old"});
    old[1] = {1, compat::EntryType::kConfiguration, config};
    assert(log && !ec && !log->ReplaceSuffix(0, old));
  }

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const compat::StoredLogRecord& record) {
    assert(index == 3);
    applied.push_back(record.payload);
    return std::error_code{};
  };
  const auto load = [&](const auto& path, const auto& manifest) {
    assert(manifest.index == 2 && manifest.term == 2);
    std::ifstream file(path / "state");
    std::string value;
    assert(file >> value);
    applied.push_back(std::move(value));
    return std::error_code{};
  };

  auto driver = compat::Driver::Open(options, {}, 0, apply, ec);
  assert(driver && !ec);
  const compat::SnapshotManifest manifest{
      .index = 2, .term = 2, .peers = new_voters, .old_peers = old_voters, .files = {}};
  compat::RpcPacket request, response;
  assert(!compat::EncodeInstallSnapshot({.group_id = "g",
                                         .server_id = leader,
                                         .peer_id = local,
                                         .term = 2,
                                         .snapshot = manifest,
                                         .uri = "remote://127.0.0.1:5001/1"},
                                        request));
  std::optional<compat::SnapshotDownloadTask> task;
  assert(!driver->BeginSnapshotInstall(1, request, task, response) && task);
  auto stage = compat::StagedSnapshot::CaptureLocal(
      task->storage, manifest,
      [](const auto& path, auto& files) {
        std::ofstream file(path / "state");
        file << "checkpoint";
        file.close();
        assert(file);
        files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
        return std::error_code{};
      },
      ec);
  assert(stage && !ec);

  // The image is durable. Removing the last old segment fails after unlink.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", log_path.c_str(), 1) == 0);
  assert(driver->CompleteSnapshotInstall(2, task->id, stage.get(), load, response) == std::errc::io_error);
  assert(stage->Publication() == compat::SnapshotPublication::kPublished && response.body.empty() && applied.empty());
  assert(driver->Tick(3));
  stage.reset();
  driver.reset();
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);

  {
    auto log = compat::SegmentLog::Open(log_path, options.log_options, ec);
    assert(log && !ec && log->FirstIndex() == 1 && std::cmp_equal(log->LastIndex(), old_length - 1));
  }

  // Reopen repairs either a conflicting boundary or a log shorter than the image.
  const compat::Driver::StartupCallbacks startup{.prepare = {}, .load = load};
  driver = compat::Driver::Open(options, {}, 4, apply, ec, &startup);
  assert(driver && !ec && driver->AppliedIndex() == 2 && applied == std::vector<std::string>{"checkpoint"});
  quorumkit::raft::Status status;
  assert(!driver->GetStatus(status) && status.hard_state.term == 2 && status.last_log.index == 2 &&
         status.last_log.term == 2);
  compat::ReplicaView view;
  assert(!driver->GetView(view) && view.configuration_index == 2 && view.voters.peers == new_voters &&
         view.voters.old_peers == old_voters);

  const compat::AppendEntriesRequest append{
      .group_id = "g",
      .server_id = leader,
      .peer_id = local,
      .term = 2,
      .prev_log_term = 2,
      .prev_log_index = 2,
      .committed_index = 3,
      .entries = {{.term = 2, .type = compat::EntryType::kData, .data = "replacement", .peers = {}, .old_peers = {}}}};
  assert(!compat::EncodeAppendEntries(append, request.body, request.attachment));
  assert(!driver->Receive(5, compat::RpcMethod::kAppendEntries, request, response));
  compat::AppendEntriesResponse reply;
  assert(!compat::DecodeAppendResponse(response.body, reply) && reply.success);
  const std::vector<std::string> expected{"checkpoint", "replacement"};
  assert(applied == expected);

  driver.reset();
  std::filesystem::remove_all(directory);
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
void SyncSharedVoteBeforeReopen() {
  const auto directory = TempDirectory();
  const auto metadata = directory / "merged";
  const auto first_log = directory / "first";
  const auto second_log = directory / "second";
  for (const auto& path : {metadata, first_log, second_log}) {
    std::filesystem::create_directory(path);
  }

  const std::string peer = "127.0.0.1:5000:0";
  const auto options = [&](const std::filesystem::path& log, std::string group) {
    return compat::FollowerOptions{.group_id = group,
                                   .local_peer = peer,
                                   .snapshot_voters = {.peers = {peer}, .old_peers = {}},
                                   .storage_directories = compat::StorageDirectories{.log = log, .raft_meta = metadata},
                                   .merged_meta_key = group + "_0"};
  };
  const compat::DriverOptions timing{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};
  const auto apply = [](uint64_t, const compat::StoredLogRecord&) { return std::error_code{}; };

  std::error_code ec;
  auto first = compat::Driver::Open(options(first_log, "first"), timing, 0, apply, ec);
  assert(first && !ec);
  auto second = compat::Driver::Open(options(second_log, "second"), timing, 0, apply, ec);
  assert(second && !ec);

  // Leave the shared database open through the second replica.
  assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", metadata.c_str(), 1) == 0);
  assert(first->Tick(40) == std::errc::io_error);
  first.reset();

  assert(!compat::Driver::Open(options(first_log, "first"), timing, 41, apply, ec) && ec == std::errc::io_error);
  assert(unsetenv("QUORUMKIT_FAIL_DIRECTORY_SYNC") == 0);
  first = compat::Driver::Open(options(first_log, "first"), timing, 42, apply, ec);
  assert(first && !ec);

  quorumkit::raft::Status status;
  assert(!first->GetStatus(status) && status.hard_state.term == 1);
  assert(!second->GetStatus(status) && status.hard_state.term == 0);
  first.reset();
  second.reset();
  std::filesystem::remove_all(directory);
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::string_view(argv[1]) == "batch") {
    WriteAcrossSegments(argv[2], argv[3]);
    return 0;
  }
  if (argc == 5 && std::string(argv[1]) == "prefix") {
    StopDuringCut(argv[2], argv[3], std::string(argv[4]) == "after");
    return 1;
  }

  FailBeforeMarker();
  for (int number = 1; number <= 4; ++number) {
    CheckCut(argv[0], number, false);
    CheckCut(argv[0], number, true);
  }

  ReleaseDirectoryLock();
  SyncLogBeforeReopen();
  for (const auto* cut : {"before", "error", "after"}) {
    RecoverQueuedWrites(argv[0], cut);
  }

  CheckAppendLimits();
  for (const auto left : {0, 1, 23, 24, 25, 29}) {
    RecoverAcrossReads(left);
  }

  ReadCurrentSegment();
  RecoverAfterInterruptedSegmentCut(false);
  RecoverAfterInterruptedSegmentCut(true);
  for (auto bytes : {1u, 48u, 63u, 4096u}) VisibleBytes(bytes);
  for (unsigned survivors = 0; survivors < 8; ++survivors) {
    InterruptedPrefix(survivors);
  }
  FailMarkerClose();
  PublicationState();
  FailVoteClose();
  KeepOverlappingPrefix();
  CheckBeforeCleanup();
  SharedSegment();
  ResetLogAfterIncompleteRemoval();
  SyncVoteBeforeReopen();
  FailPayloadClose();
  for (bool background : {false, true}) {
    UncertainSnapshotRename(true, background);
    UncertainSnapshotRename(false, background);
  }
  SyncSnapshotBeforeRecovery();
  RecoverAfterInterruptedSnapshotCut(2);
  RecoverAfterInterruptedSnapshotCut(3);
#ifdef QUORUMKIT_BRAFT_MERGED_META
  SyncSharedVoteBeforeReopen();
#endif
}
