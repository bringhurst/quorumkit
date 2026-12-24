import assert from 'node:assert/strict'
import { readdirSync, readFileSync, statSync } from 'node:fs'
import { join, relative } from 'node:path'
import test from 'node:test'
import { fileURLToPath } from 'node:url'

// Where does a reader land after clicking a proof? A GitHub URL can still
// open after a move if the file does nothing except import its replacement.
const root = fileURLToPath(new URL('../../', import.meta.url))
const link = /https:\/\/github\.com\/bringhurst\/quorumkit\/(blob|tree)\/master\/([^\s)<>#?"'`]+)/g

function isForwarder(source) {
  const code = source.replace(/\/-[\s\S]*?-\/|--.*/g, '').trim()
  return /^import\s+\S+$/.test(code)
}

test('distinguish a forwarding import from a rule and a module index', () => {
  assert.ok(isForwarder('/- See Vote. -/\nimport QuorumKit.Raft.Vote\n'))
  assert.ok(!isForwarder('import A\nimport B'))
  assert.ok(!isForwarder('import A\ndef vote := true'))
})

test('links into the repository reach the source in this checkout', () => {
  let leanLinks = 0

  for (const folder of ['website/docs', 'website/src/pages', 'compat/braft/docs']) {
    const directory = join(root, folder)
    for (const page of readdirSync(directory, { recursive: true })) {
      if (!/\.mdx?$/.test(page)) continue

      const file = join(directory, page)
      for (const [, kind, path] of readFileSync(file, 'utf8').matchAll(link)) {
        const target = join(root, decodeURIComponent(path))
        const entry = statSync(target, { throwIfNoEntry: false })
        const location = `${relative(root, file)} links to ${path}`
        assert.ok(kind === 'tree' ? entry?.isDirectory() : entry?.isFile(), location)

        if (path.endsWith('.lean')) {
          assert.ok(!isForwarder(readFileSync(target, 'utf8')), `${location}, a forwarding import`)
          leanLinks++
        }
      }
    }
  }

  assert.ok(leanLinks > 0, 'No Lean source links found')
})
