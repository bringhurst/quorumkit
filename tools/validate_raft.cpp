// How can the operator check the saved results without opening a voter?
// Give the decoder the cut and the state. Keep the store out of the child.
#include "validate_raft.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <vector>

#include "storage/file.hpp"

namespace quorumkit::tools {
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

}  // namespace

Validation ValidateRaft(const std::filesystem::path& program, const raft::peer::ImageView& view,
                        std::chrono::steady_clock::time_point end) {
  if (!program.is_absolute()) throw std::invalid_argument("Use the absolute path to the application checker");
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
  const auto wait = std::chrono::ceil<std::chrono::seconds>(end - std::chrono::steady_clock::now()).count();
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

  if (!WIFEXITED(status) || std::chrono::steady_clock::now() >= end) return Validation::kUnavailable;
  if (WEXITSTATUS(status) == 1) return Validation::kRejected;
  if (WEXITSTATUS(status) == 2) return Validation::kIncomplete;
  if (write_error || close_error || WEXITSTATUS(status) != 0) return Validation::kUnavailable;
  return Validation::kAccepted;
}

}  // namespace quorumkit::tools
