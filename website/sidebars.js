// Give each lesson one home. Link to it from the other guides.
function section(label, items, id) {
  const category = { type: 'category', label, items }

  if (id) category.link = { type: 'doc', id }
  return category
}

const raft = section('Raft', [
  section('Examples', [
    'raft/processes',
    'raft/last-update',
    'raft/freeze',
    'raft/backup',
    'raft/recover-book',
    'raft/first-vote',
    'raft/vote',
    'java/lost-leader',
    'java/restart',
    'java/snapshot-age',
    'java/membership',
    'raft/acknowledge',
    'raft/python-replay',
    'raft/rust-replay',
    section('Host maintenance', [
      'java/groups',
      'java/placement',
      'java/fleet',
      'java/learner',
      'java/move',
      'java/window',
      'java/review',
    ]),
  ]),
  section('Driver reference', [
    'raft/architecture-overview',
    'reference/library',
    'reference/storage',
    'reference/replication',
    'reference/reads',
    'reference/transitions',
  ]),
  section('Coordination', [
    'recipes/versioned-value',
    'java/cover',
    'recipes/fenced-work',
    'java/printer',
  ]),
  section('Proofs', [
    'raft/elections',
    'raft/log-matching',
    'raft/commit',

    'raft/crash-cuts',
    'raft/snapshots',
    'raft/changing-voters',
    'raft/voter-recovery',

    'raft/client-history',
    'raft/fresh-reads',
    'raft/leases',
  ], 'raft/raft-proof-guide'),
], 'raft/index')

const paxos = section('Paxos', [
  section('Examples', [
    'paxos/takeover',
    'java/cashiers',
    'java/balance',
    'java/retry',
    'java/checkpoint',
    'java/grid',
    'java/fast',
    'java/ring',
  ]),
  section('Variants', ['paxos/grid', 'paxos/fast', 'paxos/ring']),
  'paxos/power',
  section('Proofs', ['paxos/agreement', 'paxos/log', 'paxos/checkpoint']),
], 'paxos/index')

const abd = section('ABD', [
  section('Examples', ['abd/c', 'abd/cpp', 'java/sign', 'java/writers', 'java/doors', 'abd/python', 'abd/rust']),
  'abd/history',
], 'abd/index')

const zab = section('Zab', [], 'zab/index')

const bpcon = section('BPCon', [
  section('Examples', ['bpcon/receipt', 'java/verify', 'java/notebook', 'bpcon/replay']),
  section('Proofs', ['protocols/pcon', 'protocols/bpcon']),
], 'bpcon/index')

const swim = section('SWIM', [
  'swim/reports',
  'swim/gossip',
  'swim/detector',
  'swim/delays',
  'swim/pace',
  'swim/confirm',
  'swim/buddy',
  'swim/wire',
  section('Examples', ['swim/c', 'swim/cpp', 'java/probe', 'swim/python', 'swim/rust']),
], 'swim/index')

const together = section('Combining protocols', [
  'java/two-tills',
  'java/lost-receipt',
  section('Distributed storage', [
    'storage/terms',
    'storage/ring',
    'storage/sharding',
    'storage/routes',
    'storage/transfer',
    'storage/seal',
    'storage/stream',
    'storage/decision',
    'storage/stores',
    'storage/exchange',
    'storage/recordings',
    'storage/readings',
    'storage/election',
    'storage/lost-reply',
    'storage/evidence',
  ], 'storage/receipts'),
  'java/checkout',
  'java/missed-probes',
  'java/power-cut',
  'java/printer-directory',
  'java/reuse-port',
  'java/telemetry',
], 'recipes/combining-protocols')

module.exports = {
  docsSidebar: [
    'index',
    section('Language APIs', [
      'api/c',
      'tutorials/first-replica',
      'java/correction',
      'raft/python',
      'raft/rust',
    ], 'api/index'),
    section('Protocol guides', [raft, paxos, abd, zab, bpcon, swim, together], 'guides'),
    section('Build and test', [
      'explanation/testing-architecture',
      'benchmarks',
      'how-to/package',
      'how-to/contribute',
    ], 'how-to/build-and-test'),
    section('Compare protocols', [
      'protocols/quorums',
      'protocols/logs',
      'raft/reading-list',
      'protocols/paxos',
      'protocols/paxos/hilbert-paxos',
      'protocols/faults',
      'protocols/membership',
      'protocols/termination',
    ], 'protocols/index'),
    { type: 'link', label: 'braft adapter', href: '/compat/braft/' },
  ],
}
