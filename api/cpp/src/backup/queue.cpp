#include "queue.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <stdexcept>

#include "protection.hpp"
#include "proto_file.hpp"
#include "spool.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;
namespace files = braft::detail;
namespace peer = raft::peer;

constexpr int kDirectory = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY;
constexpr uint64_t kMaxMarker = 4096;

void Check(std::error_code error) {
  if (error) throw std::system_error(error);
}

void Validate(const Source& source) {
  // Only the opaque job ID enters a path. Keep the group and instance
  // in the checked record, including when a new group reuses a name.
  ValidateKey({source.instance, source.job, {}}, 0);
  if (!peer::ValidName(source.group) || !peer::ValidName(source.format)) {
    throw std::invalid_argument("Invalid backup source or job name");
  }
}

storage::File Lease(const fs::path& path, const Source& source, int mode) {
  Validate(source);
  return detail::LockPrivate(path, mode);
}

void Charge(uint64_t& available, uint64_t amount) {
  if (available < amount) throw InsufficientSpace(amount, available);
  available -= amount;
}

}  // namespace

storage::File detail::LockPrivate(const fs::path& path, int mode) {
  storage::File directory(open(path.c_str(), kDirectory));
  if (directory.Get() < 0 || directory.Lock(mode | LOCK_NB) < 0) {
    throw std::system_error(storage::SysError());
  }

  struct stat info{};
  if (fstat(directory.Get(), &info) < 0) throw std::system_error(storage::SysError());
  if (info.st_uid != geteuid() || (info.st_mode & 0077)) {
    throw std::invalid_argument("Use a private backup directory");
  }
  return directory;
}

void detail::ReserveSpace(const fs::path& spool, const storage::File& lease, Budget budget, uint64_t bytes,
                          uint64_t blocks) {
  if (!budget.queue_bytes || !budget.reserve_bytes) {
    throw std::invalid_argument("Set the queue limit and volume reserve in bytes");
  }

  // Charge incomplete jobs too. No writer can add another job while
  // this reservation holds the queue lock. Never follow a link or count
  // an expected deletion as free space.
  for (const auto& entry : fs::recursive_directory_iterator(spool)) {
    struct stat info{};
    if (lstat(entry.path().c_str(), &info) < 0) throw std::system_error(storage::SysError());
    if (!(S_ISDIR(info.st_mode) || (S_ISREG(info.st_mode) && info.st_nlink == 1)) || info.st_size < 0 ||
        info.st_blocks < 0 || static_cast<uint64_t>(info.st_blocks) > UINT64_MAX / 512) {
      throw std::runtime_error("Unexpected backup queue entry");
    }
    const auto allocated = static_cast<uint64_t>(info.st_blocks) * 512;
    Charge(budget.queue_bytes, std::max(allocated, static_cast<uint64_t>(info.st_size)));
  }

  struct statvfs volume{};
  if (fstatvfs(lease.Get(), &volume) < 0) throw std::system_error(storage::SysError());
  if (!volume.f_frsize || volume.f_frsize > 1024 * 1024) {
    throw std::runtime_error("Unknown backup queue block size");
  }

  // Allow for allocation rounding and directory growth. The host
  // reserves extra space for other writers and filesystem maintenance.
  const auto block = std::max<uint64_t>(4096, volume.f_frsize);
  if (blocks > (UINT64_MAX - bytes) / block) throw std::length_error("Backup reservation too large");
  const auto maximum = bytes + blocks * block;
  Charge(budget.queue_bytes, maximum);

  if (volume.f_bavail > UINT64_MAX / volume.f_frsize) {
    throw std::runtime_error("Unknown free space on backup volume");
  }
  uint64_t free = static_cast<uint64_t>(volume.f_bavail) * volume.f_frsize;
  Charge(free, budget.reserve_bytes);
  Charge(free, maximum);
}

namespace {

// This local marker catches damage to a detached job. A remote receipt
// needs its own authentication and an independent operator inventory.
std::string Marker(const Source& source, const peer::Generation& image) {
  const auto& bytes = *image.record;
  const auto digest = Hash(bytes);

  peer::Writer marker;
  marker.data = "QKBJ";
  marker.Byte(1);
  marker.Bytes(source.instance);
  marker.Bytes(source.job);
  marker.Bytes(image.view.group);
  marker.Bytes(image.view.format);
  marker.Position(image.view.snapshot.position);
  marker.Long(bytes.size());
  marker.data.append(reinterpret_cast<const char*>(digest.data()), digest.size());
  if (marker.data.size() > kMaxMarker) throw std::length_error("Backup marker too large");
  return std::move(marker.data);
}

void CheckSource(const Source& source, const peer::ImageView& view) {
  if (view.group != source.group || view.format != source.format || view.snapshot.position.index < source.minimum) {
    throw std::runtime_error("Backup does not cover the requested source and cut");
  }
}

}  // namespace

std::optional<std::string> detail::ReadPrivate(const fs::path& directory, const char* name, size_t limit) {
  struct stat info{};
  if (lstat((directory / name).c_str(), &info) < 0) {
    if (errno == ENOENT) return std::nullopt;
    throw std::system_error(storage::SysError());
  }
  if (!S_ISREG(info.st_mode) || info.st_nlink != 1) {
    throw std::runtime_error("Expected a private backup file");
  }

  std::optional<std::string> bytes;
  Check(files::ReadProtoFile(directory, name, limit, bytes));
  return bytes;
}

namespace {

peer::Generation ReadCopy(std::string bytes, const Source& expected, std::string_view marker) {
  auto record = std::make_shared<const std::string>(std::move(bytes));
  peer::Generation image{record, peer::ReadImage(*record)};
  CheckSource(expected, image.view);
  if (marker != Marker(expected, image)) throw std::runtime_error("Backup marker does not match the image");
  return image;
}

}  // namespace

storage::File detail::ReserveRecord(const fs::path& spool, const Source& source, Budget budget, size_t maximum) {
  auto lease = Lease(spool, source, LOCK_EX);
  if (fs::symlink_status(spool / source.job).type() != fs::file_type::not_found) {
    throw std::system_error(std::make_error_code(std::errc::file_exists));
  }

  // Two length prefixes, two rounded files, job and parent directories.
  if (maximum > UINT64_MAX - kMaxMarker - 8) throw std::length_error("Backup record too large");
  ReserveSpace(spool, lease, budget, maximum + kMaxMarker + 8, 4);
  return lease;
}

void detail::WriteRecord(const fs::path& spool, const Source& source, const storage::File& lease,
                         std::string_view record) {
  if (mkdirat(lease.Get(), source.job.c_str(), 0700) < 0) throw std::system_error(storage::SysError());
  Check(storage::SyncDirectory(lease.Get()));
  Check(files::WriteProtoFile(spool / source.job, "image", record).error);
}

storage::File detail::StartStream(const storage::File& lease, const Source& source) {
  if (mkdirat(lease.Get(), source.job.c_str(), 0700) < 0) throw std::system_error(storage::SysError());
  Check(storage::SyncDirectory(lease.Get()));
  storage::File job(openat(lease.Get(), source.job.c_str(), kDirectory));
  if (job.Get() < 0) throw std::system_error(storage::SysError());
  storage::File file(openat(job.Get(), "stream", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (file.Get() < 0) throw std::system_error(storage::SysError());
  return file;
}

detail::OpenStream detail::ReadStream(const storage::File& lease, const Source& source) {
  storage::File job(openat(lease.Get(), source.job.c_str(), kDirectory));
  if (job.Get() < 0) throw std::system_error(storage::SysError());
  storage::File file(openat(job.Get(), "stream", O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
  if (file.Get() < 0) throw std::system_error(storage::SysError());
  struct stat info{};
  if (fstat(file.Get(), &info) < 0) throw std::system_error(storage::SysError());
  if (!S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size <= 0) {
    throw std::runtime_error("Expected a private archive stream");
  }

  // Reopen the closed payload before publishing its marker. A second
  // open after a crash also syncs the marker and its parent.
  Check(storage::SyncDirectory(job.Get()));
  Check(storage::SyncDirectory(lease.Get()));
  return {std::move(file), static_cast<uint64_t>(info.st_size), {}};
}

detail::OpenStream detail::ReadyStream(const fs::path& spool, const Source& source) {
  const auto lease = Lease(spool, source, LOCK_SH);
  auto stream = ReadStream(lease, source);
  auto marker = ReadPrivate(spool / source.job, "ready", kMaxMarker);
  if (!marker) throw std::runtime_error("Missing archive stream marker");
  stream.marker = std::move(*marker);
  return stream;
}

std::string detail::ReadRecord(const fs::path& directory, size_t maximum) {
  auto bytes = ReadPrivate(directory, "image", maximum);
  if (!bytes) throw std::runtime_error("Missing backup image");
  return std::move(*bytes);
}

void detail::PublishMarker(const fs::path& directory, std::string_view marker) {
  if (marker.empty() || marker.size() > kMaxMarker) throw std::length_error("Invalid ready marker");
  Check(files::WriteProtoFile(directory, "ready", marker).error);
}

Copy::Copy(fs::path spool, Source source, Budget budget)
    : spool_(std::move(spool)),
      source_(std::move(source)),
      lease_(detail::ReserveRecord(spool_, source_, budget, peer::kImage)) {}

storage::File ReserveParts(const fs::path& spool, const Source& source, Budget budget, uint64_t bytes,
                           uint64_t objects) {
  auto lease = Lease(spool, source, LOCK_EX);
  // The private tree has five levels: outbox, version, instance, job,
  // parts. Allow for a temporary file and growth of the spool directory.
  if (objects > UINT64_MAX - 7) throw std::length_error("Too many backup objects");
  detail::ReserveSpace(spool, lease, budget, bytes, objects + 7);
  return lease;
}

bool Copy::Pin(peer::Endpoint& voter) {
  if (phase_ != Phase::kReserved) throw std::logic_error("Backup already selected");

  auto lease = std::move(lease_);
  phase_ = Phase::kFailed;
  if (voter.config().group_id != source_.group || voter.Format() != source_.format) {
    throw std::invalid_argument("Wrong backup group or snapshot format");
  }
  auto image = voter.PinSnapshot(source_.minimum);
  if (!image) {
    phase_ = Phase::kNotReady;
    return false;
  }

  CheckSource(source_, image->view);
  image_ = std::move(image);
  lease_ = std::move(lease);
  phase_ = Phase::kPinned;
  return true;
}

void Copy::Step() {
  const auto directory = spool_ / source_.job;
  if (phase_ == Phase::kPinned) {
    // Take both resources before I/O. A failed write releases the reader
    // and the reservation even if the caller keeps this job for its status.
    phase_ = Phase::kFailed;
    auto lease = std::move(lease_);
    auto image = std::exchange(image_, std::nullopt).value();
    ready_ = Marker(source_, image);
    detail::WriteRecord(spool_, source_, lease, *image.record);
    lease_ = std::move(lease);
    phase_ = Phase::kCopied;
    return;
  }
  if (phase_ != Phase::kCopied) throw std::logic_error("No private backup to publish");

  // Read the private image back before making it discoverable. The
  // voter and its original generation can already be gone.
  phase_ = Phase::kFailed;
  auto lease = std::move(lease_);
  (void)ReadCopy(detail::ReadRecord(directory, peer::kImage), source_, ready_);
  detail::PublishMarker(directory, ready_);
  phase_ = Phase::kReady;
}

std::optional<detail::Detached> detail::OpenRecord(const fs::path& spool, const Source& expected, size_t maximum) {
  const auto lease = Lease(spool, expected, LOCK_SH);
  const auto directory = spool / expected.job;
  storage::File job(openat(lease.Get(), expected.job.c_str(), kDirectory));
  if (job.Get() < 0) {
    if (errno == ENOENT) return std::nullopt;
    throw std::system_error(storage::SysError());
  }

  auto marker = ReadPrivate(directory, "ready", kMaxMarker);
  if (!marker) return std::nullopt;
  auto record = ReadRecord(directory, maximum);

  // The writer could have died between renaming ready and syncing the
  // directory. Confirm both names before returning a durable local copy.
  Check(storage::SyncDirectory(job.Get()));
  Check(storage::SyncDirectory(lease.Get()));
  return Detached{std::move(record), std::move(*marker)};
}

std::optional<peer::Generation> OpenReady(const fs::path& spool, const Source& expected) {
  auto pair = detail::OpenRecord(spool, expected, peer::kImage);
  if (!pair) return std::nullopt;
  return ReadCopy(std::move(pair->record), expected, pair->marker);
}

}  // namespace quorumkit::backup
