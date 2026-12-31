// What survives a worker crash? The image and its marker use separate
// publications. Only the protocol reader can check the pair together.
#pragma once

#include "queue.hpp"

namespace quorumkit::backup::detail {

// Hold this lease across the pin, private write, read-back and ready marker.
storage::File ReserveRecord(const std::filesystem::path& spool, const Source& source, Budget budget, size_t maximum);
void WriteRecord(const std::filesystem::path& spool, const Source& source, const storage::File& lease,
                 std::string_view record);
std::string ReadRecord(const std::filesystem::path& directory, size_t maximum);
void PublishMarker(const std::filesystem::path& directory, std::string_view marker);

struct Detached {
  std::string record;
  std::string marker;
};

// A braft file set can exceed the four-byte length of a single image.
// Use its checked marker and the size of the pinned regular file instead.
struct OpenStream {
  storage::File file;
  uint64_t size;
  std::string marker;
};
storage::File StartStream(const storage::File& lease, const Source& source);
OpenStream ReadStream(const storage::File& lease, const Source& source);
OpenStream ReadyStream(const std::filesystem::path& spool, const Source& source);

// Both strings are private copies. Check the marker against the original
// enrollment and the complete record before using the application state.
std::optional<Detached> OpenRecord(const std::filesystem::path& spool, const Source& source, size_t maximum);

}  // namespace quorumkit::backup::detail
