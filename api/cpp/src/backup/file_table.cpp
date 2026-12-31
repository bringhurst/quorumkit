// Does the file before the empty one own the next byte? Walk the
// manifest in order and require lengths to cover the payload exactly.
#include "file_table.hpp"

#include <set>

#include "../raft/snapshot_index.hpp"
#include "snapshot_names.hpp"

namespace quorumkit::backup::detail {
namespace {

using bytes::InvalidPacket;
using bytes::Reader;
using bytes::Writer;

static_assert(braft::kMaxSnapshotFiles == 4096);
static_assert(braft::kMaxSnapshotManifestBytes + 9 * braft::kMaxSnapshotFiles + 4096 < kFileMapping);

void Identify(Writer& out, const Source& source) {
  out.Bytes(source.instance);
  out.Bytes(source.job);
  out.Bytes(source.group);
  out.Bytes(source.format);
}

void Match(Reader& in, const Source& source) {
  if (in.Bytes(128) != source.instance || in.Bytes(128) != source.job || in.Bytes(256) != source.group ||
      in.Bytes(256) != source.format) {
    throw InvalidPacket();
  }
}

// An otherwise legal filename cannot also serve as a parent directory.
// Check both orders and the names reserved for publishing the metadata.
void CheckNames(const braft::SnapshotManifest& snapshot) {
  std::set<std::string_view> files;
  for (const auto& file : snapshot.files) {
    if (file.source == braft::FileSource::kReference) throw InvalidPacket();
    files.insert(file.name);
  }
  for (auto path : files) {
    for (auto end = path.find('/'); end != path.npos; end = path.find('/', end + 1)) {
      const auto parent = path.substr(0, end);
      if (files.contains(parent) || !braft::detail::ValidSnapshotPayloadName(parent)) throw InvalidPacket();
    }
  }
}

}  // namespace

std::string EncodeTable(const Source& source, const FileTable& table) {
  const auto& snapshot = table.snapshot;
  std::string metadata;
  if (snapshot.files.size() != table.lengths.size() || !raft::detail::ValidSnapshotIndex(snapshot.index) ||
      braft::EncodeRemoteSnapshotManifest(snapshot, metadata)) {
    throw InvalidPacket();
  }
  CheckNames(snapshot);

  Writer out;
  out.data = "QKBF\x01";
  Identify(out, source);
  out.Bytes(metadata);
  WriteDigest(out, table.payload);
  for (size_t i = 0; i < table.lengths.size(); ++i) {
    out.Byte(snapshot.files[i].source.has_value());
    out.Long(table.lengths[i]);
  }
  if (out.data.size() > kFileMapping) throw InvalidPacket();
  return std::move(out.data);
}

FileTable DecodeTable(const Source& source, const FileCut& cut, std::string_view bytes) {
  if (bytes.size() > kFileMapping || !bytes.starts_with("QKBF\x01") || Hash(bytes) != cut.mapping) {
    throw InvalidPacket();
  }
  Reader in{bytes.substr(5)};
  Match(in, source);
  const auto metadata = in.Bytes(braft::kMaxSnapshotManifestBytes);
  FileTable result{};
  auto& snapshot = result.snapshot;
  if (braft::DecodeRemoteSnapshotManifest(metadata, snapshot) || snapshot.files.size() != cut.files ||
      static_cast<uint64_t>(snapshot.index) != cut.index || static_cast<uint64_t>(snapshot.term) != cut.term) {
    throw InvalidPacket();
  }

  result.payload = ReadDigest(in);
  auto remaining = cut.payload_bytes;
  for (auto& file : snapshot.files) {
    const auto type = in.Byte();
    if (type > 1) throw InvalidPacket();
    if (type == 1) file.source = braft::FileSource::kLocal;
    const auto size = in.Number();
    if (size > remaining) throw InvalidPacket();
    remaining -= size;
    result.lengths.push_back(size);
  }
  in.End();

  // Re-encoding also rejects unknown metadata fields that the braft
  // wire decoder can ignore. A restore needs our exact archive format.
  if (remaining || EncodeTable(source, result) != bytes) throw InvalidPacket();
  return result;
}

std::string EncodeMarker(const Source& source, const FileMarker& marker) {
  raft::peer::Writer out;
  out.data = "QKJF\x01";
  Identify(out, source);
  WriteCut(out, marker.cut);
  out.Long(marker.length);
  WriteDigest(out, marker.digest);
  WriteDigest(out, Hash(out.data));
  return std::move(out.data);
}

FileMarker DecodeMarker(const Source& source, std::string_view bytes) {
  if (!bytes.starts_with("QKJF\x01")) throw InvalidPacket();
  raft::peer::Reader in{bytes.substr(5)};
  Match(in, source);
  FileMarker marker{std::get<FileCut>(ReadCut(in, "braft-files")), in.Number(), ReadDigest(in)};
  if (EncodeMarker(source, marker) != bytes) throw InvalidPacket();
  return marker;
}

}  // namespace quorumkit::backup::detail
