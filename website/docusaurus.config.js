const { navigation } = require('./navigation')

/** @type {import('@docusaurus/types').Config} */
module.exports = {
  title: 'QuorumKit',
  favicon: 'favicon.svg',
  url: 'https://quorumkit.org',
  baseUrl: '/',
  organizationName: 'bringhurst',
  projectName: 'quorumkit',
  onBrokenLinks: 'throw',
  markdown: { mermaid: true, hooks: { onBrokenMarkdownLinks: 'throw' } },
  themes: ['@docusaurus/theme-mermaid'],
  presets: [
    [
      'classic',
      {
        docs: { sidebarPath: require.resolve('./sidebars.js') },
        theme: { customCss: require.resolve('./src/bookmarks.css') },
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
        ...navigation(),
        { type: 'docSidebar', docsPluginId: 'braft', sidebarId: 'braftSidebar', label: 'braft' },
        { href: 'https://github.com/bringhurst/quorumkit', label: 'GitHub', position: 'right' },
      ],
    },
  },
}
