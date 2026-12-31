// What can the operator do after a lost reply? Sync each intent before
// the call, then sync the evidence. Replay the same checks on reopen.
#include <sys/stat.h>
#include <unistd.h>

#include "controller.hpp"
#include "proto_file.hpp"
#include "record.hpp"
#include "spool.hpp"

namespace quorumkit::backup::recovery {
namespace {

namespace fs = std::filesystem;
namespace peer = raft::peer;
using peer::CheckDriver;

constexpr auto kProgress = "recovery";
constexpr std::string_view kHeader = "QKRC\x01";
constexpr size_t kMaximum = 64 * 1024;

void WriteReading(peer::Writer& out, const Reading& reading) {
  // Only a stable view can enter the journal. The group and application
  // digest are fixed for every step and appear once in the header.
  out.Bytes(reading.leader);
  out.Long(reading.view.term);
  out.Long(reading.view.applied);
  out.Long(reading.view.configuration_index);
  out.Peers(reading.view.voters.peers);
  out.Count(reading.ready.size());
  for (const auto& replica : reading.ready) {
    out.Bytes(replica.peer);
    out.Long(replica.applied);
  }
}

Reading ReadReading(peer::Reader& in, const std::string& group, const Digest& book) {
  Reading result{};
  result.leader = in.Name();
  auto& view = result.view;
  view.group = group;
  view.term = in.Number();
  view.applied = in.Number();
  view.configuration_index = in.Number();
  view.voters.peers = in.Peers();
  const auto count = in.Number(4);
  if (count > 3) throw peer::InvalidPacket();
  for (size_t i = 0; i < count; ++i) result.ready.push_back({in.Name(), in.Number(), book});
  return result;
}

}  // namespace

Controller::Controller(fs::path directory, storage::File lease, Budget budget, Enrollment enrollment)
    : directory_(std::move(directory)),
      lease_(std::move(lease)),
      budget_(budget),
      enrollment_(std::move(enrollment)),
      process_(getpid()) {}

Controller Controller::Create(const fs::path& directory, const Claim& claim, Budget budget) {
  auto lease = detail::LockPrivate(directory, LOCK_EX);
  if (!fs::is_empty(directory)) throw std::runtime_error("Recovery controller already exists");

  const auto [receipt, book] = Seed::Published(claim);
  Controller owner(fs::canonical(directory), std::move(lease), budget,
                   {claim.Authority(), receipt.target_group, claim.Decision().roster, receipt.target, book});
  detail::ReserveSpace(owner.directory_, owner.lease_, budget, kMaximum + 4, 2);
  const auto journal = owner.Encode();

  // The operator lock excludes another writer here. Only the original
  // claim can also exclude a second journal in a different directory.
  // A crash between the two saves requires inspection of both sites.
  claim.Check();
  if (detail::ReadPrivate(claim.Root(), "controller", 128)) {
    throw std::runtime_error("A recovery controller already owns this seed");
  }
  peer::Writer assigned;
  assigned.data = "QKRO\x01";
  detail::WriteDigest(assigned, Hash(journal));
  CheckDriver(braft::detail::WriteProtoFile(claim.Root(), "controller", assigned.data).error);
  CheckDriver(braft::detail::WriteProtoFile(owner.directory_, kProgress, journal).error);
  return owner;
}

std::string Controller::Encode() const {
  peer::Writer out;
  out.data = kHeader;
  out.Bytes(directory_.native());
  out.Bytes(enrollment_.ticket.owner);
  out.Long(enrollment_.ticket.generation);
  detail::WriteDigest(out, enrollment_.ticket.decision);
  out.Bytes(enrollment_.group);
  out.Peers(enrollment_.roster);
  out.Position(enrollment_.seed);
  detail::WriteDigest(out, enrollment_.book);

  out.Count(history_.size());
  for (const auto& step : history_) {
    out.Byte(static_cast<uint8_t>(step.action));
    WriteReading(out, step.reading);
    if (step.result) {
      out.Bytes(step.result->record);
      out.Byte(step.result->change.has_value());
      if (step.result->change) out.Position(*step.result->change);
    }
  }
  detail::WriteDigest(out, Hash(out.data));
  if (out.data.size() > kMaximum) throw std::length_error("Recovery record too large");
  return std::move(out.data);
}

Controller Controller::Resume(const fs::path& directory, const Ticket& ticket, Budget budget) {
  auto lease = detail::LockPrivate(directory, LOCK_EX);
  const auto root = fs::canonical(directory);
  const auto record = detail::ReadPrivate(root, kProgress, kMaximum);
  if (!record || !record->starts_with(kHeader)) throw peer::InvalidPacket();
  peer::Reader in{std::string_view(*record).substr(kHeader.size())};
  if (in.Bytes(kMaximum) != root.native() || in.Name() != ticket.owner || in.Number() != ticket.generation ||
      detail::ReadDigest(in) != ticket.decision) {
    throw std::invalid_argument("Wrong recovery controller or decision");
  }

  Enrollment enrollment{ticket, in.Name(), in.Peers(), in.Position(), detail::ReadDigest(in)};
  if (enrollment.roster.size() != 3 || !enrollment.seed.term || !enrollment.seed.index) throw peer::InvalidPacket();
  Controller owner(root, std::move(lease), budget, std::move(enrollment));
  const auto count = in.Number(4);
  for (size_t i = 0; i < count; ++i) {
    const auto action = NextAction(i);
    if (action == Action::kFinished || in.Byte() != static_cast<uint8_t>(action)) throw peer::InvalidPacket();
    Entry step{action, ReadReading(in, owner.enrollment_.group, owner.enrollment_.book), {}};
    // Even offsets record the intent. Its result, when present, follows
    // immediately. An odd number of records leaves one outstanding call.
    if (i % 2) {
      step.result = Evidence{in.Name(), {}};
      if (in.Byte()) step.result->change = in.Position();
    }
    if (owner.Validate(step) != Review::kConfirmed) throw peer::InvalidPacket();
    owner.history_.push_back(std::move(step));
  }

  // Compare the complete encoding, including the checksum and the exact
  // end of the record. A damaged newest record leaves the gate closed.
  if (owner.Encode() != *record) throw peer::InvalidPacket();
  CheckDriver(storage::SyncDirectory(owner.lease_.Get()));
  return owner;
}

void Controller::Check() const {
  struct stat current{}, held{};
  if (stopped_ || process_ != getpid() || fstat(lease_.Get(), &held) || lstat(directory_.c_str(), &current) ||
      current.st_dev != held.st_dev || current.st_ino != held.st_ino || current.st_uid != geteuid() ||
      (current.st_mode & 0077) || detail::ReadPrivate(directory_, kProgress, kMaximum) != Encode()) {
    throw std::runtime_error("Recovery owner or journal changed");
  }
}

void Controller::Save(Entry entry) {
  Check();
  stopped_ = true;
  history_.push_back(std::move(entry));
  const auto next = Encode();
  detail::ReserveSpace(directory_, lease_, budget_, next.size() + 4, 2);
  CheckDriver(braft::detail::WriteProtoFile(directory_, kProgress, next).error);
  stopped_ = false;
}

}  // namespace quorumkit::backup::recovery
