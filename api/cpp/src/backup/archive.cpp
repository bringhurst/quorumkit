#include "archive.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "digest.hpp"
#include "record.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;
namespace peer = raft::peer;
constexpr uint64_t kPartBytes = 8 * 1024 * 1024;

Key Object(const Source& source, std::optional<uint32_t> part = {}) { return {source.instance, source.job, part}; }

uint32_t Count(const Plan& plan) {
  // At most 131,075 protected parts. Their digests and the header
  // must still fit in the destination's 32 MiB manifest object.
  constexpr auto largest = kFilePayload + kFileMapping;
  static_assert((largest / kPartBytes + 2) * Digest{}.size() + 4096 < 32 * 1024 * 1024);
  if (!plan.image_bytes || plan.image_bytes > largest) throw std::length_error("Invalid image length");
  return static_cast<uint32_t>(1 + (plan.image_bytes - 1) / kPartBytes);
}

uint64_t Size(const Plan& plan, uint32_t number) {
  return std::min(kPartBytes, plan.image_bytes - number * kPartBytes);
}

// Version 1 has one stream. The record length fixes the count and length
// of every part. The ordered digests cover the protected objects.
std::string Header(const Plan& plan, Protection protection) {
  plan.Check();
  if (plan.key_reference != protection.reference) throw std::invalid_argument("Wrong archive key reference");

  peer::Writer out;
  out.data = "QKBM";
  out.Byte(1);
  out.Bytes(detail::Protocol(plan.cut));
  out.Bytes(plan.source.instance);
  out.Bytes(plan.source.job);
  out.Bytes(plan.source.group);
  out.Bytes(plan.source.format);
  out.Bytes(plan.key_reference);
  out.Long(plan.captured_ms);
  detail::WriteCut(out, plan.cut);
  out.Long(plan.image_bytes);
  out.Count(Count(plan));
  return std::move(out.data);
}

std::string Read(Destination& store, const Key& key, size_t length, Deadline deadline) {
  ValidateKey(key, length);
  deadline.Check();
  std::string data;
  data.reserve(length);
  store.Open(
      key, length,
      [&](std::span<const char> block) {
        if (block.size() > length - data.size()) throw std::length_error("Long archive object");
        data.append(block.data(), block.size());
      },
      deadline);
  if (data.size() != length) throw std::length_error("Short archive object");
  return data;
}

// This directory is private to the preparer. No upload can start until
// the entire protected set, including its manifest, is on disk.
std::string PrepareObject(Destination& outbox, const Key& key, Protection protection, std::string_view data,
                          Deadline deadline) {
  try {
    auto object = Read(outbox, key, data.size() + kOverhead, deadline);
    if (Unseal(key, protection, object) != data) throw std::runtime_error("Conflicting archive job");
    return object;
  } catch (const std::system_error& error) {
    if (error.code() != std::errc::no_such_file_or_directory) throw;
  }

  auto object = Seal(key, protection, data);
  StoreExact(outbox, key, object, deadline);
  return object;
}

void Append(std::string& bytes, const Digest& digest) {
  bytes.append(reinterpret_cast<const char*>(digest.data()), digest.size());
}

struct Manifest {
  std::string object;
  Digest image;
  std::vector<Digest> parts;
};

Manifest Load(Destination& store, const Plan& plan, Protection protection, Deadline deadline) {
  const auto header = Header(plan, protection);
  const auto count = Count(plan);
  const auto length = header.size() + (1 + count) * Digest{}.size();
  const auto key = Object(plan.source);
  auto object = Read(store, key, length + kOverhead, deadline);
  if (Hash(object) != plan.manifest) throw std::runtime_error("Wrong archive manifest");
  const auto bytes = Unseal(key, protection, object);
  if (bytes.size() != length || !bytes.starts_with(header)) throw std::runtime_error("Wrong archive source");

  // The expected count comes from the selected image size. No length
  // from a remote object controls an allocation or a file name.
  Manifest manifest{std::move(object), {}, std::vector<Digest>(count)};
  auto offset = header.size();
  const auto take = [&](Digest& digest) {
    std::memcpy(digest.data(), bytes.data() + offset, digest.size());
    offset += digest.size();
  };
  take(manifest.image);
  for (auto& part : manifest.parts) take(part);
  return manifest;
}

std::string Part(Destination& store, const Plan& plan, const Digest& digest, uint32_t number, Deadline deadline) {
  const auto key = Object(plan.source, number);
  auto object = Read(store, key, Size(plan, number) + kOverhead, deadline);
  if (Hash(object) != digest) throw std::runtime_error("Wrong archive part");
  return object;
}

// Once the manifest exists, every protected byte is fixed. If a part
// has gone missing, a new nonce would give the same key different bytes.
// Verify the original set or stop. A complete retry needs no new space.
bool RecoverPlan(const fs::path& spool, Plan& plan, size_t length, const detail::Stream& stream, Protection protection,
                 Deadline deadline) {
  std::unique_ptr<Destination> outbox;
  try {
    outbox = Directory(spool / ".outbox");
    plan.manifest = Hash(Read(*outbox, Object(plan.source), length, deadline));
  } catch (const std::system_error& error) {
    if (error.code() == std::errc::no_such_file_or_directory) return false;
    throw;
  }

  uint64_t offset = 0;
  const auto match = [&](std::span<const char> block) {
    if (stream.read(offset, block.size()) != std::string_view(block.data(), block.size())) {
      throw std::runtime_error("Prepared image changed");
    }
    offset += block.size();
  };
  const auto digest = detail::VerifyStream(plan, protection, *outbox, deadline, match);
  if (stream.expected && digest != *stream.expected) throw std::runtime_error("Changed archive source");
  return true;
}

}  // namespace

uint32_t detail::PartCount(const Plan& plan) {
  plan.Check();
  return Count(plan);
}

uint64_t detail::ProtectedBytes(const Plan& plan, uint32_t part) {
  if (part >= Count(plan)) throw std::out_of_range("Invalid archive part");
  return Size(plan, part) + kOverhead;
}

Plan Prepare(const fs::path& spool, const Source& source, Budget budget, uint64_t captured_ms, Protection protection,
             Deadline deadline, const CheckApplication& application) {
  deadline.Check();
  auto image = OpenReady(spool, source);
  if (!image) throw std::runtime_error("Backup job is not ready");

  // Check the bytes in hand. A second open could select a different
  // record after the application accepted the original one.
  if (application) application(image->view);

  Plan plan{
      source, std::string(protection.reference), captured_ms, image->view.snapshot.position, image->record->size(), {}};
  return detail::PrepareRecord(spool, std::move(plan), *image->record, budget, protection, deadline);
}

Plan detail::PrepareRecord(const fs::path& spool, Plan plan, std::string_view record, Budget budget,
                           Protection protection, Deadline deadline) {
  deadline.Check();
  if (record.size() != plan.image_bytes) throw std::invalid_argument("Wrong archive record length");
  const auto read = [record](uint64_t offset, size_t size) { return record.substr(offset, size); };
  return PrepareStream(spool, std::move(plan), {read, {}}, budget, protection, deadline);
}

Plan detail::PrepareStream(const fs::path& spool, Plan plan, const Stream& stream, Budget budget, Protection protection,
                           Deadline deadline) {
  deadline.Check();
  const auto& source = plan.source;
  auto manifest = Header(plan, protection);
  const auto count = Count(plan);
  const auto objects = count + 1;
  const auto metadata = manifest.size() + objects * Digest{}.size();
  if (RecoverPlan(spool, plan, metadata + kOverhead, stream, protection, deadline)) {
    return plan;
  }

  const auto bytes = plan.image_bytes + metadata + objects * kOverhead;
  auto lease = ReserveParts(spool, source, budget, bytes, objects);
  if (mkdirat(lease.Get(), ".outbox", 0700) != 0 && errno != EEXIST) throw std::system_error(storage::SysError());
  if (auto ec = storage::SyncDirectory(lease.Get())) throw std::system_error(ec);

  auto outbox = Directory(spool / ".outbox");
  // Leave room for the whole-stream digest ahead of the part table.
  // A failed read may leave parts but must never publish a manifest.
  DigestStream hash;
  const auto offset = manifest.size();
  manifest.reserve(metadata);
  manifest.resize(offset + Digest{}.size());
  for (uint32_t part = 0; part < count; ++part) {
    deadline.Check();
    const auto size = Size(plan, part);
    const auto range = stream.read(part * kPartBytes, size);
    if (range.size() != size) throw std::runtime_error("Wrong archive range length");
    hash.Add(range);
    const auto object = PrepareObject(*outbox, Object(source, part), protection, range, deadline);
    Append(manifest, Hash(object));
  }

  const auto digest = hash.Finish();
  if (stream.expected && digest != *stream.expected) throw std::runtime_error("Changed archive source");
  std::memcpy(manifest.data() + offset, digest.data(), digest.size());
  plan.manifest = Hash(PrepareObject(*outbox, Object(source), protection, manifest, deadline));
  return plan;
}

Transfer::Transfer(const fs::path& spool, Plan plan, Protection protection, Target target, Deadline deadline)
    : spool_(spool), plan_(std::move(plan)), target_(std::move(target)), outbox_(Directory(spool / ".outbox")) {
  auto manifest = Load(*outbox_, plan_, protection, deadline);
  parts_ = std::move(manifest.parts);
  manifest_ = std::move(manifest.object);
  Resume();
}

void Transfer::Step(Deadline deadline) {
  deadline.Check();
  if (phase_ == Phase::kCanceled || phase_ == Phase::kStopped || phase_ == Phase::kPublished) {
    throw std::logic_error("Archive transfer has finished");
  }

  // Check each earlier read-back by key on restart. Never publish a
  // manifest over a missing part just because our local counter survived.
  if (rechecked_ < verified_) {
    (void)Part(target_.objects, plan_, parts_.at(rechecked_), rechecked_, deadline);
    ++rechecked_;
    return;
  }
  if (phase_ == Phase::kParts) {
    const auto bytes = Part(*outbox_, plan_, parts_.at(verified_), verified_, deadline);
    StoreExact(target_.objects, Object(plan_.source, verified_), bytes, deadline);
    const auto count = verified_ + 1;
    Save(count == parts_.size() ? Phase::kManifest : Phase::kParts, count);
    rechecked_ = count;
    if (phase_ == Phase::kManifest) outbox_.reset();
    return;
  }

  const auto key = Object(plan_.source);
  if (phase_ == Phase::kReconcile) {
    // Cancellation after a lost answer forbids another create. A missing
    // key can still be in flight. Leave the decision pending on error.
    if (Read(target_.objects, key, manifest_.size(), deadline) != manifest_) {
      throw std::runtime_error("Conflicting archive manifest");
    }
  } else {
    // Persist intent before calling a provider that can lose its answer.
    if (phase_ == Phase::kManifest) Save(Phase::kUncertain, verified_);
    StoreExact(target_.objects, key, manifest_, deadline);
  }
  Save(Phase::kPublished, verified_);
}

void Transfer::Cancel() {
  if (phase_ == Phase::kParts || phase_ == Phase::kManifest) {
    Save(Phase::kCanceled, verified_);
    outbox_.reset();
  } else if (phase_ == Phase::kUncertain) {
    Save(Phase::kReconcile, verified_);
  }
}

void Upload(const fs::path& spool, const Plan& plan, Protection protection, Target target, Deadline deadline) {
  Transfer transfer(spool, plan, protection, std::move(target), deadline);
  while (transfer.Next() != Transfer::Phase::kPublished) {
    transfer.Step(deadline);
  }
}

Digest detail::VerifyStream(const Plan& plan, Protection protection, Destination& destination, Deadline deadline,
                            const Sink& stage) {
  const auto manifest = Load(destination, plan, protection, deadline);
  DigestStream hash;
  uint64_t total = 0;
  for (uint32_t part = 0; part < manifest.parts.size(); ++part) {
    const auto object = Part(destination, plan, manifest.parts[part], part, deadline);
    const auto block = Unseal(Object(plan.source, part), protection, object);
    if (block.size() != Size(plan, part)) throw std::runtime_error("Wrong archive range");
    hash.Add(block);
    total += block.size();
    deadline.Check();
    stage(block);
  }
  if (total != plan.image_bytes || hash.Finish() != manifest.image) throw std::runtime_error("Wrong archive image");
  deadline.Check();
  return manifest.image;
}

std::string detail::VerifyRecord(const Plan& plan, Protection protection, Destination& destination, Deadline deadline) {
  plan.Check();
  if (plan.image_bytes > peer::kImage) throw std::length_error("Archive requires a streaming reader");
  std::string bytes;
  bytes.reserve(plan.image_bytes);
  VerifyStream(plan, protection, destination, deadline,
               [&](std::span<const char> block) { bytes.append(block.data(), block.size()); });
  return bytes;
}

peer::Generation Verify(const Plan& plan, Protection protection, Destination& destination, Deadline deadline) {
  const auto* cut = std::get_if<raft::LogPosition>(&plan.cut);
  if (!cut) throw std::invalid_argument("Expected a Raft image");

  auto record = std::make_shared<const std::string>(detail::VerifyRecord(plan, protection, destination, deadline));
  auto image = peer::ReadImage(*record);
  if (image.group != plan.source.group || image.format != plan.source.format ||
      image.snapshot.position.term != cut->term || image.snapshot.position.index != cut->index) {
    throw std::runtime_error("Archive image does not match the selected cut");
  }
  deadline.Check();
  return {std::move(record), std::move(image)};
}

}  // namespace quorumkit::backup
