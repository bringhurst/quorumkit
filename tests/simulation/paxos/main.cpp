#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "simulation.hpp"

namespace quorumkit::paxos::test {
namespace {

// Can a second process reproduce a lost vote without knowing how we drew
// a single random number? Record once, then drive a fresh group from the
// file. A new build can try the file even if the source revision changed.
constexpr auto kFormat = "QuorumKit.Paxos 1";
constexpr auto kUsage = "Usage: paxos_simulation [[SEED] [--record FILE] | --replay FILE] [--trace]";

struct Options {
  std::optional<uint64_t> seed;
  std::string record;
  std::string replay;
  bool trace = false;
};

Options Parse(int argc, char** argv) {
  Options result;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--trace") {
      result.trace = true;
    } else if (arg == "--record" || arg == "--replay") {
      if (!result.record.empty() || !result.replay.empty() || ++i == argc || !*argv[i]) {
        throw std::invalid_argument(kUsage);
      }
      (arg == "--record" ? result.record : result.replay) = argv[i];
    } else if (!result.seed) {
      result.seed = Number(arg);
    } else {
      throw std::invalid_argument(kUsage);
    }
  }
  if (result.seed && !result.replay.empty()) {
    throw std::invalid_argument(kUsage);
  }
  return result;
}

Lines Load(const std::string& path) {
  std::ifstream file(path);
  Lines lines;
  std::string line;
  while (std::getline(file, line)) {
    lines.push_back(line);
  }
  if (file.bad() || !file.eof()) {
    throw std::runtime_error("Cannot read " + path);
  }
  return lines;
}

void Save(const std::string& path, const Lines& lines) {
  std::ofstream file(path);
  for (const auto& line : lines) {
    file << line << '\n';
  }
  file.close();
  if (!file) {
    throw std::runtime_error("Cannot write " + path);
  }
}

void Replay(const Lines& lines, std::ostream& trace) {
  Journal journal(lines);
  journal.Expect(kFormat);
  const auto source = journal.Take("source ");
  if (source.empty()) {
    throw Mismatch("Missing source revision");
  }
  const auto seed = journal.TakeNumber("seed ");
  try {
    Run(journal, seed, trace);
  } catch (const Mismatch&) {
    throw;
  } catch (const std::exception& error) {
    journal.Expect("failure " + std::string(error.what()));
    journal.Finish();
    throw;
  }
}

void Record(uint64_t seed, Lines& lines, std::ostream& trace) {
  Journal journal(&lines);
  journal.Expect(kFormat);
  journal.Expect("source " QUORUMKIT_SOURCE);
  journal.Expect("seed " + std::to_string(seed));
  try {
    Run(journal, seed, trace);
  } catch (const std::exception& error) {
    journal.Expect("failure " + std::string(error.what()));
    journal.Finish();
    throw;
  }
}

void Execute(const Options& options, const char* program) {
  std::ostringstream trace;
  if (!options.replay.empty()) {
    Replay(Load(options.replay), trace);
  } else {
    const auto seed = options.seed.value_or(42);
    Lines lines;
    try {
      Record(seed, lines, trace);
      std::ostringstream replay;
      Replay(lines, replay);
      if (trace.view() != replay.view()) {
        throw Mismatch("Replay transcript changed");
      }
    } catch (const std::exception&) {
      const auto path = options.record.empty() ? "paxos-" + std::to_string(seed) + ".replay" : options.record;
      Save(path, lines);
      std::cerr << trace.str() << "Replay: " << program << " --replay " << path << " --trace\n";
      throw;
    }

    if (!options.record.empty()) {
      Save(options.record, lines);
    }
  }
  if (options.trace) {
    std::cout << trace.str();
  }
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main(int argc, char** argv) {
  using quorumkit::paxos::test::Execute;
  using quorumkit::paxos::test::Parse;

  try {
    Execute(Parse(argc, argv), argv[0]);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
