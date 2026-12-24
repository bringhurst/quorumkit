/** @type {import('@docusaurus/types').Config} */
module.exports = {
  title: 'QuorumKit',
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
          activeBaseRegex: '^/docs/($|tutorials/|how-to/build-and-test|explanation/architecture-overview)',
        },
        { to: '/docs/java/first-order', label: 'Java', activeBaseRegex: '^/docs/java/' },
        { to: '/docs/reference/library', label: 'Driver', activeBaseRegex: '^/docs/(reference|recipes)/' },
        {
          to: '/docs/explanation/testing-architecture',
          label: 'Test and ship',
          activeBaseRegex: '^/docs/(explanation/testing-architecture|benchmarks|how-to/package)',
        },
        {
          to: '/docs/explanation/raft-proof-guide',
          label: 'Raft by example',
          activeBaseRegex: '^/docs/explanation/(?!architecture-overview|testing-architecture)',
        },
        { type: 'docSidebar', docsPluginId: 'braft', sidebarId: 'braftSidebar', label: 'braft' },
        { href: 'https://github.com/bringhurst/quorumkit', label: 'GitHub', position: 'right' },
      ],
    },
  },
}
