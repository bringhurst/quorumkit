module.exports = {
  docsSidebar: [
    'index',
    {
      type: 'category',
      label: 'Run your first replica',
      collapsed: false,
      items: [
        'how-to/build-and-test',
        'tutorials/first-replica',
        'explanation/architecture-overview',
      ],
    },
    {
      type: 'category',
      label: 'Run the shop in Java',
      items: [
        'java/first-order',
        'java/lost-leader',
        'java/restart',
        'java/cover',
        'java/printer',
      ],
    },
    {
      type: 'category',
      label: 'Build a service',
      items: [
        'reference/library',
        'reference/storage',
        'reference/replication',
        'reference/reads',
        'recipes/versioned-value',
        'recipes/fenced-work',
        'reference/transitions',
      ],
    },
    {
      type: 'category',
      label: 'Test and ship',
      items: [
        'explanation/testing-architecture',
        { type: 'link', label: 'Replay a failure', href: '/compat/braft/simulation' },
        'benchmarks',
        'how-to/package',
      ],
    },
    {
      type: 'category',
      label: 'Raft by example',
      link: { type: 'doc', id: 'explanation/raft-proof-guide' },
      items: [
        'explanation/first-vote',
        'explanation/elections',
        'explanation/log-matching',
        'explanation/commit',
        'explanation/crash-cuts',
        'explanation/snapshots',
        'explanation/changing-voters',
        'explanation/voter-recovery',
        'explanation/client-history',
        'explanation/fresh-reads',
        'explanation/leases',
        'explanation/reading-list',
      ],
    },
    { type: 'link', label: 'Use braft', href: '/compat/braft/' },
  ],
}
