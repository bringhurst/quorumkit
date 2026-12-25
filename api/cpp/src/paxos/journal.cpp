#include "quorumkit/paxos/journal.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

#include "../storage/file.hpp"
#include "adler32.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {
namespace {

// Which files can a crash leave behind? Suppose current names base.0
// and the first 102 bytes of segment.0. Ignore any later bytes, next,
// base.1 and segment.1. Only a rename can change that answer.
using storage::File;
constexpr size_t kBaseLimit = kMaxGenerationBytes + kMaxFamilyOverhead;
constexpr std::string_view kVersion = "PaxosHead1";
constexpr size_t kHeadSize = 4 + kVersion.size() + 1 + 3 * 8 + 4 + 3 * 8;
constexpr int kFlags = O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
constexpr const char* kBase[] = {"base.0", "base.1"};
constexpr const char* kSegment[] = {"segment.0", "segment.1"};

void CheckUpdate(const Journal::Cursor* current, const Journal::Update& update) {
  if (update.data.empty() || (update.StartsBase() && update.data.size() > kBaseLimit)) {
    throw std::invalid_argument("Invalid Paxos journal record size");
  }

  Journal::Cursor expected{1, 1, 0};
  const auto size = update.StartsBase() ? 0 : update.data.size();
  if (current && !quorumkit_paxos_plan_save(*current, size, &expected)) {
    throw std::invalid_argument("Invalid Paxos journal update");
  }

  const auto& next = update.next;
  if (next.base != expected.base || next.sequence != expected.sequence || next.bytes != expected.bytes) {
    throw std::invalid_argument("Unexpected Paxos journal position");
  }
}

struct Head {
  Journal::Cursor cursor;
  uint8_t side;
  size_t base_size;
  uint32_t base_sum;
  uint32_t segment_sum;
};

std::string Encode(const Head& head) {
  bytes::Writer out;
  out.Bytes(kVersion);
  out.Byte(head.side);
  out.Long(head.cursor.base);
  out.Long(head.cursor.sequence);
  out.Long(head.cursor.bytes);
  out.Count(head.base_size);
  out.Long(head.base_sum);
  out.Long(head.segment_sum);
  out.Long(bytes::Adler32(out.data));
  return std::move(out.data);
}

Head Decode(std::string_view record) {
  bytes::Reader in{record};
  if (record.size() != kHeadSize || in.Bytes(kVersion.size()) != kVersion) {
    throw std::runtime_error("Unknown Paxos journal format");
  }

  const auto side = in.Byte();
  const Journal::Cursor cursor{in.Number(), in.Number(), in.Number()};
  const size_t size = in.Number(4);
  const auto base = in.Number();
  const auto segment = in.Number();

  if (in.Number() != bytes::Adler32(record.substr(0, kHeadSize - 8)) || side > 1 || !size || size > kBaseLimit ||
      base > UINT32_MAX || segment > UINT32_MAX || !quorumkit_paxos_cursor_valid(cursor)) {
    throw std::runtime_error("Damaged Paxos publication");
  }

  return {cursor, side, size, static_cast<uint32_t>(base), static_cast<uint32_t>(segment)};
}

void Check(std::error_code error, const char* action) {
  if (error) {
    throw std::system_error(error, action);
  }
}

// Never bootstrap from the remains of an earlier publication. Open a
// separate directory stream so a second check starts at the first name.
bool Empty(int directory) {
  const int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    throw std::system_error(storage::SysError(), "Open Paxos directory");
  }

  DIR* stream = fdopendir(fd);
  if (!stream) {
    const auto error = storage::SysError();
    close(fd);
    throw std::system_error(error, "Read Paxos directory");
  }

  const auto close_stream = [](DIR* dir) { closedir(dir); };
  std::unique_ptr<DIR, decltype(close_stream)> entries(stream, close_stream);

  for (;;) {
    errno = 0;
    const auto* entry = readdir(entries.get());
    if (!entry) {
      Check(storage::SysError(), "List Paxos directory");
      return true;
    }

    const std::string_view name(entry->d_name);
    if (name != "." && name != "..") {
      return false;
    }
  }
}

uint64_t Size(int fd) {
  struct stat info{};
  if (fstat(fd, &info) < 0) {
    throw std::system_error(storage::SysError(), "Check Paxos journal file");
  }

  if (!S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size < 0) {
    throw std::runtime_error("Expected a private Paxos journal file");
  }
  return info.st_size;
}

std::string Read(int directory, const char* name, size_t bytes, bool allow_tail = false) {
  File file(openat(directory, name, O_RDONLY | kFlags));
  if (file.Get() < 0) {
    throw std::system_error(storage::SysError(), name);
  }

  const auto size = Size(file.Get());
  if (size < bytes || (!allow_tail && size != bytes)) {
    throw std::runtime_error("Wrong Paxos journal file size");
  }

  std::string data(bytes, '\0');
  Check(storage::ReadAt(file.Get(), 0, data), name);
  return data;
}

void Remove(int directory, const char* name) {
  if (unlinkat(directory, name, 0) < 0 && errno != ENOENT) {
    throw std::system_error(storage::SysError(), name);
  }
}

void Write(int directory, const char* name, std::string_view data) {
  // A crash can leave a file on the inactive side. Start with a fresh
  // inode so a second name cannot redirect the write to the live side.
  Remove(directory, name);
  File file(openat(directory, name, O_WRONLY | kFlags | O_CREAT | O_EXCL, 0600));
  if (file.Get() < 0) {
    throw std::system_error(storage::SysError(), name);
  }

  Check(storage::WriteAll(file.Get(), data), name);
  Check(storage::SyncFile(file.Get()), name);
}

void Append(int directory, const Head& current, std::string_view batch) {
  File file(openat(directory, kSegment[current.side], O_WRONLY | kFlags));
  if (file.Get() < 0) {
    throw std::system_error(storage::SysError(), "Open Paxos segment");
  }

  const auto size = Size(file.Get());
  const auto end = current.cursor.bytes;
  if (size < end) {
    throw std::runtime_error("Missing published Paxos bytes");
  }
  if (size > end && ftruncate(file.Get(), end) < 0) {
    throw std::system_error(storage::SysError(), "Discard unpublished Paxos tail");
  }

  Check(storage::WriteAt(file.Get(), end, batch), "Append Paxos batch");
  Check(storage::SyncFile(file.Get()), "Sync Paxos batch");
}

}  // namespace

void MemoryJournal::Save(Update update) {
  CheckUpdate(saved_ ? &saved_->cursor : nullptr, update);
  if (update.StartsBase()) {
    saved_ = Contents{update.next, std::move(update.data), {}};
    return;
  }

  saved_->segment.append(update.data);
  saved_->cursor = update.next;
}

class DirectoryJournal::State {
 public:
  explicit State(const std::filesystem::path& path) : directory_(open(path.c_str(), O_RDONLY | O_DIRECTORY | kFlags)) {
    if (directory_.Get() < 0 || directory_.Lock(LOCK_EX | LOCK_NB) < 0) {
      throw std::system_error(storage::SysError(), "Lock Paxos directory");
    }
  }

  std::optional<Contents> Load() {
    const int dir = Directory();
    ready_ = false;

    // A process can die after rename. Make that choice durable before
    // using either side or reusing any name on the other side.
    Check(storage::SyncDirectory(dir), "Sync Paxos directory on open");
    if (Empty(dir)) {
      current_.reset();
      ready_ = true;
      return std::nullopt;
    }

    const auto head = Decode(Read(dir, "current", kHeadSize));
    auto base = Read(dir, kBase[head.side], head.base_size);
    auto segment = Read(dir, kSegment[head.side], head.cursor.bytes, true);
    if (head.base_sum != bytes::Adler32(base) || head.segment_sum != bytes::Adler32(segment)) {
      throw std::runtime_error("Damaged Paxos base or segment");
    }

    current_ = head;
    ready_ = true;
    return Contents{head.cursor, std::move(base), std::move(segment)};
  }

  void Save(const Update& update) {
    const int dir = Directory();
    if (!ready_) {
      throw std::logic_error("Load the Paxos journal before saving");
    }
    CheckUpdate(current_ ? &current_->cursor : nullptr, update);
    ready_ = false;

    Head next{};
    if (update.StartsBase()) {
      const uint8_t side = current_ ? 1 - current_->side : 0;
      Write(dir, kBase[side], update.data);
      Write(dir, kSegment[side], {});
      Check(storage::SyncDirectory(dir), "Sync new Paxos files");
      next = {update.next, side, update.data.size(), bytes::Adler32(update.data), bytes::Adler32({})};
    } else {
      Append(dir, *current_, update.data);
      next = *current_;
      next.cursor = update.next;
      next.segment_sum = bytes::Adler32(update.data, next.segment_sum);
    }

    Write(dir, "next", Encode(next));
    if (renameat(dir, "next", dir, "current") < 0) {
      throw std::system_error(storage::SysError(), "Publish Paxos journal");
    }
    Check(storage::SyncDirectory(dir), "Sync Paxos publication");

    if (current_ && next.side != current_->side) {
      Remove(dir, kBase[current_->side]);
      Remove(dir, kSegment[current_->side]);
    }
    current_ = next;
    ready_ = true;
  }

 private:
  int Directory() const {
    if (getpid() != owner_) {
      throw std::logic_error("Paxos directory belongs to another process");
    }
    return directory_.Get();
  }

  const pid_t owner_ = getpid();
  File directory_;
  std::optional<Head> current_;
  bool ready_ = false;
};

DirectoryJournal::DirectoryJournal(const std::filesystem::path& directory)
    : state_(std::make_unique<State>(directory)) {}

DirectoryJournal::~DirectoryJournal() = default;

std::optional<Journal::Contents> DirectoryJournal::Load() { return state_->Load(); }
void DirectoryJournal::Save(Update update) { state_->Save(update); }

}  // namespace quorumkit::paxos
