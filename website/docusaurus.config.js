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
      },
    ],
  ],
  themeConfig: {
    navbar: {
      title: 'QuorumKit',
      items: [
        { type: 'docSidebar', sidebarId: 'docsSidebar', label: 'Docs' },
        { to: '/compat/braft/', label: 'Compatibility adapters' },
        { href: 'https://github.com/bringhurst/quorumkit', label: 'GitHub', position: 'right' },
      ],
    },
  },
}
