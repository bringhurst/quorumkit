import assert from 'node:assert/strict'
import test from 'node:test'
import { fileURLToPath } from 'node:url'
import braft from '../braft-sidebars.js'
import config from '../docusaurus.config.js'
import navigation from '../navigation.js'
import docs from '../sidebars.js'

const { braftSidebar } = braft
const { docsSidebar } = docs
const { pages, routes } = navigation

for (const [folder, tree] of [['../docs/', docsSidebar], ['../../compat/braft/docs/', braftSidebar]]) {
  test(`each page in ${folder} has one place in the sidebar`, () => {
    const paths = routes(fileURLToPath(new URL(folder, import.meta.url)))

    assert.deepEqual(tree.flatMap(pages).sort(), [...paths.keys()].sort())
    assert.equal(new Set(paths.values()).size, paths.size)

    for (const path of paths.values()) assert.match(path, /^\/[a-z0-9/-]*$/)
  })
}

test('each lesson highlights its own section, including old URLs', () => {
  const paths = routes(fileURLToPath(new URL('../docs/', import.meta.url)))
  const links = config.themeConfig.navbar.items.filter(item => item.to)

  for (const section of docsSidebar) {
    if (section.type === 'link') continue

    const root = section.link?.id ?? section
    for (const page of pages(section)) {
      const path = `/docs${paths.get(page)}`
      const active = links.filter(link => new RegExp(link.activeBaseRegex).test(path))
      assert.deepEqual(active.map(link => link.to), [`/docs${paths.get(root)}`], path)
    }
  }
})
