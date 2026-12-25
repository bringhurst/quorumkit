import React from 'react'
import runs from '@site/static/benchmarks.json'
import styles from './BenchmarkHistory.module.css'

function duration(ns) {
  if (ns >= 1e6) return `${(ns / 1e6).toFixed(2)} ms`
  if (ns >= 1e3) return `${(ns / 1e3).toFixed(2)} µs`
  return `${ns.toFixed(2)} ns`
}

function change(current, previous) {
  if (!previous) return 'First run'
  const percent = (current / previous - 1) * 100
  return `${percent > 0 ? '+' : ''}${percent.toFixed(1)}%`
}

function Commit({ run }) {
  return <a href={`https://github.com/bringhurst/quorumkit/commit/${run.commit}`}>
    <code>{run.commit.slice(0, 7)}</code>
  </a>
}

function timestamp(run) {
  return new Date(run.date).toISOString().slice(0, 16).replace('T', ' ')
}

function Trend({ samples }) {
  const scale = Math.max(...samples.map(s => s.value))
  const points = samples.map(({ value }, index) => ({
    x: samples.length === 1 ? 64 : 3 + 122 * index / (samples.length - 1),
    y: 32 - 29 * value / scale,
  }))

  return (
    <svg viewBox="0 0 128 36" width="128" height="36" aria-hidden="true">
      <path d="M0 32H128" stroke="currentColor" opacity="0.25" />
      <polyline points={points.map(({ x, y }) => `${x},${y}`).join(' ')}
        stroke="currentColor" strokeWidth="2" fill="none" />
      {points.map(({ x, y }, i) => (
        <circle key={i} cx={x} cy={y} r={points.length < 30 ? 2.5 : 1} fill="currentColor">
          <title>{timestamp(samples[i])} UTC · {duration(samples[i].value)}</title>
        </circle>
      ))}
    </svg>
  )
}

function Case({ name }) {
  const label = name.replace(/(?:\/manual_time)?_median$/, '').replaceAll('/', ' / ')
  const samples = runs.filter(r => name in r.times).map(r => ({ ...r, value: r.times[name] }))
  const latest = samples.at(-1)

  return (
    <details className={styles.series}>
      <summary>
        <span>{label}</span>
        <strong>{duration(latest.value)}</strong>
        <span>{change(latest.value, samples.at(-2)?.value)}</span>
        <Trend samples={samples} />
      </summary>
      <table>
        <thead><tr><th>UTC</th><th>Commit</th><th>Median</th><th>Change</th></tr></thead>
        <tbody>
          {samples.map((run, i) => (
            <tr key={run.commit}>
              <td>{timestamp(run)}</td>
              <td><Commit run={run} /></td>
              <td>{duration(run.value)}</td>
              <td>{change(run.value, samples[i - 1]?.value)}</td>
            </tr>
          )).reverse()}
        </tbody>
      </table>
    </details>
  )
}

export default function BenchmarkHistory() {
  if (!runs.length) {
    return <p>This build has no measurements. See the <a href="https://quorumkit.org/docs/benchmarks/">published results</a>.</p>
  }

  const latest = runs.at(-1)
  return (
    <section aria-label="Benchmark results">
      <p>Latest: <Commit run={latest} /> · {timestamp(latest)} UTC · {runs.length} {runs.length === 1 ? 'commit' : 'commits'}</p>
      {Object.keys(latest.times).map(name => <Case key={name} name={name} />)}
      <p><a href="/benchmarks.json" download>Download history (JSON, nanoseconds)</a></p>
    </section>
  )
}
