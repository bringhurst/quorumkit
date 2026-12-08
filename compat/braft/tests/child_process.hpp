#pragma once

#include <spawn.h>
#include <sys/wait.h>
#ifdef __APPLE__
#include <crt_externs.h>
#else
extern char** environ;
#endif

#include <cerrno>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace quorumkit::braft::test {

inline void RunChild(const char* binary, std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), binary);
  std::vector<char*> args;
  args.reserve(arguments.size() + 1);
  for (auto& argument : arguments) {
    args.push_back(argument.data());
  }

  args.push_back(nullptr);
#ifdef __APPLE__
  char** environment = *_NSGetEnviron();
#else
  char** environment = environ;
#endif
  pid_t child = 0;
  if (const int error = posix_spawn(&child, binary, nullptr, nullptr, args.data(), environment); error != 0) {
    throw std::system_error(error, std::generic_category(), binary);
  }

  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);

  if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    const int wait_error = errno;
    std::ostringstream message;
    for (const auto& argument : arguments) {
      message << argument << ' ';
    }

    if (waited != child) {
      message << "waitpid: " << std::generic_category().message(wait_error);
    } else if (WIFSIGNALED(status)) {
      message << "signal " << WTERMSIG(status);
    } else {
      message << "wait status " << status;
    }

    throw std::runtime_error(message.str());
  }
}

}  // namespace quorumkit::braft::test
