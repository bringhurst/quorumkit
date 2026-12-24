#include <cstdint>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "minimize.hpp"
#include "simulation.hpp"

namespace quorumkit::paxos::test {
namespace {

// Can a second process reproduce a lost vote without knowing how we drew
// a single random number? Record once, then drive a fresh group from the
// file. A new build can try the file even if the source revision changed.
constexpr auto kFormat = "QuorumKit.Paxos 1";
constexpr auto kUsage = "Usage: paxos_simulation [[SEED] [--record FILE] | --replay FILE | --minimize FILE] [--trace]";

struct Options {
  std::optional<uint64_t> seed;
  std::string record;
  std::string replay;
  bool trace = false;
  bool minimize = false;
};

Options Parse(int argc, char** argv) {
  Options result;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--trace") {
      result.trace = true;
    } else if (arg == "--record" || arg == "--replay" || arg == "--minimize") {
      if (!result.record.empty() || !result.replay.empty() || ++i == argc || !*argv[i]) {
        throw std::invalid_argument(kUsage);
      }
      result.minimize = arg == "--minimize";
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

std::optional<std::string> Attempt(Journal& journal, uint64_t seed, std::ostream& trace) {
  try {
    Run(journal, seed, trace);
    return std::nullopt;
  } catch (const Mismatch&) {
    throw;
  } catch (const std::exception& error) {
    journal.Expect("failure " + std::string(error.what()));
    journal.Finish();
    return error.what();
  }
}

uint64_t ReadSeed(Journal& journal) {
  journal.Expect(kFormat);
  const auto source = journal.Take("source ");
  if (source.empty()) {
    throw Mismatch("Missing source revision");
  }
  return journal.TakeNumber("seed ");
}

std::optional<std::string> Replay(const Lines& lines, std::ostream& trace) {
  Journal journal(lines);
  return Attempt(journal, ReadSeed(journal), trace);
}

void Header(Journal& journal, uint64_t seed) {
  journal.Expect(kFormat);
  journal.Expect("source " QUORUMKIT_SOURCE);
  journal.Expect("seed " + std::to_string(seed));
}

void Minimize(const std::string& path, const char* program) {
  auto best = Load(path);
  std::ostringstream original;
  Journal input(best);
  const auto seed = ReadSeed(input);
  const auto failure = Attempt(input, seed, original);
  if (!failure) {
    throw std::invalid_argument("Cannot minimize a passing schedule");
  }

  Script script(best);
  script.Reduce([&](const Lines& inputs) {
    Lines candidate;
    Journal journal(inputs, &candidate);
    Header(journal, seed);
    std::ostringstream trace;
    try {
      if (Attempt(journal, seed, trace) == failure && candidate.size() <= best.size()) {
        best = std::move(candidate);
        return true;
      }
    } catch (const Mismatch&) {
      // A removed event can change which inputs the next call needs.
    }
    return false;
  });

  std::ostringstream check;
  if (Replay(best, check) != failure) {
    throw Mismatch("Reduction changed the failed assertion");
  }
  const auto output = path + ".min.replay";
  Save(output, best);
  std::cout << *failure << "\nReplay: " << program << " --replay " << output << " --trace\n";
}

void Execute(const Options& options, const char* program) {
  std::ostringstream trace;
  if (options.minimize) {
    Minimize(options.replay, program);
    return;
  }
  if (!options.replay.empty()) {
    if (const auto failure = Replay(Load(options.replay), trace)) {
      std::cerr << trace.str();
      throw std::runtime_error(*failure);
    }
  } else {
    const auto seed = options.seed.value_or(42);
    Lines lines;
    try {
      Journal journal(&lines);
      Header(journal, seed);
      if (const auto failure = Attempt(journal, seed, trace)) {
        throw std::runtime_error(*failure);
      }

      std::ostringstream replay;
      if (Replay(lines, replay) || trace.view() != replay.view()) {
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
