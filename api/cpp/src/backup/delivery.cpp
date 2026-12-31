// The worker lost contact while publishing a manifest. Can it still
// cancel? Keep the decision and the last checked part under one name.
#include <fcntl.h>

#include "archive.hpp"
#include "proto_file.hpp"

namespace quorumkit::backup {
namespace {

namespace files = braft::detail;
using Phase = Transfer::Phase;

std::string Name(const Target& target) { return "delivery-" + target.name; }

std::string Encode(const Plan& plan, const Target& target, Phase phase, uint32_t count) {
  raft::peer::Writer out;
  out.data = "QKBD";
  out.Byte(1);
  out.Byte(static_cast<uint8_t>(phase));
  out.Count(count);
  out.Bytes(target.name);
  out.data.append(reinterpret_cast<const char*>(plan.manifest.data()), plan.manifest.size());
  const auto checksum = Hash(out.data);
  out.data.append(reinterpret_cast<const char*>(checksum.data()), checksum.size());
  return std::move(out.data);
}

bool Valid(Phase phase, uint32_t verified, size_t total) {
  switch (phase) {
    case Phase::kParts:
      return verified < total;
    case Phase::kManifest:
    case Phase::kUncertain:
    case Phase::kReconcile:
    case Phase::kPublished:
      return verified == total;
    case Phase::kCanceled:
      return verified <= total;
    default:
      return false;
  }
}

}  // namespace

void Transfer::Resume() {
  ValidateKey({plan_.source.instance, target_.name, {}}, 0);
  // One worker owns this job during an attempt. Other jobs can reserve
  // queue space while this one waits for a remote answer.
  const auto directory = spool_ / plan_.source.job;
  owner_ = storage::File(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if (owner_.Get() < 0 || owner_.Lock(LOCK_EX | LOCK_NB) < 0) throw std::system_error(storage::SysError());

  std::optional<std::string> saved;
  if (auto error = files::ReadProtoFile(directory, Name(target_).c_str(), 512, saved)) throw std::system_error(error);
  if (!saved) {
    Save(Phase::kParts, 0);
    return;
  }

  // Read only the two variable fields. Rebuild and compare the entire
  // record before letting the count select an object or authorize a send.
  if (saved->size() < 10) throw std::runtime_error("Short backup progress record");
  raft::peer::Reader in(std::string_view(*saved).substr(5));
  const auto phase = static_cast<Phase>(in.Byte());
  const auto count = static_cast<uint32_t>(in.Number(4));
  if (!Valid(phase, count, parts_.size()) || *saved != Encode(plan_, target_, phase, count)) {
    throw std::runtime_error("Wrong backup progress record");
  }

  if (auto error = storage::SyncDirectory(owner_.Get())) throw std::system_error(error);
  verified_ = count;
  // A completed job can be checked again. A missing object must not
  // cause a second publication after the original owner reported success.
  phase_ = phase == Phase::kPublished ? Phase::kReconcile : phase;
}

void Transfer::Save(Phase next, uint32_t parts) {
  // A failed switch can leave either version on disk. Stop this owner
  // until a new open has checked the published record.
  phase_ = Phase::kStopped;
  const auto record = Encode(plan_, target_, next, parts);
  const auto reservation = ReserveParts(spool_, plan_.source, target_.budget, record.size() + 4, 1);
  if (auto error = files::WriteProtoFile(spool_ / plan_.source.job, Name(target_).c_str(), record).error) {
    throw std::system_error(error);
  }
  phase_ = next;
  verified_ = parts;
}

}  // namespace quorumkit::backup
