// A worker holds the fee book at slot 1 while the voter saves slot 2.
// Encode only the pinned state, its receipt coverage and the fixed policy.
// Neither a prepare nor an export can give this record voting authority.
#include <utility>

#include "adler32.hpp"
#include "group.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {
namespace {

constexpr std::string_view kVersion = "QKPC\x01";
constexpr size_t kInstanceBytes = 128;

void CheckInstance(std::string_view instance) {
  if (instance.empty() || instance.size() > kInstanceBytes ||
      instance.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") != std::string_view::npos) {
    throw std::invalid_argument("Invalid Paxos archive instance");
  }
}

void CheckCoverage(Slot cut, Slot from) {
  if (!from || from > cut || cut > kLastSlot) throw std::invalid_argument("Invalid Paxos result coverage");
}

bytes::Writer Header(std::string_view instance, std::string_view policy, std::string_view format) {
  CheckInstance(instance);
  if (format.empty()) throw std::invalid_argument("Expected a checkpoint group");

  bytes::Writer out;
  out.data = kVersion;
  out.Bytes(instance);
  out.Bytes(policy);
  out.Bytes(format);
  return out;
}

SavedBook Decode(const Group& group, std::string_view instance, std::string_view record) {
  const auto expected = Header(instance, group.ArchivePolicy(), group.Format());

  // The enrollment fixes every field length except the state. Reject
  // an impossible length before reading or allocating a state buffer.
  constexpr size_t kTrailer = 8;
  const auto fixed = expected.data.size() + 16 + 4 + kTrailer;
  if (record.size() < fixed || record.size() - fixed > kMaxStateBytes || !record.starts_with(expected.data)) {
    throw std::invalid_argument("Invalid Paxos checkpoint record");
  }

  bytes::Reader trailer{record.substr(record.size() - kTrailer)};
  record.remove_suffix(kTrailer);
  if (trailer.Number() != bytes::Adler32(record)) throw std::invalid_argument("Damaged Paxos checkpoint record");
  record.remove_prefix(expected.data.size());

  bytes::Reader in{record};
  const auto cut = in.Number();
  const auto from = in.Number();
  CheckCoverage(cut, from);
  const auto length = in.Number(4);
  if (length != in.data.size()) throw std::invalid_argument("Wrong Paxos checkpoint length");
  return {cut, from, std::string(in.data)};
}

}  // namespace

std::string Group::ArchivePolicy() const {
  // The group identity includes its name, size and both counts or both
  // mask tables. The voter number appears only in journal and wire headers.
  bytes::Writer policy;
  policy.Byte(sets_ ? 2 : 1);
  policy.data += identity;
  return std::move(policy.data);
}

CheckpointCopy::CheckpointCopy(std::shared_ptr<const Checkpoint> checkpoint, std::string policy, std::string format)
    : checkpoint_(std::move(checkpoint)), policy_(std::move(policy)), format_(std::move(format)) {}

const Checkpoint& CheckpointCopy::Image() const {
  if (!checkpoint_) throw std::logic_error("Checkpoint copy moved");
  return *checkpoint_;
}

std::string CheckpointCopy::Encode(std::string_view instance, Slot results_from) const {
  CheckCoverage(Cut(), results_from);
  auto out = Header(instance, policy_, format_);
  out.Long(Cut());
  out.Long(results_from);
  out.Bytes(State());

  // This checksum detects accidental damage to the local copy. The
  // archive worker authenticates the whole record before recovery.
  out.Long(bytes::Adler32(out.data));
  return std::move(out.data);
}

SavedBook CheckpointCopy::Read(Options group, std::string_view instance, std::string_view record) {
  return Decode(Group(std::move(group)), instance, record);
}

SavedBook CheckpointCopy::Read(FamilyOptions group, std::string_view instance, std::string_view record) {
  return Decode(Group(std::move(group)), instance, record);
}

}  // namespace quorumkit::paxos
