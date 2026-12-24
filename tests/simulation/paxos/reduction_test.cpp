#include <ostream>
#include <stdexcept>
#include <string>

#include "simulation.hpp"
#include "workload.hpp"

namespace quorumkit::paxos::test {

// Can the reducer leave just a submit and its premature receipt? Link
// the same CLI to a broken till that prints before it saves the order.
// Removing the order changes the failure, so that reduction must fail.
void Run(Journal& journal, uint64_t seed, std::ostream& trace) {
  Workload workload(journal, seed);
  std::string order;
  while (workload.Tick()) {
    switch (workload.Action()) {
      case 0:
        order = workload.Order();
        journal.Expect("event submit " + Hex(order));
        break;
      case 1:
        (void)workload.Order();
        journal.Expect("event print");
        if (order.empty()) {
          throw std::runtime_error("Missing order");
        }
        throw std::runtime_error("Printed before saving");
      default:
        trace << "idle\n";
    }
  }
  journal.Finish();
}

}  // namespace quorumkit::paxos::test
