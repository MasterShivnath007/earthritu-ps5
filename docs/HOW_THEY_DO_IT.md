# How Windy and zoom.earth stay smooth — and what we can copy

Researched by fetching both pages and reading what they actually load.

## What the pages are

| site | HTML | client | map tiles |
|---|---|---|---|
| windy.com | 8 KB shell | `leaflet-gl.js` + `index.js` (minified, ~2 MB) | `https://tiles.windy.com` |
| zoom.earth | 55 KB shell | its own map client | NASA GIBS, EOSDIS, Copernicus, Esri |

Both pages are **thin shells**. The map is drawn in the browser by a WebGL/vector
renderer, and every pixel of imagery, wind and temperature comes as a **tile from
their own servers**. Downloading the site with a website downloader gives you the
minified JavaScript, not the tile pipeline, the data feeds, or the CDN — and the
copy cannot run offline because the tiles are fetched at runtime with their
servers' keys and CORS rules.

Copying their scripts or tiles into this app would also break their terms of
use; Windy's client and tiles are proprietary, zoom.earth's likewise.

## Why they are fast

1. **Tiles are small and pre-rendered.** A vector tile is a few KB of geometry;
   a weather tile is a small PNG computed server-side every 10–60 minutes. The
   client never computes a weather field, it just draws the image.
2. **CDN + HTTP/2 + keep-alive.** One connection per host, served from an edge
   node near you.
3. **Progressive detail.** A handful of low-zoom tiles covers the screen in the
   first frame; sharper tiles replace them as they arrive. Panning reuses the
   same tiles.
4. **The GPU does the drawing.** Vector geometry is rendered by the GPU at any
   zoom, so nothing is re-downloaded when you zoom.

## What that means for Nimbus

The equivalent of "their server" in a homebrew app is **a pre-rendered tile set
shipped with the title**, or produced offline by a build step:

- **Basemap**: already done. `tilepack/` in the title folder holds the world at
  z0–z5 (2 730 tiles, 27 MB), and the app reads it before the cache or the
  network. Panning and zooming read local files only.
- **Weather layers**: the same idea. A script renders Open-Meteo grids into
  coloured PNG tiles (temperature, humidity, pressure) and a small wind field
  per tile, for the same z0–z5 pyramid. The app then draws a pre-rendered layer
  instead of sampling a live 48×24 grid — this is exactly what Windy's
  `tiles.windy.com` does.
- **Vector basemap** (crisp roads/labels at any zoom) needs a MapLibre-class
  renderer; that is a separate project, not a patch. It is not required for a
  weather map that looks like zoom.earth's temperature view.

## Why downloading the sites does not help

- The client code is minified browser JavaScript that needs a DOM, `window`,
  Web Workers and browser WebGL — none of which exist in a native title.
- The tiles are behind their servers: no local copy, no API terms.
- The smoothness is the server + CDN + pre-rendering, which a downloader does
  not capture.

## Decision

Copy the **architecture**, not the code:

1. Ship and read local tiles (done: `tilepack/`).
2. Pre-render weather layers into tiles offline, ship them the same way.
3. Keep the live grid only for the city card (a single small request).
