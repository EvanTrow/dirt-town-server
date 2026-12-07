# three.js, vendored for the site map

three.js r187 (npm `three@0.187.0`), MIT licensed: see `LICENSE`. The site map page loads it from
here, so it works without reaching a CDN.

| File | From the package |
| --- | --- |
| `three.module.js`, `three.core.js` | `build/` |
| `OrbitControls.js` | `examples/jsm/controls/` |
| `ConvexGeometry.js` | `examples/jsm/geometries/` |
| `ConvexHull.js` | `examples/jsm/math/` |
| `CSS2DRenderer.js` | `examples/jsm/renderers/` |

The one change: each add-on's `from 'three'` import, and ConvexGeometry's `'../math/ConvexHull.js'`,
point at the files here (`./three.module.js`, `./ConvexHull.js`), because the page has no import
map. Any other file served from this folder has to be added to `STATIC_FILES` in `dtmap.py`.

To update, copy the same files from a newer package and redo the import lines.
