// Copy braft's file ranges through the pinned reader. Empty files have
// a length in the table even when the worker writes no payload bytes.
#include <algorithm>
#include <stdexcept>

#include "digest.hpp"
#include "file_table.hpp"
#include "files.hpp"
#include "snapshot_chunks.hpp"
#include "spool.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;
using raft::peer::CheckDriver;
constexpr int64_t kReader = 1;  // Private to this in-process fetch callback.
constexpr size_t kChunk = 128 * 1024;

storage::File Reserve(const fs::path& spool, const Source& source, Budget budget, uint64_t limit) {
  if (limit > kFilePayload || source.minimum >= INT64_MAX) throw std::invalid_argument("Invalid file archive limits");
  return detail::ReserveRecord(spool, source, budget, limit + kFileMapping);
}

detail::FileTable Table(const braft::SnapshotManifest& snapshot) {
  if (snapshot.files.size() > braft::kMaxSnapshotFiles) throw std::length_error("Too many snapshot files");
  return {snapshot, std::vector<uint64_t>(snapshot.files.size()), {}};
}

// Leave space for the final lengths and digest at the front of the
// stream. The transfer limits cap the sum before any offset conversion.
uint64_t Payload(int file, uint64_t start, const braft::SnapshotFiles& reader, detail::FileTable& table, uint64_t limit,
                 Deadline deadline) {
  const braft::SnapshotDownloadOptions options{.chunk_bytes = kChunk, .max_snapshot_bytes = limit};
  const braft::StagedSnapshot::Fetch fetch = [&](const auto& request, auto& reply) {
    deadline.Check();
    return reader.GetFile(request, reply);
  };
  const braft::StagedSnapshot::WaitForRetry retry;
  const braft::detail::SnapshotChunks chunks(kReader, options, fetch, retry);

  uint64_t total = 0;
  detail::DigestStream payload;
  for (size_t i = 0; i < table.lengths.size(); ++i) {
    uint64_t written = 0;
    const auto write = [&](braft::FilePiece piece) {
      // This local reader returns every byte. Never treat a missing
      // range as an implicit run of zeroes in an application archive.
      if (piece.offset != written || piece.data.size() > limit - total - written) return storage::Corruption();
      CheckDriver(storage::WriteAt(file, static_cast<off_t>(start + total + written), piece.data));
      payload.Add(piece.data);
      written += piece.data.size();
      return std::error_code{};
    };
    auto& length = table.lengths[i];
    CheckDriver(chunks.ReadFile(table.snapshot.files[i].name, limit - total, write, length));
    if (length != written) throw std::runtime_error("Incomplete snapshot payload");
    total += length;
  }
  table.payload = payload.Finish();
  return total;
}

// Read the closed copy after dropping the voter pin. Neither this pass
// nor any subsequent retry needs a file in the live directory.
detail::FileMarker Inspect(const detail::OpenStream& copy, const detail::FileTable& table, std::string_view header,
                           uint64_t payload, Deadline deadline) {
  const auto start = header.size();
  if (copy.size != start + payload) throw std::runtime_error("Wrong snapshot stream length");
  std::string buffer(start, '\0');
  CheckDriver(storage::ReadAt(copy.file.Get(), 0, buffer));
  if (buffer != header) throw std::runtime_error("Changed snapshot mapping");
  detail::DigestStream complete, contents;
  complete.Add(header);
  for (uint64_t offset = start; offset < copy.size; offset += buffer.size()) {
    deadline.Check();
    buffer.resize(std::min<uint64_t>(kChunk, copy.size - offset));
    CheckDriver(storage::ReadAt(copy.file.Get(), static_cast<off_t>(offset), buffer));
    contents.Add(buffer);
    complete.Add(buffer);
  }
  if (contents.Finish() != table.payload) throw std::runtime_error("Changed snapshot payload");
  const FileCut cut{static_cast<uint64_t>(table.snapshot.term), static_cast<uint64_t>(table.snapshot.index), payload,
                    static_cast<uint32_t>(table.lengths.size()), Hash(header)};
  return {cut, copy.size, complete.Finish()};
}

}  // namespace

FileJob::FileJob(fs::path spool, Source source, Budget budget, uint64_t max_payload)
    : spool_(std::move(spool)),
      source_(std::move(source)),
      limit_(max_payload),
      lease_(Reserve(spool_, source_, budget, limit_)) {}

void FileJob::Pin(const braft::PublishedSnapshot& selected) {
  if (lease_.Get() < 0 || reader_) throw std::logic_error("File job already selected");
  auto lease = std::move(lease_);
  const auto expected = detail::EncodeTable(source_, Table(selected.manifest));
  if (static_cast<uint64_t>(selected.manifest.index) < source_.minimum) {
    throw std::invalid_argument("Snapshot precedes requested cut");
  }

  std::error_code ec;
  auto reader = braft::SnapshotFiles::Open(selected.directory, {.reader_id = kReader}, ec);
  CheckDriver(ec);
  // The shared directory lock now prevents pruning. Check the whole
  // manifest, including the file metadata missing from a Raft offer.
  std::optional<braft::PublishedSnapshot> actual;
  CheckDriver(braft::LoadLatestSnapshot(selected.directory.parent_path(), actual));
  if (!actual || actual->directory != selected.directory ||
      detail::EncodeTable(source_, Table(actual->manifest)) != expected) {
    throw std::runtime_error("Expected the published snapshot");
  }

  pinned_ = std::move(*actual);
  reader_ = std::move(reader);
  lease_ = std::move(lease);
}

void FileJob::Finish(const CheckFiles& check, Deadline deadline) {
  if (!reader_) throw std::logic_error("Missing pinned file set");
  auto lease = std::move(lease_);
  auto reader = std::move(reader_);
  deadline.Check();
  if (!check) throw std::invalid_argument("Missing snapshot verifier");

  auto table = Table(pinned_.manifest);
  const auto start = detail::EncodeTable(source_, table).size();
  auto file = detail::StartStream(lease, source_);
  const auto payload = Payload(file.Get(), start, *reader, table, limit_, deadline);

  // GetFile has checked every component without following links. The
  // directory remains immutable until the application's last read.
  deadline.Check();
  check(pinned_.directory, pinned_.manifest);
  deadline.Check();

  const auto header = detail::EncodeTable(source_, table);
  if (header.size() != start) throw std::logic_error("Snapshot table changed size");
  CheckDriver(storage::WriteAt(file.Get(), 0, header));
  CheckDriver(storage::SyncFile(file.Get()));
  CheckDriver(file.CloseWriter());

  const auto copy = detail::ReadStream(lease, source_);
  reader.reset();
  const auto marker = Inspect(copy, table, header, payload, deadline);
  deadline.Check();
  detail::PublishMarker(spool_ / source_.job, detail::EncodeMarker(source_, marker));
}

Plan FileArchive::Prepare(const fs::path& spool, const Source& source, Budget budget, uint64_t captured_ms,
                          Protection protection, Deadline deadline) {
  deadline.Check();
  const auto stream = detail::ReadyStream(spool, source);
  const auto marker = detail::DecodeMarker(source, stream.marker);
  Plan plan{source, std::string(protection.reference), captured_ms, marker.cut, marker.length, {}};
  plan.Check();
  if (stream.size != marker.length) throw std::runtime_error("Wrong snapshot stream length");
  std::string buffer;
  const auto read = [&](uint64_t offset, size_t size) -> std::string_view {
    deadline.Check();
    buffer.resize(size);
    CheckDriver(storage::ReadAt(stream.file.Get(), static_cast<off_t>(offset), buffer));
    return buffer;
  };
  (void)detail::DecodeTable(source, marker.cut, read(0, marker.length - marker.cut.payload_bytes));
  return detail::PrepareStream(spool, std::move(plan), {read, marker.digest}, budget, protection, deadline);
}

}  // namespace quorumkit::backup
