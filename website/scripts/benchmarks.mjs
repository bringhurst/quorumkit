import { readFile, writeFile } from 'node:fs/promises'
import { pathToFileURL } from 'node:url'

// Keep the public data independent of the action's cache and commit metadata.
export function history(published, artifact) {
  const runs = new Map()

  function add(commit, date, benches) {
    if (typeof commit !== 'string' || !/^[0-9a-f]{40}$/.test(commit) ||
        !Number.isSafeInteger(date) || date <= 0 || date > 8.64e15 || !benches.length) {
      throw new Error('Invalid benchmark run')
    }

    const times = {}
    for (const { name, value, unit } of benches) {
      if (typeof name !== 'string' || !/^[\w/.-]+$/.test(name) || name in times ||
          unit !== 'ns/iter' || !Number.isFinite(value) || value <= 0) {
        throw new Error(`Invalid measurement: ${name}`)
      }
      times[name] = value
    }

    if (!runs.has(commit) || runs.get(commit).date < date) {
      runs.set(commit, { commit, date, times })
    }
  }

  for (const { commit, date, times } of published) {
    add(commit, date, Object.entries(times).map(([name, value]) => ({ name, value, unit: 'ns/iter' })))
  }

  if (artifact !== undefined) {
    const suite = artifact.entries['QuorumKit native']
    if (!suite?.length) throw new Error('Missing native benchmark suite')

    for (const { commit, date, benches } of suite) {
      add(commit.id, date, benches)
    }
  }

  return [...runs.values()].sort((a, b) => a.date - b.date).slice(-100)
}

async function publish(path) {
  const artifact = path ? JSON.parse(await readFile(path, 'utf8')) : undefined
  const previous = await fetch('https://quorumkit.org/benchmarks.json', {
    signal: AbortSignal.timeout(30000),
  })

  // A new site has no history yet. Never publish an empty manual rebuild.
  if (!previous.ok && !(previous.status === 404 && artifact)) {
    throw new Error(`Could not read benchmark history: HTTP ${previous.status}`)
  }

  const runs = history(previous.ok ? await previous.json() : [], artifact)
  if (!runs.length) throw new Error('No benchmark results to publish')

  await writeFile(new URL('../static/benchmarks.json', import.meta.url), JSON.stringify(runs) + '\n')
  console.log(`Publishing ${runs.length} benchmark runs through ${runs.at(-1).commit}`)
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  await publish(process.argv[2])
}
