// Keep the site's recovery material out of the application checker.
// Give the checker only the approved metadata and the application bytes.
#include "application.hpp"

#include <fcntl.h>
#include <openssl/crypto.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>

namespace quorumkit::backup::worker {
namespace {

using storage::File;
using storage::SysError;

void Roster(std::vector<std::string>& fields, const std::vector<std::string>& peers) {
  fields.push_back(std::to_string(peers.size()));
  fields.insert(fields.end(), peers.begin(), peers.end());
}

// Preserve both voter lists and the original order, even for a joint cut.
// Each name occupies one argument. Never parse names through a shell.
std::vector<std::string> Arguments(const std::filesystem::path& program, const raft::peer::ImageView& view) {
  const auto& cut = view.snapshot.position;
  std::vector<std::string> fields{program.string(), "check-raft-v1",          view.group,
                                  view.format,      std::to_string(cut.term), std::to_string(cut.index)};
  Roster(fields, view.snapshot.voters.peers);
  Roster(fields, view.snapshot.voters.old_peers);
  return fields;
}

void Check(const std::filesystem::path& program, const raft::peer::ImageView& view, Deadline deadline) {
  auto fields = Arguments(program, view);
  std::vector<char*> args;
  for (auto& text : fields) args.push_back(text.data());
  args.push_back(nullptr);

  int pipe_fds[2];
  if (pipe(pipe_fds) < 0) throw std::system_error(SysError());
  File input(pipe_fds[0]);
  File output(pipe_fds[1]);
  File quiet(open("/dev/null", O_WRONLY | O_CLOEXEC));
  if (input.Get() <= STDERR_FILENO || quiet.Get() < 0) throw std::runtime_error("Cannot open checker descriptors");

  // This is a separate single-threaded worker. Prepare all storage before
  // fork. An exec failure must never unwind through the parent's leases.
  deadline.Check();
  const auto wait = std::chrono::ceil<std::chrono::seconds>(deadline.end - Deadline::Clock::now()).count();
  if (wait <= 0 || wait > 86400) throw std::runtime_error("No time for application check");
  const auto child = fork();
  if (child < 0) throw std::system_error(SysError());
  if (child == 0) {
    if (dup2(input.Get(), STDIN_FILENO) < 0 || dup2(quiet.Get(), STDOUT_FILENO) < 0 ||
        dup2(quiet.Get(), STDERR_FILENO) < 0) {
      _exit(126);
    }
    close(input.Get());
    close(output.Get());
    alarm(static_cast<unsigned>(wait));
    execv(args.front(), args.data());
    _exit(127);
  }

  // Close both ends in order. A checker that refuses early can break
  // the pipe. Reap it before reporting either failure to the caller.
  input = File(-1);
  const auto write_error = storage::WriteAll(output.Get(), view.state);
  const auto close_error = output.CloseWriter();
  int status;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) throw std::system_error(SysError());
  }
  deadline.Check();
  if (write_error || close_error || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    throw std::runtime_error("Application check failed");
  }
}

}  // namespace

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
  return
      [program = std::move(program), deadline](const raft::peer::ImageView& view) { Check(program, view, deadline); };
}

}  // namespace quorumkit::backup::worker
