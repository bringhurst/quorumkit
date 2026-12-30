// Read the entire recording before reporting success. An I/O failure can
// cut off evidence even when the last complete line looks like an ending.
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "quorumkit/history.hpp"

namespace {
std::string Read() {
  std::string input;
  char block[8192];
  do {
    std::cin.read(block, sizeof(block));
    input.append(block, static_cast<size_t>(std::cin.gcount()));
  } while (std::cin);

  if (std::cin.bad() || !std::cin.eof()) {
    throw std::runtime_error("could not read the recording");
  }
  return input;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 1) {
    const bool help = argc == 2 && std::string_view(argv[1]) == "--help";
    (help ? std::cout : std::cerr) << "Usage: quorumkit-check-history < recording\n"
                                      "Start at event 1 with open, owners or copies. Finish with a numbered end.\n";
    return help ? 0 : 3;
  }

  try {
    const auto report = quorumkit::history::CheckHistory(Read());
    std::cout << report.message << '\n';
    return static_cast<int>(report.finding);
  } catch (const std::exception& error) {
    std::cerr << "quorumkit-check-history: " << error.what() << '\n';
    return 3;
  }
}
