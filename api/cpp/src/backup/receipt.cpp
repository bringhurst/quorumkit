#include "receipt.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "proto_file.hpp"
#include "record.hpp"
#include "spool.hpp"

namespace quorumkit::backup {
namespace {

namespace peer = raft::peer;
namespace files = braft::detail;
constexpr std::string_view kHeader = "QKBR\x02";
constexpr size_t kMaxReceipt = 4096;

storage::File Lock(const Inventory& inventory, const std::string& job, int mode) {
  ValidateKey({inventory.instance, job, {}}, 0);
  if (!peer::ValidName(inventory.destination)) throw std::invalid_argument("Invalid destination");

  storage::File directory(open(inventory.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if (directory.Get() < 0 || directory.Lock(mode | LOCK_NB) < 0) throw std::system_error(storage::SysError());
  struct stat info{};
  if (fstat(directory.Get(), &info) < 0) throw std::system_error(storage::SysError());
  if (info.st_uid != geteuid() || (info.st_mode & 0077)) throw std::invalid_argument("Use a private inventory");
  return directory;
}

std::string Name(const std::string& job) { return "receipt-" + job; }

}  // namespace

std::string detail::EncodeReceipt(const Receipt& receipt) {
  const auto& plan = receipt.plan;
  peer::Writer out;
  out.data = kHeader;
  out.Bytes(detail::Protocol(plan.cut));
  out.Bytes(receipt.destination);
  out.Bytes(plan.source.instance);
  out.Bytes(plan.source.job);
  out.Bytes(plan.source.group);
  out.Bytes(plan.source.format);
  out.Bytes(plan.key_reference);
  detail::WriteCut(out, plan.cut);
  out.Long(plan.captured_ms);
  out.Long(receipt.confirmed_ms);
  out.Long(plan.image_bytes);
  detail::WriteDigest(out, plan.manifest);
  detail::WriteDigest(out, Hash(out.data));
  if (out.data.size() > kMaxReceipt) throw std::length_error("Receipt too large");
  return std::move(out.data);
}

Receipt detail::DecodeReceipt(std::string_view data) {
  // The operator protects this inventory. Its checksum detects accidental
  // damage. The recovery key authenticates the selected remote objects.
  Digest checksum;
  if (!data.starts_with(kHeader) || data.size() < kHeader.size() + checksum.size()) throw peer::InvalidPacket();
  std::memcpy(checksum.data(), data.data() + data.size() - checksum.size(), checksum.size());
  data.remove_suffix(checksum.size());
  if (Hash(data) != checksum) throw peer::InvalidPacket();

  peer::Reader in(data.substr(kHeader.size()));
  Receipt receipt{};
  const auto protocol = in.Name();
  receipt.destination = in.Name();
  auto& plan = receipt.plan;
  plan.source.instance = in.Name();
  plan.source.job = in.Name();
  plan.source.group = in.Name();
  plan.source.format = in.Name();
  plan.key_reference = in.Name();
  plan.cut = detail::ReadCut(in, protocol);
  // A recovered receipt covers its actual cut. A caller's lower bound
  // on the original request no longer participates in verification.
  plan.source.minimum = plan.Through();
  plan.captured_ms = in.Number();
  receipt.confirmed_ms = in.Number();
  plan.image_bytes = in.Number();
  plan.Check();
  plan.manifest = detail::ReadDigest(in);
  in.End();
  return receipt;
}

namespace {

std::optional<Receipt> Read(const Inventory& inventory, const std::string& job) {
  const auto data = detail::ReadPrivate(inventory.path, Name(job).c_str(), kMaxReceipt);
  if (!data) return std::nullopt;

  auto receipt = detail::DecodeReceipt(*data);
  if (receipt.destination != inventory.destination || !inventory.Matches(receipt.plan) ||
      receipt.plan.source.job != job) {
    throw std::runtime_error("Wrong recovery receipt");
  }

  return receipt;
}

}  // namespace

// A wall clock can move backwards. Compare only covered positions in
// the same enrollment. Use one stable tie break for all readers.
bool detail::Newer(const Receipt& left, const Receipt& right) {
  if (left.plan.Through() != right.plan.Through()) return left.plan.Through() > right.plan.Through();
  return left.plan.source.job < right.plan.source.job;
}

namespace {

// Expiry can stop after fencing the object keys and before retiring
// the receipt. Reconcile the saved decision before using it again.
void RequireActive(const Inventory& inventory, const std::string& job) {
  if (detail::ReadPrivate(inventory.path, ("expire-" + job).c_str(), 16384)) {
    throw std::runtime_error("Archive removal in progress");
  }
}

template <class Visit>
void Scan(const Inventory& inventory, std::string_view group, const storage::File& lock, Visit visit) {
  for (const auto& entry : std::filesystem::directory_iterator(inventory.path)) {
    const auto name = entry.path().filename().string();
    if (!name.starts_with("receipt-") || name.ends_with(".quorumkit.tmp")) continue;

    const auto job = name.substr(std::string_view("receipt-").size());
    ValidateKey({inventory.instance, job, {}}, 0);
    auto found = Read(inventory, job);
    if (!found || found->plan.source.group != group) throw std::runtime_error("Inconsistent backup inventory");
    visit(std::move(*found));
  }

  // One sync covers every visible receipt under the same lease, even
  // after a writer died between a rename and the directory sync.
  if (auto error = storage::SyncDirectory(lock.Get())) throw std::system_error(error);
}

}  // namespace

bool Inventory::Matches(const Plan& plan) const {
  if (plan.source.instance != instance) return false;
  if (const auto* group = std::get_if<PaxosGroup>(&enrollment)) {
    const auto* book = std::get_if<CheckpointCut>(&plan.cut);
    return book && book->policy == group->policy;
  }
  if (std::holds_alternative<BraftGroup>(enrollment)) return std::holds_alternative<FileCut>(plan.cut);
  return std::holds_alternative<raft::LogPosition>(plan.cut);
}

std::optional<Receipt> Inventory::Find(const std::string& job) const {
  const auto lock = Lock(*this, job, LOCK_SH);
  const auto receipt = Read(*this, job);
  if (receipt) {
    RequireActive(*this, job);
    if (auto error = storage::SyncDirectory(lock.Get())) throw std::system_error(error);
  }
  return receipt;
}

std::optional<Receipt> Inventory::Latest(std::string_view group) const {
  std::optional<Receipt> best;
  const auto lock = Lock(*this, "inventory", LOCK_SH);
  Scan(*this, group, lock, [&](Receipt found) {
    if (!best || detail::Newer(found, *best)) best = std::move(found);
  });
  if (best) RequireActive(*this, best->plan.source.job);
  return best;
}

std::vector<Receipt> Inventory::List(std::string_view group) const {
  const auto lease = Lock(*this, "inventory", LOCK_SH);
  auto receipts = LockedList(group, lease);
  for (const auto& receipt : receipts) RequireActive(*this, receipt.plan.source.job);
  return receipts;
}

std::vector<Receipt> Inventory::LockedList(std::string_view group, const storage::File& lease) const {
  std::vector<Receipt> result;
  Scan(*this, group, lease, [&](Receipt found) {
    if (result.size() == 16384) throw std::length_error("Inventory exceeds the review limit");
    result.push_back(std::move(found));
  });
  std::ranges::sort(result, detail::Newer);
  return result;
}

Receipt Inventory::Confirm(const Plan& plan, Protection protection, Destination& remote, Deadline deadline,
                           const CheckApplication& application) const {
  if (!application || !Matches(plan) || !peer::ValidName(destination)) {
    throw std::invalid_argument("Check the inventory and application verifier");
  }

  // Leave the inventory available to operators while the provider and
  // the application run. Acquire the writer lock only for publication.
  const auto image = Verify(plan, protection, remote, deadline);
  application(image.view);
  deadline.Check();
  return Record(plan);
}

Receipt Inventory::Record(const Plan& plan) const {
  if (!Matches(plan)) throw std::invalid_argument("Wrong archive enrollment");
  const auto time = std::chrono::system_clock::now().time_since_epoch();
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(time).count();
  if (now < 0) throw std::runtime_error("Missing UTC confirmation time");

  const auto lock = Lock(*this, plan.source.job, LOCK_EX);
  // A late verification cannot bring a retired generation back into
  // discovery, even if its old publisher kept every protected byte.
  RequireActive(*this, plan.source.job);
  if (auto previous = Read(*this, plan.source.job)) {
    if (auto error = storage::SyncDirectory(lock.Get())) throw std::system_error(error);
    // A lost reply never changes the time of the first confirmation.
    if (detail::EncodeReceipt(*previous) != detail::EncodeReceipt({plan, destination, previous->confirmed_ms})) {
      throw std::runtime_error("Conflicting recovery receipt");
    }
    return *previous;
  }

  Receipt receipt{plan, destination, static_cast<uint64_t>(now)};
  receipt.plan.source.minimum = plan.Through();
  const auto name = Name(plan.source.job);
  if (auto error = files::WriteProtoFile(path, name.c_str(), detail::EncodeReceipt(receipt)).error) {
    throw std::system_error(error);
  }
  return receipt;
}

}  // namespace quorumkit::backup
