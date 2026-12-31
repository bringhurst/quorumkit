// Which application accepts this image? A trusted local program reads
// the state and saved results on stdin. Only a zero exit accepts them.
#pragma once

#include "receipt.hpp"

namespace quorumkit::backup::worker {

// Borrow the bytes for one invocation. The worker never includes them
// in its command line, the application input or the diagnostic stream.
class RecoveryKey final {
 public:
  RecoveryKey(std::string_view reference, const char* file);
  ~RecoveryKey();
  RecoveryKey(const RecoveryKey&) = delete;
  RecoveryKey& operator=(const RecoveryKey&) = delete;

  Protection Borrow() const { return {reference_, bytes_}; }

 private:
  std::string reference_;
  std::array<unsigned char, 32> bytes_{};
};

CheckApplication CheckWith(std::filesystem::path program, Deadline deadline);

}  // namespace quorumkit::backup::worker
