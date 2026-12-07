# Testing

The Lean build checks the Raft rules. The native tests check calls across the
C ABI and through the C++ wrapper.

The QuorumKit simulator runs the C++ driver with virtual time and an ordered
queue of packets and replies. The seed chooses delays and election jitter.
The harness controls which replicas can talk to each other. A restart drops
the driver's memory, creates a new driver, and opens the same files. The run
checks that all replicas agree on applied entries at the same log index.

The simulator uses the real braft disk codecs and filesystem. It adds a
partial record header after stopping a replica and checks that recovery
trims it. It does not model which writes survive a power loss. It does not
run brpc. Separate loopback tests exercise stock braft interoperability with
binary append attachments, snapshot transfer, leadership transfer, voter
changes, and disk handoff.
