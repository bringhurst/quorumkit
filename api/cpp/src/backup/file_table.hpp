// A file table precedes the payloads in one ordered archive stream.
// Every file has a length, including the empty ones. No file can name
// bytes from another snapshot or from outside this job.
#pragma once

#include "quorumkit/braft/snapshot_manifest.hpp"
#include "record.hpp"

namespace quorumkit::backup::detail {

struct FileTable {
  braft::SnapshotManifest snapshot;
  std::vector<uint64_t> lengths;
  Digest payload;
};

// The braft transfer encoder checks names and the directory budget.
// Preserve the optional local source flag separately from the wire data.
std::string EncodeTable(const Source& source, const FileTable& table);
FileTable DecodeTable(const Source& source, const FileCut& cut, std::string_view bytes);

// The marker binds the job and its cut to one complete unprotected
// stream. Remote recovery uses the independent, protected manifest.
struct FileMarker {
  FileCut cut;
  uint64_t length;
  Digest digest;
};

std::string EncodeMarker(const Source& source, const FileMarker& marker);
FileMarker DecodeMarker(const Source& source, std::string_view bytes);

}  // namespace quorumkit::backup::detail
