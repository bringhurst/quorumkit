// Keep the site's recovery material out of the application checker.
// Give the checker only the approved metadata and the application bytes.
#include "application.hpp"

#include <fcntl.h>
#include <openssl/crypto.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../validate_raft.hpp"

namespace quorumkit::backup::worker {

using storage::File;
using storage::SysError;

RecoveryKey::RecoveryKey(std::string_view reference, const char* file) : reference_(reference) {
  File key(open(file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (key.Get() < 0) throw std::system_error(SysError());
  struct stat info{};
  if (fstat(key.Get(), &info) < 0) throw std::system_error(SysError());
  if (!S_ISREG(info.st_mode) || info.st_uid != geteuid() || info.st_nlink != 1 || (info.st_mode & 0077) ||
      info.st_size != static_cast<off_t>(bytes_.size())) {
    throw std::invalid_argument("Expected a private 32-byte recovery key file");
  }

  // A constructor failure skips the destructor. Clear any short read.
  if (auto error = storage::ReadAt(key.Get(), 0, {reinterpret_cast<char*>(bytes_.data()), bytes_.size()})) {
    OPENSSL_cleanse(bytes_.data(), bytes_.size());
    throw std::system_error(error);
  }
}

RecoveryKey::~RecoveryKey() { OPENSSL_cleanse(bytes_.data(), bytes_.size()); }

CheckApplication CheckWith(std::filesystem::path program, Deadline deadline) {
  if (!program.is_absolute()) throw std::invalid_argument("Use the absolute path to the application checker");
  return [program = std::move(program), deadline](const raft::peer::ImageView& view) {
    deadline.Check();
    const auto result = tools::ValidateRaft(program, view, deadline.end);
    deadline.Check();
    if (result != tools::Validation::kAccepted) throw std::runtime_error("Application check failed");
  };
}

}  // namespace quorumkit::backup::worker
