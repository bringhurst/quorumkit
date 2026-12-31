// A stopped after publishing a snapshot. Which log files can recovery
// remove? Read the files under shared locks. Never open a writer here.
#include <fcntl.h>
#include <sys/file.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>

#include "bytes.hpp"
#include "hard_state_codec.hpp"
#include "image.hpp"
#include "quorumkit/braft/log_metadata.hpp"
#include "segment_records.hpp"
#include "segment_storage.hpp"
#include "storage/file.hpp"
#include "storage/proto_file.hpp"
#include "validate_raft.hpp"

namespace {

namespace fs = std::filesystem;
namespace files = quorumkit::braft::detail;
namespace peer = quorumkit::raft::peer;
using quorumkit::raft::LogPosition;

enum class Status { kValid, kInvalid, kIncomplete, kUnavailable };

struct Problem {
  Status status;
  const char* reason;
};

void Check(std::error_code error, const char* reason) {
  if (!error) return;
  if (error == std::errc::no_such_file_or_directory) {
    throw Problem{Status::kIncomplete, reason};
  }
  if (error == std::errc::illegal_byte_sequence || error == std::errc::invalid_argument ||
      error == std::errc::message_size || error == std::errc::not_a_directory ||
      error == std::errc::too_many_symbolic_link_levels) {
    throw Problem{Status::kInvalid, reason};
  }
  throw Problem{Status::kUnavailable, reason};
}

files::File Shared(const fs::path& path) {
  files::File directory(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if (directory.Get() < 0) Check(files::SysError(), "directory");
  if (directory.Lock(LOCK_SH | LOCK_NB) != 0) Check(files::SysError(), "busy");
  return directory;
}

std::optional<std::string> Read(const fs::path& root, const char* name, size_t limit) {
  std::optional<std::string> bytes;
  Check(files::ReadProtoFile(root, name, limit, bytes), name);
  return bytes;
}

bool Retired(const fs::path& root, std::string_view group, std::string_view voter) {
  const auto active = Read(root, "identity.v1", peer::kIdentity);
  const auto retired = Read(root, "retired.v1", peer::kIdentity);
  if (!active && !retired) throw Problem{Status::kIncomplete, "identity"};
  if (active && retired) throw Problem{Status::kInvalid, "conflicting-identities"};

  peer::Reader identity(active ? *active : *retired);
  if (identity.Name() != group || identity.Name() != voter) {
    throw Problem{Status::kInvalid, "identity-mismatch"};
  }
  (void)identity.Peers();
  identity.End();
  return retired.has_value();
}

struct Inspection {
  bool retired = false;
  uint64_t term = 0;
  LogPosition cut{};
  size_t state_bytes = 0;
  files::LogInventory log;
};

void Report(const Inspection& result);
const char* Plan(const Inspection& result);

void Verify(const fs::path& checker, const peer::ImageView& image) {
  using quorumkit::tools::Validation;
  if (!checker.is_absolute()) throw Problem{Status::kUnavailable, "checker-path"};
  if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) throw Problem{Status::kUnavailable, "checker-pipe"};

  const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(5);
  switch (quorumkit::tools::ValidateRaft(checker, image, end)) {
    case Validation::kAccepted:
      return;
    case Validation::kRejected:
      throw Problem{Status::kInvalid, "application-rejected"};
    case Validation::kIncomplete:
      throw Problem{Status::kIncomplete, "application-evidence"};
    case Validation::kUnavailable:
      throw Problem{Status::kUnavailable, "checker"};
  }
}

void Inspect(const fs::path& path, std::string_view group, std::string_view voter, std::string_view format,
             const std::optional<fs::path>& checker) {
  if (!peer::ValidName(group) || !peer::ValidName(voter) || !peer::ValidName(format)) {
    throw Problem{Status::kInvalid, "name"};
  }

  // The live owner takes the root exclusively, including across a
  // driver restart. The caller must also keep the stopped store in place.
  const auto root = path / "quorumkit";
  const auto owner = Shared(root);
  const auto metadata = Shared(root / "raft_meta");
  const auto log = Shared(root / "log");
  const auto snapshots = Shared(root / "snapshot");
  Inspection result;
  result.retired = Retired(root, group, voter);

  Check(files::CheckFlatMetadata(root / "raft_meta"), "vote-format");
  std::optional<quorumkit::braft::HardState> vote;
  Check(files::ReadHardStateFile(root / "raft_meta", vote), "vote");
  if (!vote) throw Problem{Status::kIncomplete, "vote"};
  result.term = static_cast<uint64_t>(vote->term);

  // The view borrows the record. Keep both and all four shared locks
  // through the application check. A child gets no voter descriptor.
  const auto record = Read(root, "image", peer::kImage);
  std::optional<peer::ImageView> image;
  if (record) {
    image = peer::ReadImage(*record);
    if (image->group != group) throw Problem{Status::kInvalid, "snapshot-group"};
    if (image->format != format) throw Problem{Status::kInvalid, "snapshot-format"};
    result.cut = image->snapshot.position;
    result.state_bytes = image->state.size();
  }

  std::optional<int64_t> first;
  Check(quorumkit::braft::LoadFirstLogIndex(root / "log", first), "first-index");
  if (!first) throw Problem{Status::kIncomplete, "first-index"};
  const auto limit = quorumkit::braft::SegmentLog::Options{}.max_entry_bytes;
  Check(files::InspectSegments(root / "log", log.Get(), limit, result.cut.index, result.log), "segments");
  Report(result);
  const auto action = Plan(result);

  if (checker) {
    if (!image) throw Problem{Status::kIncomplete, "missing-snapshot"};
    Verify(*checker, *image);
    std::cout << "last_receipt=unknown application=accepted\n";
  } else {
    std::cout << "last_receipt=unknown application=unchecked\n";
  }
  std::cout << "status=valid next=" << action << '\n';
}

void Report(const Inspection& result) {
  const auto& log = result.log;
  std::cout << "protocol=native-raft store=files identity=" << (result.retired ? "retired" : "active")
            << " term=" << result.term << '\n'
            << "snapshot_term=" << result.cut.term << " snapshot_index=" << result.cut.index
            << " state_bytes=" << result.state_bytes << " format=" << (result.cut.index ? "match" : "unknown") << '\n'
            << "first=" << log.first << " last=" << log.last << " live_bytes=" << log.live_bytes
            << " overlap_bytes=" << log.overlap_bytes << " tail_bytes=" << log.tail_bytes << '\n'
            << "obsolete_files=" << log.obsolete_files << " obsolete_bytes=" << log.obsolete_bytes
            << " allocated_bytes=" << log.allocated_bytes << '\n';
}

// These checks describe the disk evidence. Only the application can
// validate the state and only a live quorum can confirm later commits.
const char* Plan(const Inspection& result) {
  const auto& log = result.log;
  const auto cut = result.cut;
  if (cut.term > result.term || log.last_term.value_or(0) > result.term) {
    throw Problem{Status::kInvalid, "term-exceeds-vote"};
  }
  if (log.first > cut.index + 1) {
    throw Problem{Status::kIncomplete, "missing-prefix"};
  }
  if (log.first == cut.index + 1 && log.first_term && *log.first_term < cut.term) {
    throw Problem{Status::kInvalid, "term-regression"};
  }
  if (log.tail_bytes) throw Problem{Status::kIncomplete, "short-open-tail"};
  if (result.retired) return "leave-retired";
  if (!cut.index) return "reopen-full-log";
  if (log.last < cut.index) return "validate-before-advancing-base";
  if (log.first <= cut.index) {
    if (!log.cut_term) throw Problem{Status::kIncomplete, "missing-cut-term"};
    if (*log.cut_term != cut.term) return "validate-before-discarding-suffix";
    return "validate-before-trimming-prefix";
  }
  return "validate-and-reopen";
}

}  // namespace

int main(int argc, char** argv) {
  const bool verify = argc == 7 && std::string_view(argv[5]) == "verify";
  if (argc != 5 && !verify) {
    std::cerr << "Usage: quorumkit-inspect-raft DIRECTORY GROUP VOTER SNAPSHOT_FORMAT [verify CHECK]\n";
    return static_cast<int>(Status::kUnavailable);
  }

  try {
    std::optional<fs::path> checker;
    if (verify) checker.emplace(argv[6]);
    Inspect(argv[1], argv[2], argv[3], argv[4], checker);
    return std::cout.flush() ? 0 : static_cast<int>(Status::kUnavailable);
  } catch (const Problem& problem) {
    const char* status = problem.status == Status::kInvalid      ? "invalid"
                         : problem.status == Status::kIncomplete ? "incomplete"
                                                                 : "unavailable";
    std::cout << "status=" << status << " reason=" << problem.reason << " next=preserve-store\n";
    return static_cast<int>(problem.status);
  } catch (const peer::InvalidPacket&) {
    std::cout << "status=invalid reason=record next=preserve-store\n";
    return static_cast<int>(Status::kInvalid);
  } catch (const std::exception&) {
    std::cout << "status=unavailable reason=inspection next=preserve-store\n";
    return static_cast<int>(Status::kUnavailable);
  }
}
