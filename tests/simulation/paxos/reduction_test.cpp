#include <ostream>
#include <stdexcept>
#include <string>

#include "simulation.hpp"
#include "workload.hpp"

namespace quorumkit::paxos::test {

// Can the reducer leave just a submit and its premature receipt? Link
// the same CLI to a broken desk that prints before it saves the command.
// Removing the command changes the failure, so that reduction must fail.
void Run(Journal& journal, uint64_t seed, std::ostream& trace) {
  Workload workload(journal, seed);
  std::string command;
  while (workload.Tick()) {
    switch (workload.Action()) {
      case 0:
        command = workload.Command();
        journal.Expect("event submit " + Hex(command));
        break;
      case 1:
        (void)workload.Command();
        journal.Expect("event print");
        if (command.empty()) {
          throw std::runtime_error("Missing command");
        }
        throw std::runtime_error("Printed before saving");
      default:
        trace << "idle\n";
    }
  }
  journal.Finish();
}

}  // namespace quorumkit::paxos::test
