// Give each lesson one home. Link to it from the other paths through the shop.
function section(label, items, id) {
  const category = { type: 'category', label, items }

  if (id) category.link = { type: 'doc', id }
  return category
}

const raft = section('Raft', [
  section('Examples', [
    'raft/vote',
    'raft/processes',
    'raft/python-replay',
    'raft/rust-replay',
    'java/lost-leader',
    'java/restart',
  ]),
  section('Driver', [
    'reference/library',
    'reference/storage',
    'reference/replication',
    'reference/reads',
    'reference/transitions',
  ]),
  section('Elections and replication', [
    'raft/architecture-overview',
    'raft/first-vote',
    'raft/elections',
    'raft/log-matching',
    'raft/commit',
  ]),
  section('Recovery and membership', [
    'raft/crash-cuts',
    'raft/snapshots',
    'raft/changing-voters',
    'raft/voter-recovery',
  ]),
  section('Reads and receipts', ['raft/client-history', 'raft/fresh-reads', 'raft/leases']),
  section('Proofs', ['raft/raft-proof-guide', 'raft/reading-list']),
], 'raft/index')

const paxos = section('Paxos', [
  section('Examples', [
    'paxos/shop',
    'java/cashiers',
    'java/balance',
    'java/checkpoint',
  ]),
  section('Variants', ['paxos/grid', 'java/grid', 'paxos/fast', 'java/fast', 'paxos/ring', 'java/ring']),
  section('Proofs', ['paxos/agreement', 'paxos/log', 'paxos/checkpoint']),
  'paxos/power',
], 'paxos/index')

const abd = section('ABD', [
  section('Examples', ['abd/c', 'abd/cpp', 'java/sign', 'java/writers', 'java/doors', 'abd/python', 'abd/rust']),
  'abd/history',
], 'abd/index')

const bpcon = section('BPCon', [
  section('Examples', ['bpcon/receipt', 'java/verify', 'java/notebook']),
  section('Proofs', ['protocols/pcon', 'protocols/bpcon']),
  'bpcon/replay',
], 'bpcon/index')

module.exports = {
  docsSidebar: [
    'index',
    section('Language APIs', [
      'api/c',
      'tutorials/first-replica',
      'java/first-order',
      'raft/python',
      'raft/rust',
    ], 'api/index'),
    section('Protocol guides', [raft, paxos, abd, bpcon], 'guides'),
    section('Applications', [
      section('Orders and receipts', ['java/two-tills', 'java/lost-receipt', 'recipes/versioned-value', 'java/retry']),
      section('Coordination', ['java/cover', 'recipes/fenced-work', 'java/printer']),
      'java/checkout',
      'java/telemetry',
    ], 'applications'),
    section('Build and test', [
      'explanation/testing-architecture',
      'benchmarks',
      'how-to/package',
    ], 'how-to/build-and-test'),
    section('Compare protocols', [
      'protocols/quorums',
      'protocols/logs',
      'protocols/paxos',
      'protocols/paxos/hilbert-paxos',
      'protocols/faults',
      'protocols/membership',
      'protocols/termination',
    ], 'protocols/index'),
    { type: 'link', label: 'braft adapter', href: '/compat/braft/' },
  ],
}
