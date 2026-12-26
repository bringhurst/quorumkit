// The sidebar groups lessons by subject. A Java program can appear under
// Raft, ABD or checkout. Light up the same section in the navigation bar.
const { readFileSync, readdirSync } = require('node:fs')
const { join } = require('node:path')
const { docsSidebar } = require('./sidebars')

function pages(item) {
  if (typeof item === 'string') return [item]
  if (item.type === 'link') return []

  const children = item.items.flatMap(pages)
  return item.link ? [item.link.id, ...children] : children
}

// Keep links to published lessons when their place in the tree changes.
function routes(directory) {
  const paths = new Map()

  for (const file of readdirSync(directory, { recursive: true })) {
    if (!/\.mdx?$/.test(file)) continue

    const id = file.replace(/\.mdx?$/, '')
    const source = readFileSync(join(directory, file), 'utf8')
    const slug = source.match(/^slug: (\/\S*)$/m)?.[1] ?? `/${id}`
    paths.set(id, slug)
  }

  return paths
}

function navigation() {
  const paths = routes(join(__dirname, 'docs'))
  const names = { 'api/index': 'APIs', guides: 'Protocols', 'protocols/index': 'Compare' }

  return docsSidebar.filter(item => item.type === 'category').map(section => {
    const id = section.link.id
    const slugs = pages(section).map(page => paths.get(page))

    return {
      to: `/docs${paths.get(id)}`,
      label: names[id] ?? section.label,
      activeBaseRegex: `^/docs(${slugs.join('|')})/?$`,
    }
  })
}

module.exports = { navigation, pages, routes }
