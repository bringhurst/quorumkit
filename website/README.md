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

## Run the Java guide

With the [Java build tools](docs/java/first-order.md#open-for-business)
installed, run `cd ../java && ./gradlew build && ./test-guide.sh` from
`website/`. The script runs each page's `java` block against the standalone
jar and compares stdout with the `text` block. Add a `check` line to the
script for each new program.

## Add a page

What question would you type into a search box to find this page?
Start with the reader in that predicament. Give them a chance to guess
what happens before you explain the rule.

Then read two paragraphs at a time. Suppose the first one ends with B
sending a vote. Why does the next one talk about disk sync? Pull the
plug on B between the two. Now the reader has a reason to care about
that write.
