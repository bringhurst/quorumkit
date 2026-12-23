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

A useful test for a new page: what question would you type into a search
box to find it? If you need two search boxes, write two pages.
