module.exports = {
  braftSidebar: [
    'index',
    'coverage',
    'simulation',
    'handoff',
    {
      type: 'category',
      label: 'Run a cluster',
      items: ['live', 'routing', 'administration', 'storage', 'snapshots', 'image-backend'],
    },
    {
      type: 'category',
      label: 'Keep the braft C++ API',
      items: ['shim', 'node', 'node-options', 'stores', 'node-snapshots', 'copy', 'files', 'bootstrap'],
    },
    { type: 'link', label: 'Native driver', href: '/docs/reference/library' },
    { type: 'link', label: 'Raft by example', href: '/docs/explanation/raft-proof-guide' },
  ],
}
