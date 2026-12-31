// Alice approved one recovery. A new owner, a different roster or a
// different backup needs a new decision. A missing reply can only resume
// the original one. Keep the target locked across each operation.
#include "recovery.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include "proto_file.hpp"
#include "record.hpp"
#include "spool.hpp"

namespace quorumkit::backup::recovery {
namespace {

namespace fs = std::filesystem;
namespace peer = raft::peer;
using peer::CheckDriver;

constexpr auto kDecision = "approved";
constexpr auto kImage = "verified";
constexpr size_t kMaxDecision = 16 * 1024;
constexpr std::string_view kVersion = "QKRD\x01";
constexpr std::string_view kTrailer = "QKRV\x01";
constexpr auto kExtra = kTrailer.size() + 2 * Digest{}.size();

std::string Encode(const fs::path& root, const Approval& approval) {
  const auto& prior = approval.source;
  prior.plan.Check();
  ValidateKey({approval.instance, "recovery", {}}, 0);
  if (!std::holds_alternative<raft::LogPosition>(prior.plan.cut) || !peer::ValidName(prior.destination) ||
      approval.instance == prior.plan.source.instance || approval.group == prior.plan.source.group ||
      !peer::ValidName(approval.group) || approval.roster.size() != 3 || !peer::ValidRoster(approval.roster) ||
      !approval.generation || !peer::ValidName(approval.owner) || !peer::ValidName(approval.authorization) ||
      !peer::ValidName(approval.fences) || !peer::ValidName(approval.losses)) {
    throw std::invalid_argument("Incomplete recovery approval or reused identity");
  }

  peer::Writer out;
  out.data = kVersion;
  out.Bytes(root.native());
  out.Bytes(detail::EncodeReceipt(prior));
  out.Bytes(approval.instance);
  out.Bytes(approval.group);
  out.Peers(approval.roster);
  out.Bytes(approval.owner);
  out.Long(approval.generation);
  out.Bytes(approval.authorization);
  out.Bytes(approval.fences);
  out.Bytes(approval.losses);
  if (out.data.size() > kMaxDecision) throw std::length_error("Recovery approval too large");
  return std::move(out.data);
}

Approval Decode(const fs::path& root, std::string_view record) {
  if (!record.starts_with(kVersion)) throw peer::InvalidPacket();
  peer::Reader in{record.substr(kVersion.size())};
  if (in.Bytes(kMaxDecision) != root.native()) throw peer::InvalidPacket();
  auto receipt = detail::DecodeReceipt(in.Bytes(4096));
  Approval decision{std::move(receipt), in.Name(), in.Name(), in.Peers(), in.Name(),
                    in.Number(),        in.Name(), in.Name(), in.Name()};
  in.End();
  if (Encode(root, decision) != record) throw peer::InvalidPacket();
  return decision;
}

std::string Approved(const fs::path& path, const Ticket& ticket) {
  auto record = detail::ReadPrivate(path, kDecision, kMaxDecision);
  if (!record || Hash(*record) != ticket.decision) throw std::runtime_error("Missing or changed recovery approval");
  return std::move(*record);
}

// The archive already authenticated the record. Pin it to this decision
// on the private volume. A torn or misplaced copy cannot select a seed.
std::string SealCopy(const Ticket& ticket, std::string_view record) {
  bytes::Writer out;
  out.data.reserve(record.size() + kExtra);
  out.data.append(record);
  out.data.append(kTrailer);
  detail::WriteDigest(out, ticket.decision);
  detail::WriteDigest(out, Hash(out.data));
  return std::move(out.data);
}

peer::Generation OpenCopy(const Ticket& ticket, const Plan& plan, std::string data) {
  if (data.size() != plan.image_bytes + kExtra) throw peer::InvalidPacket();
  const std::string_view record(data);
  if (!record.substr(plan.image_bytes).starts_with(kTrailer)) throw peer::InvalidPacket();
  bytes::Reader in{record.substr(plan.image_bytes + kTrailer.size())};
  if (detail::ReadDigest(in) != ticket.decision ||
      detail::ReadDigest(in) != Hash(record.substr(0, data.size() - Digest{}.size()))) {
    throw peer::InvalidPacket();
  }

  // ReadImage returns a view into the record. Transfer the bytes first.
  data.resize(plan.image_bytes);
  auto bytes = std::make_shared<const std::string>(std::move(data));
  auto view = peer::ReadImage(*bytes);
  const auto expected = std::get<raft::LogPosition>(plan.cut);
  if (view.group != plan.source.group || view.format != plan.source.format ||
      view.snapshot.position.index != expected.index || view.snapshot.position.term != expected.term) {
    throw peer::InvalidPacket();
  }
  return {std::move(bytes), std::move(view)};
}

}  // namespace

Ticket Approval::Issue(const fs::path& workspace) const {
  return {owner, generation, Hash(Encode(fs::canonical(workspace), *this))};
}

Claim::Claim(fs::path root, storage::File lease, Approval decision, Ticket ticket)
    : root_(std::move(root)),
      lease_(std::move(lease)),
      decision_(std::move(decision)),
      ticket_(std::move(ticket)),
      process_(getpid()) {}

Claim Claim::Create(const fs::path& workspace, const Approval& decision, Budget budget) {
  auto lease = detail::LockPrivate(workspace, LOCK_EX);
  const auto root = fs::canonical(workspace);
  if (!fs::is_empty(root)) throw std::runtime_error("Recovery target already in use");

  // Only the owner of this directory can claim the target. A failed
  // sync may have published the name. Never replace an earlier claim.
  const auto record = Encode(root, decision);
  detail::ReserveSpace(root, lease, budget, record.size() + 4, 2);
  CheckDriver(braft::detail::WriteProtoFile(root, kDecision, record).error);
  return Claim(root, std::move(lease), decision, {decision.owner, decision.generation, Hash(record)});
}

Claim Claim::Resume(const fs::path& workspace, const Ticket& ticket) {
  auto lease = detail::LockPrivate(workspace, LOCK_EX);
  const auto root = fs::canonical(workspace);
  auto decision = Decode(root, Approved(root, ticket));
  if (decision.owner != ticket.owner || decision.generation != ticket.generation) {
    throw std::invalid_argument("Wrong recovery owner or generation");
  }
  CheckDriver(storage::SyncDirectory(lease.Get()));
  return Claim(root, std::move(lease), std::move(decision), ticket);
}

void Claim::Check() const {
  struct stat current{}, held{};
  if (process_ != getpid() || fstat(lease_.Get(), &held) || lstat(root_.c_str(), &current) ||
      current.st_dev != held.st_dev || current.st_ino != held.st_ino || current.st_uid != geteuid() ||
      (current.st_mode & 0077)) {
    throw std::runtime_error("Lost private recovery directory");
  }
  (void)Approved(root_, ticket_);
}

void Claim::Reserve(Budget budget, uint64_t bytes, uint64_t blocks) const {
  Check();
  detail::ReserveSpace(root_, lease_, budget, bytes, blocks);
}

void Claim::Download(Protection protection, Destination& archive, Budget budget, Deadline deadline,
                     const CheckApplication& application) const {
  deadline.Check();
  if (!application) throw std::invalid_argument("Missing application verifier");
  Check();
  if (fs::symlink_status(root_ / kImage).type() != fs::file_type::not_found) {
    application(Verified().view);
    deadline.Check();
    return;
  }

  const auto& plan = decision_.source.plan;
  Reserve(budget, plan.image_bytes + kExtra + 4, 2);
  const auto copy = Verify(plan, protection, archive, deadline);
  application(copy.view);
  deadline.Check();

  const auto record = SealCopy(ticket_, *copy.record);
  Check();
  deadline.Check();
  CheckDriver(braft::detail::WriteProtoFile(root_, kImage, record).error);
  deadline.Check();
}

peer::Generation Claim::Verified() const {
  Check();
  auto record = detail::ReadPrivate(root_, kImage, peer::kImage + kExtra);
  if (!record) throw std::runtime_error("Missing verified recovery source");
  CheckDriver(storage::SyncDirectory(lease_.Get()));
  return OpenCopy(ticket_, decision_.source.plan, std::move(*record));
}

}  // namespace quorumkit::backup::recovery
