// The checkpoint contains the fixed policy. The manifest and receipt
// bind its fingerprint to the same range of saved application results.
#include "checkpoint.hpp"

#include <utility>

#include "../paxos/group.hpp"
#include "record.hpp"
#include "spool.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;

CheckpointCut Coverage(const paxos::SavedBook& book, const PaxosGroup& group) {
  return {book.cut, book.results_from, group.policy};
}

std::string Marker(const Source& source, const CheckpointCut& cut, std::string_view record) {
  raft::peer::Writer out;
  out.data = "QKJC";
  out.Byte(1);
  out.Bytes(source.instance);
  out.Bytes(source.job);
  out.Bytes(source.group);
  out.Bytes(source.format);
  detail::WriteCut(out, cut);
  out.Long(record.size());
  const auto digest = Hash(record);
  out.data.append(reinterpret_cast<const char*>(digest.data()), digest.size());
  return std::move(out.data);
}

}  // namespace

CheckpointArchive::CheckpointArchive(CheckpointGroup group) : group_(std::move(group)) {
  // Construct the same checked policy as the driver. Release any native
  // mask tables on this thread. Only the group description travels.
  std::visit(
      [&](const auto& options) {
        const paxos::Group checked(options);
        if (checked.Format().empty()) throw std::invalid_argument("Expected a Paxos checkpoint group");
        enrollment_.policy = Hash(checked.ArchivePolicy());
      },
      group_);
}

void CheckpointArchive::CheckSource(const Source& source) const {
  const bool matches = std::visit(
      [&](const auto& options) { return options.group == source.group && options.checkpoint_format == source.format; },
      group_);
  if (!matches || source.minimum > paxos::kLastSlot) throw std::invalid_argument("Wrong Paxos source");
}

paxos::SavedBook CheckpointArchive::Read(const Source& source, std::string_view record) const {
  CheckSource(source);
  auto book = std::visit(
      [&](const auto& options) { return paxos::CheckpointCopy::Read(options, source.instance, record); }, group_);
  if (book.cut < source.minimum) throw std::invalid_argument("Paxos checkpoint precedes requested slot");
  return book;
}

CheckpointJob CheckpointArchive::Reserve(fs::path spool, Source source, Budget budget) const {
  CheckSource(source);
  return CheckpointJob(*this, std::move(spool), std::move(source), budget);
}

CheckpointJob::CheckpointJob(CheckpointArchive archive, fs::path spool, Source source, Budget budget)
    : archive_(std::move(archive)),
      spool_(std::move(spool)),
      source_(std::move(source)),
      lease_(detail::ReserveRecord(spool_, source_, budget, kCheckpointRecord)) {}

void CheckpointJob::Finish(std::string record, const CheckBook& check) {
  if (lease_.Get() < 0) throw std::logic_error("Paxos checkpoint job closed");
  auto lease = std::move(lease_);
  if (!check) throw std::invalid_argument("Missing Paxos application checker");

  // The worker holds only the portable bytes. Validate them before
  // publishing any name, then check the actual copy before marking ready.
  auto book = archive_.Read(source_, record);
  check(book);
  const auto marker = Marker(source_, Coverage(book, archive_.Enrollment()), record);
  detail::WriteRecord(spool_, source_, lease, record);
  const auto directory = spool_ / source_.job;
  if (detail::ReadRecord(directory, kCheckpointRecord) != record) {
    throw std::runtime_error("Paxos checkpoint copy changed");
  }
  detail::PublishMarker(directory, marker);
}

Plan CheckpointArchive::Prepare(const fs::path& spool, const Source& source, Budget budget, uint64_t captured_ms,
                                Protection protection, Deadline deadline) const {
  deadline.Check();
  CheckSource(source);
  auto local = detail::OpenRecord(spool, source, kCheckpointRecord);
  if (!local) throw std::runtime_error("Missing ready Paxos checkpoint");

  const auto cut = Coverage(Read(source, local->record), enrollment_);
  if (local->marker != Marker(source, cut, local->record)) {
    throw std::runtime_error("Wrong Paxos checkpoint marker");
  }
  Plan plan{source, std::string(protection.reference), captured_ms, cut, local->record.size(), {}};
  return detail::PrepareRecord(spool, std::move(plan), local->record, budget, protection, deadline);
}

paxos::SavedBook CheckpointArchive::Verify(const Plan& plan, Protection protection, Destination& remote,
                                           Deadline deadline, const CheckBook& check) const {
  CheckSource(plan.source);
  const auto* cut = std::get_if<CheckpointCut>(&plan.cut);
  if (!check || !cut || cut->policy != enrollment_.policy) {
    throw std::invalid_argument("Check the Paxos policy and application checker");
  }

  auto book = Read(plan.source, detail::VerifyRecord(plan, protection, remote, deadline));
  if (book.cut != cut->slot || book.results_from != cut->results_from) {
    throw std::runtime_error("Wrong Paxos receipt coverage");
  }
  deadline.Check();
  check(book);
  deadline.Check();
  return book;
}

Receipt CheckpointArchive::Confirm(const Inventory& inventory, const Plan& plan, Protection protection,
                                   Destination& remote, Deadline deadline, const CheckBook& check) const {
  if (!inventory.Matches(plan)) throw std::invalid_argument("Wrong Paxos inventory");
  (void)Verify(plan, protection, remote, deadline, check);
  return inventory.Record(plan);
}

}  // namespace quorumkit::backup
