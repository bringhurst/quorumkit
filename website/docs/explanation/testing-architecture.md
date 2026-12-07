# Testing

The Lean build checks the Raft rules. The proof audit rechecks the compiled
declarations and examines their axiom dependencies. The native smoke tests
exercise the C ABI and C++ wrapper.

Host tests need to cover the code that runs outside Lean. Exercise election
timeouts, message delivery, storage errors, restart, and ordered application.
Use a virtual clock and a seeded event queue to replay failures in the same
order. Test storage and transport against the formats used in deployment.

See [Compatibility adapters](/compat/braft/) for the adapter test suite.
