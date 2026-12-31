// Which bytes may the maintenance owner unlink? Recompute the preview
// on the locked inventory. Save the selected receipt before withdrawing
// discovery. Only the receipt's private part numbers can follow.
#include "removal.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include "proto_file.hpp"
#include "publish.hpp"
#include "record.hpp"
#include "spool.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;
using raft::peer::CheckDriver;
using storage::File;

File Child(int directory, const char* name) {
  File child(openat(directory, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  if (child.Get() < 0) throw std::system_error(storage::SysError());
  return child;
}

File Job(const File& site, const Source& source) {
  ValidateKey({source.instance, source.job, {}}, 0);
  const auto version = Child(site.Get(), "v1");
  const auto instance = Child(version.Get(), source.instance.c_str());
  return Child(instance.Get(), source.job.c_str());
}

bool Present(const File& directory, const char* name, bool folder = false) {
  struct stat info{};
  if (fstatat(directory.Get(), name, &info, AT_SYMLINK_NOFOLLOW) < 0) {
    if (errno == ENOENT) return false;
    throw std::system_error(storage::SysError());
  }
  if (folder ? !S_ISDIR(info.st_mode) : (!S_ISREG(info.st_mode) || info.st_nlink != 1)) {
    throw std::runtime_error("Unexpected archive entry");
  }
  return true;
}

uint64_t Length(const File& file) {
  struct stat info{};
  if (file.Get() < 0 || fstat(file.Get(), &info) < 0) throw std::system_error(storage::SysError());
  if (!S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size < 0) {
    throw std::runtime_error("Unexpected archive object");
  }
  return static_cast<uint64_t>(info.st_size);
}

// The deletion identity has no recovery key. Check the exact protected
// manifest against the operator receipt. Stop on a missing or short part
// of the latest copy. Full application verification belongs to recovery.
void CheckManifest(const File& job, const Plan& plan) {
  constexpr int read = O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
  const File file(openat(job.Get(), "manifest", read));
  const auto length = Length(file);
  ValidateKey({plan.source.instance, plan.source.job, {}}, length);
  std::string bytes(length, '\0');
  CheckDriver(storage::ReadAt(file.Get(), 0, bytes));
  if (Hash(bytes) != plan.manifest) throw std::runtime_error("Wrong manifest at the selected site");
}

void CheckLatest(const File& site, const Plan& latest, Deadline deadline) {
  const auto job = Job(site, latest.source);
  if (Present(job, "retired", true)) throw std::runtime_error("Latest archive retired");
  CheckManifest(job, latest);
  const auto parts = Child(job.Get(), "parts");
  const auto count = detail::PartCount(latest);
  for (uint32_t part = 0; part < count; ++part) {
    deadline.Check();
    const File file(openat(parts.Get(), std::to_string(part).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    if (Length(file) != detail::ProtectedBytes(latest, part)) throw std::runtime_error("Damaged latest archive");
  }
}

std::string Record(const Consent& consent, const fs::path& site, const File& job, uint32_t count) {
  struct stat id{};
  if (fstat(job.Get(), &id) < 0) throw std::system_error(storage::SysError());
  bytes::Writer out;
  out.data = "QKXD\x01";
  out.Bytes(consent.approval);
  out.Bytes(fs::canonical(site).native());
  out.Long(id.st_dev);
  out.Long(id.st_ino);
  out.Bytes(detail::EncodeReceipt(consent.selected));
  out.Count(count);
  detail::WriteDigest(out, consent.review);
  if (out.data.size() > 16384) throw std::length_error("Archive removal record too large");
  return std::move(out.data);
}

void Drop(const File& directory, const char* name) {
  if (Present(directory, name) && unlinkat(directory.Get(), name, 0)) throw std::system_error(storage::SysError());
  // A crash could have removed the name before the directory sync.
  CheckDriver(storage::SyncDirectory(directory.Get()));
}

}  // namespace

Removal::Removal(const Inventory& inventory, const fs::path& site, const Retention& policy, const Consent& consent,
                 Deadline deadline)
    : inventory_(detail::LockPrivate(inventory.path, LOCK_EX)),
      site_(detail::LockPrivate(site, LOCK_EX)),
      job_(Job(site_, consent.selected.plan.source)),
      plan_(consent.selected.plan),
      process_(getpid()),
      count_(detail::PartCount(plan_)) {
  deadline.Check();
  const auto& source = plan_.source;
  if (inventory.destination != consent.selected.destination || !inventory.Matches(plan_) ||
      !raft::peer::ValidName(consent.approval)) {
    throw std::invalid_argument("Wrong maintenance approval");
  }

  const auto decision = Record(consent, site, job_, count_);
  const auto intent = "expire-" + source.job;
  const auto saved = detail::ReadPrivate(inventory.path, intent.c_str(), 16384);
  if (saved && *saved != decision) throw std::runtime_error("Conflicting removal intent");
  auto entries = inventory.LockedList(source.group, inventory_);
  const auto retired = detail::ReadPrivate(inventory.path, ("expired-" + source.job).c_str(), 4096);
  if (retired) {
    // Put the retired receipt back in its exact review position. A new
    // hold or a changed inventory must also stop a resumed deletion.
    if (!saved || *retired != detail::EncodeReceipt(consent.selected)) throw std::runtime_error("Wrong retired job");
    const auto at = std::lower_bound(entries.begin(), entries.end(), consent.selected, detail::Newer);
    entries.insert(at, consent.selected);
  }
  const auto current = detail::Select(inventory, source.group, policy, std::move(entries));
  const auto entry = std::ranges::find_if(
      current.entries, [&](const Selection& row) { return row.receipt.plan.source.job == source.job; });
  if (current.review != consent.review || entry == current.entries.end() || !entry->Candidate() ||
      detail::EncodeReceipt(entry->receipt) != detail::EncodeReceipt(consent.selected)) {
    throw std::runtime_error("Review changed or recovery point protected");
  }

  CheckLatest(site_, current.entries.front().receipt.plan, deadline);
  if (!retired) CheckManifest(job_, plan_);
  deadline.Check();
  if (!saved) CheckDriver(braft::detail::WriteProtoFile(inventory.path, intent.c_str(), decision).error);
  CheckDriver(storage::SyncDirectory(inventory_.Get()));
}

void Removal::Step(Deadline deadline) {
  if (process_ != getpid() || phase_ == Phase::kStopped || phase_ == Phase::kDone) {
    throw std::logic_error("Closed archive maintenance window");
  }
  deadline.Check();
  const auto next = phase_;
  phase_ = Phase::kStopped;
  if (next == Phase::kRetire) {
    // A permanent marker fences late writers after this window closes.
    // Neither active receipts nor an accessible manifest can then point
    // at the parts being removed.
    if (!Present(job_, "retired", true) && mkdirat(job_.Get(), "retired", 0700))
      throw std::system_error(storage::SysError());
    CheckDriver(storage::SyncDirectory(job_.Get()));
    const auto active = "receipt-" + plan_.source.job;
    const auto retired = "expired-" + plan_.source.job;
    if (Present(inventory_, active.c_str())) {
      if (detail::PublishNew(inventory_.Get(), active.c_str(), retired.c_str()))
        throw std::system_error(storage::SysError());
    } else if (!Present(inventory_, retired.c_str())) {
      throw std::runtime_error("Missing retirement record");
    }
    CheckDriver(storage::SyncDirectory(inventory_.Get()));
    phase_ = Phase::kManifest;
    return;
  }

  if (next == Phase::kManifest) {
    Drop(job_, "manifest");
    phase_ = Phase::kParts;
    return;
  }

  const auto parts = Child(job_.Get(), "parts");
  Drop(parts, std::to_string(part_).c_str());
  ++part_;
  phase_ = part_ == count_ ? Phase::kDone : Phase::kParts;
}

}  // namespace quorumkit::backup
