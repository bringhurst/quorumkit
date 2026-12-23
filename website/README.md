# Read tomorrow's docs today

From `website/`, with Node.js 22 or newer:

```sh
npm ci
npm run build
npm run serve
```

Edit `docs/` for the library or [the adapter pages](../compat/braft/docs/)
for braft. Put each new page on one path in `sidebars.js` or
`braft-sidebars.js`. Order pages by what the reader needs to do next.
Both trees end up in `site-build/`. A broken link fails the build.

## Preview the benchmark charts

The site builds without measurements. To preview real data, download a
`native-benchmarks` artifact from a `master` run. Before building, run:

```sh
node --test scripts/benchmarks.test.mjs
node scripts/benchmarks.mjs /path/to/history.json
```

This combines the artifact with the published history. Restore
`static/benchmarks.json` after previewing. CI generates it on each
`master` deployment. A manual deployment keeps the published data.

## Add a page

A useful test for a new page: what question would you type into a search
box to find it? If you need two search boxes, write two pages.
