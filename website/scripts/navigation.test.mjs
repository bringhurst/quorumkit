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

test('a bookmark still opens the example after its file moves', () => {
  const paths = routes(fileURLToPath(new URL('../docs/', import.meta.url)))

  // The correction, the takeover and the two recordings each have a
  // published address. A file rename must leave those links working.
  assert.equal(paths.get('java/correction'), '/java/first-order')
  assert.equal(paths.get('paxos/takeover'), '/paxos/shop')
  assert.equal(paths.get('storage/recordings'), '/storage/shop')
})

test('protocol guides open on an overview and keep recipes with their subject', () => {
  const paths = routes(fileURLToPath(new URL('../docs/', import.meta.url)))
  const guides = docsSidebar.find(item => item.link?.id === 'guides')

  for (const guide of guides.items) assert.equal(guide.link?.type, 'doc', guide.label)

  function lessons(path) {
    const guide = guides.items.find(item => paths.get(item.link.id) === path)
    assert.ok(guide, path)

    return pages(guide)
  }

  assert.ok(lessons('/raft').includes('recipes/fenced-work'))
  assert.ok(lessons('/paxos').includes('java/retry'))
  assert.ok(lessons('/applications').includes('java/checkout'))
})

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
