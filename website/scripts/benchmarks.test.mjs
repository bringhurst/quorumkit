import assert from 'node:assert/strict'
import test from 'node:test'
import { history } from './benchmarks.mjs'

function run(date, id = date) {
  return {
    date,
    commit: { id: id.toString(16).padStart(40, '0'), message: 'private metadata' },
    benches: [{ name: 'FollowerCatchUp/128/manual_time_median', value: date, unit: 'ns/iter' }],
  }
}

function artifact(...runs) {
  return { entries: { 'QuorumKit native': runs } }
}

test('a cache miss, a rerun, and a manual deploy preserve earlier measurements', () => {
  const first = history([], artifact(run(1), run(2)))
  const next = history(first, artifact(run(4, 2), run(3)))

  assert.deepEqual(next.map(r => r.date), [1, 3, 4])
  assert.deepEqual(next[2], {
    commit: run(2).commit.id, date: 4, times: { 'FollowerCatchUp/128/manual_time_median': 4 },
  })
  assert.deepEqual(history(next, artifact(run(2))), next)
  assert.deepEqual(history(next), next)
})

test('keep the most recent 100 distinct commits', () => {
  const runs = history([], artifact(...Array.from({ length: 101 }, (_, i) => run(i + 1))))
  assert.equal(runs.length, 100)
  assert.equal(runs[0].date, 2)
  assert.equal(runs.at(-1).date, 101)
})

test('reject empty suites, invalid commits, duplicate cases, and changed units', () => {
  assert.throws(() => history([], artifact()))
  const entry = run(1)
  assert.throws(() => history([], artifact({ ...entry, commit: { id: 'bad' } })))
  const [sample] = entry.benches
  for (const benches of [[], [sample, sample], [{ ...sample, unit: 'ms/iter' }], [{ ...sample, value: 0 }]]) {
    assert.throws(() => history([], artifact({ ...entry, benches })))
  }
})
