/** @type {import('@docusaurus/types').Config} */
module.exports = {
  title: 'QuorumKit',
  favicon: 'favicon.svg',
  url: 'https://quorumkit.org',
  baseUrl: '/',
  organizationName: 'bringhurst',
  projectName: 'quorumkit',
  onBrokenLinks: 'throw',
  markdown: { hooks: { onBrokenMarkdownLinks: 'throw' } },
  presets: [
    [
      'classic',
      {
        docs: { sidebarPath: require.resolve('./sidebars.js') },
        blog: false,
      },
    ],
  ],
  plugins: [
    [
      '@docusaurus/plugin-content-docs',
      {
        id: 'braft',
        path: '../compat/braft/docs',
        routeBasePath: 'compat/braft',
        sidebarPath: require.resolve('./braft-sidebars.js'),
      },
    ],
  ],
  themeConfig: {
    prism: { additionalLanguages: ['java'] },
    navbar: {
      title: 'QuorumKit',
      items: [
        {
          to: '/docs/',
          label: 'Start here',
          activeBaseRegex: '^/docs/?$',
        },
        {
          to: '/docs/api',
          label: 'APIs',
          activeBaseRegex: '^/docs/(api|java/|tutorials/|raft/(python|rust))',
        },
        { to: '/docs/reference/library', label: 'Build a service', activeBaseRegex: '^/docs/(reference|recipes)/' },
        {
          to: '/docs/explanation/testing-architecture',
          label: 'Test and ship',
          activeBaseRegex: '^/docs/(explanation/testing-architecture|benchmarks|how-to/)',
        },
        { to: '/docs/paxos', label: 'Paxos', activeBaseRegex: '^/docs/paxos' },
        {
          to: '/docs/raft',
          label: 'Raft',
          activeBaseRegex: '^/docs/(raft(?!/(python|rust))|explanation/(?!testing-architecture))',
        },
        {
          to: '/docs/protocols',
          label: 'Protocols',
          activeBaseRegex: '^/docs/protocols',
        },
        { type: 'docSidebar', docsPluginId: 'braft', sidebarId: 'braftSidebar', label: 'braft' },
        { href: 'https://github.com/bringhurst/quorumkit', label: 'GitHub', position: 'right' },
      ],
    },
  },
}
