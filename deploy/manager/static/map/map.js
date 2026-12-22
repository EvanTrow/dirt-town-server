// The site map: the hosted site drawn low-poly with the game's own models.
// Data: /api/ground (heights), /api/objects (trees, rocks), /api/snapshot (machines, players),
// /api/models + /api/model/<name> (meshes converted from the game's data.pack).
import * as THREE from "./vendor/three/three.module.js";
import { OrbitControls } from "./vendor/three/OrbitControls.js";
import { ConvexGeometry } from "./vendor/three/ConvexGeometry.js";
import { CSS2DRenderer, CSS2DObject } from "./vendor/three/CSS2DRenderer.js";

let pollMs = 10000;
let pollTimer = null, siteTimer = null;
const MAX_TERRAIN_VERTS = 1100000;

const $ = (id) => document.getElementById(id);
const view = $("view");

// ---- i18n (DE / EN) -------------------------------------------------------------------------
const I18N = {
  en: {
    lang_label: "Language",
    poll_aria: "Refresh interval",
    poll_pause: "Pause",
    doc_title: "Dirt Town site map",
    title: "Site map",
    loading: "loading",
    top_down: "Top-down",
    top_down_title: "Look straight down (T)",
    whole_site: "Whole site",
    whole_site_title: "Back to the whole site (R)",
    list: "List",
    list_aria: "Players and machines",
    players: "Players",
    machines: "Machines",
    none: "none",
    hint: "Drag to turn, right-drag to move, scroll to zoom. Click a name to go to it.",
    no_map_banner: "The server has not written the map yet. It appears once the site is hosted.",
    ground_err: "Ground: {msg}",
    server_err: "The map server does not answer: {msg}",
    offline: "offline",
    off: "off",
    off_banner: "The site map is turned off on this server.",
    no_map_yet: "no map yet",
    live: "live",
    age_old: "{age} old",
    stale_banner: "The server is not sending the map: this is the site as it stood {age} ago.",
    player_n: "Player {n}",
    on_foot: "on foot",
    models_err: "The game's models are not available ({msg}); shapes stand in for them.",
    days: "{n} days",
    hours: "{n} h",
    mins: "{n} min",
    secs: "{n} s",
  },
  de: {
    lang_label: "Sprache",
    poll_aria: "Aktualisierungsintervall",
    poll_pause: "Pause",
    doc_title: "Dirt Town 3D-Karte",
    title: "3D-Karte",
    loading: "lädt",
    top_down: "Draufsicht",
    top_down_title: "Senkrecht von oben (T)",
    whole_site: "Ganze Karte",
    whole_site_title: "Zurück zur Gesamtansicht (R)",
    list: "Liste",
    list_aria: "Spieler und Maschinen",
    players: "Spieler",
    machines: "Maschinen",
    none: "keine",
    hint: "Links ziehen = drehen, rechts ziehen = verschieben, Scrollen = zoomen. Klick auf einen Namen fliegt hin.",
    no_map_banner: "Der Server hat die Karte noch nicht geschrieben. Sie erscheint, sobald die Karte gehostet wird.",
    ground_err: "Boden: {msg}",
    server_err: "Der Karten-Server antwortet nicht: {msg}",
    offline: "offline",
    off: "aus",
    off_banner: "Die 3D-Karte ist auf diesem Server deaktiviert.",
    no_map_yet: "noch keine Karte",
    live: "live",
    age_old: "{age} alt",
    stale_banner: "Der Server sendet keine Updates: Stand von vor {age}.",
    player_n: "Spieler {n}",
    on_foot: "zu Fuß",
    models_err: "Spielmodelle nicht verfügbar ({msg}); einfache Formen werden angezeigt.",
    days: "{n} Tage",
    hours: "{n} Std",
    mins: "{n} Min",
    secs: "{n} s",
  },
};

let lang = (() => {
  try {
    const q = new URLSearchParams(location.search).get("lang");
    if (q === "de" || q === "en") return q;
    const saved = localStorage.getItem("dt_lang");
    if (saved === "de" || saved === "en") return saved;
  } catch { /* ignore */ }
  return /^de\b/i.test(navigator.language || "") ? "de" : "en"; // none chosen yet: the browser's own
})();

function tr(key, vars = null) {
  const dict = I18N[lang] || I18N.en;
  let s = dict[key] !== undefined ? dict[key] : I18N.en[key];
  if (typeof s !== "string") return key;
  if (vars) for (const [k, v] of Object.entries(vars)) s = s.replaceAll(`{${k}}`, String(v));
  return s;
}

// Only a language someone picked is kept, so the browser's own goes on deciding until then.
function chooseLang(next) {
  try { localStorage.setItem("dt_lang", next); } catch { /* ignore */ }
  applyLang(next);
}

function applyLang(next, rerender = true) {
  lang = next === "de" ? "de" : "en";
  document.documentElement.lang = lang;
  document.title = tr("doc_title");
  for (const btn of document.querySelectorAll(".lang-switch button[data-lang]")) {
    btn.setAttribute("aria-pressed", btn.dataset.lang === lang ? "true" : "false");
  }
  for (const el of document.querySelectorAll("[data-i18n]")) el.textContent = tr(el.dataset.i18n);
  for (const el of document.querySelectorAll("[data-i18n-title]")) el.title = tr(el.dataset.i18nTitle);
  for (const el of document.querySelectorAll("[data-i18n-aria]")) el.setAttribute("aria-label", tr(el.dataset.i18nAria));
  if (rerender) {
    if (snapshot) applySnapshot(snapshot);
    else if (lastBannerKey) showBanner(tr(lastBannerKey, lastBannerVars), lastBannerCls);
  }
}

let lastBannerKey = null, lastBannerVars = null, lastBannerCls = "";

// ---- scene ----------------------------------------------------------------------------------
const renderer = new THREE.WebGLRenderer({ antialias: true });
renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
view.appendChild(renderer.domElement);
const labels = new CSS2DRenderer();
labels.domElement.style.position = "absolute";
labels.domElement.style.top = "0";
labels.domElement.style.pointerEvents = "none";
view.appendChild(labels.domElement);

const scene = new THREE.Scene();
const sky = new THREE.Color(getComputedStyle(document.documentElement).getPropertyValue("--sky").trim() || "#cfdde6");
scene.background = sky;
scene.fog = new THREE.Fog(sky, 400, 2500);
scene.add(new THREE.HemisphereLight(0xeef4ff, 0x5a4a38, 1.6));
const sun = new THREE.DirectionalLight(0xffffff, 2.2);
sun.position.set(-0.45, 1, 0.3).multiplyScalar(500);
scene.add(sun);

const persp = new THREE.PerspectiveCamera(50, 1, 0.5, 6000);
const ortho = new THREE.OrthographicCamera(-100, 100, 100, -100, -5000, 5000);
ortho.up.set(0, 0, -1);
let camera = persp;
let controls = makeControls(persp);

function makeControls(cam) {
  const c = new OrbitControls(cam, renderer.domElement);
  c.enableDamping = true;
  c.dampingFactor = 0.12;
  c.maxPolarAngle = Math.PI * 0.49;
  c.screenSpacePanning = cam === ortho;
  c.enableRotate = cam !== ortho;
  return c;
}

const world = new THREE.Group();
scene.add(world);
const site = { min: new THREE.Vector3(0, 0, 0), max: new THREE.Vector3(100, 20, 100), ground: null };

function resize() {
  const w = view.clientWidth, h = view.clientHeight;
  renderer.setSize(w, h);
  labels.setSize(w, h);
  persp.aspect = w / Math.max(1, h);
  persp.updateProjectionMatrix();
  fitOrtho();
}
window.addEventListener("resize", resize);

function fitOrtho() {
  const w = view.clientWidth, h = Math.max(1, view.clientHeight);
  const half = ortho.userData.half || 100;
  ortho.left = -half * w / h; ortho.right = half * w / h; ortho.top = half; ortho.bottom = -half;
  ortho.updateProjectionMatrix();
}

// ---- data -------------------------------------------------------------------------------------
async function get(path, opts = {}) {
  const r = await fetch(path, { cache: "no-cache", ...opts });
  if (r.status === 304) return null;
  if (!r.ok) {
    let msg = r.statusText;
    try { msg = (await r.json()).error || msg; } catch { /* not JSON */ }
    const e = new Error(msg); e.status = r.status; throw e;
  }
  return r;
}

// Models: DTMM v1 = "DTMM", u32 version, u32 vertices, u32 indices, f32 min[3], max[3],
// f32 positions[3n], u8 rgb[3n] (padded to 4), u32 indices[m].
let modelIndex = { models: {}, ground: {} };
const geometries = new Map();
function modelGeometry(name) {
  if (geometries.has(name)) return geometries.get(name);
  const entry = modelIndex.models[name];
  const p = !entry ? Promise.resolve(null) :
    get(`/api/model/${name}?h=${entry.hash}`, { cache: "default" }).then((r) => r.arrayBuffer()).then((buf) => {
      const dv = new DataView(buf);
      const nv = dv.getUint32(8, true), ni = dv.getUint32(12, true);
      let o = 40;
      const pos = new Float32Array(buf.slice(o, o + nv * 12)); o += nv * 12;
      const col = new Uint8Array(buf.slice(o, o + nv * 3)); o += (nv * 3 + 3) & ~3;
      const idx = new Uint32Array(buf.slice(o, o + ni * 4));
      const g = new THREE.BufferGeometry();
      g.setAttribute("position", new THREE.BufferAttribute(pos, 3));
      g.setAttribute("color", new THREE.BufferAttribute(col, 3, true));
      g.setIndex(new THREE.BufferAttribute(idx, 1));
      g.computeBoundingSphere();
      return g;
    }).catch(() => null);
  geometries.set(name, p);
  return p;
}
const flat = new THREE.MeshLambertMaterial({ vertexColors: true, flatShading: true });

// ---- ground -----------------------------------------------------------------------------------
// DTMAPG v1: "DTMAPG", u16 version, u32 w, u32 h, f32 x0, z0, cell, base, hscale, wscale,
// u32 materials, then each a u8 length, the name and its site-map colour (u8 r, g, b), padded
// to 4; i16 heights (-32768 = none), u8 top material | grass << 5 (material 31 = none),
// u8 water (times wscale metres).
let groundEtag = null;
let terrain = null, water = null;
function parseGround(buf) {
  const dv = new DataView(buf);
  const magic = new TextDecoder().decode(new Uint8Array(buf, 0, 6));
  if (magic !== "DTMAPG") throw new Error("not a ground file");
  if (dv.getUint16(6, true) !== 1) throw new Error("a newer ground file than this page reads");
  const w = dv.getUint32(8, true), h = dv.getUint32(12, true);
  const g = { w, h, x0: dv.getFloat32(16, true), z0: dv.getFloat32(20, true), cell: dv.getFloat32(24, true),
    base: dv.getFloat32(28, true), hscale: dv.getFloat32(32, true), wscale: dv.getFloat32(36, true), names: [], rgb: [] };
  const n = dv.getUint32(40, true);
  let o = 44;
  for (let i = 0; i < n; i++) {
    const len = dv.getUint8(o);
    g.names.push(new TextDecoder().decode(new Uint8Array(buf, o + 1, len)));
    g.rgb.push([dv.getUint8(o + 1 + len), dv.getUint8(o + 2 + len), dv.getUint8(o + 3 + len)]);
    o += 4 + len;
  }
  o = (o + 3) & ~3;
  g.height = new Int16Array(buf.slice(o, o + w * h * 2)); o += w * h * 2;
  g.mat = new Uint8Array(buf, o, w * h); o += w * h;
  g.water = new Uint8Array(buf, o, w * h);
  return g;
}

const GRASS = [0.36, 0.5, 0.22];
function groundY(g, i, j) {
  const v = g.height[j * g.w + i];
  return v === -32768 ? null : g.base + v * g.hscale;
}

function buildGround(g) {
  site.ground = g;
  const step = Math.max(1, Math.ceil(Math.sqrt((g.w * g.h) / MAX_TERRAIN_VERTS)));
  const W = Math.floor((g.w - 1) / step) + 1, H = Math.floor((g.h - 1) / step) + 1;
  const pos = new Float32Array(W * H * 3), col = new Float32Array(W * H * 3);
  const ok = new Uint8Array(W * H);
  // the game's own site-map colour for each material, else materials.toml's, else a soil brown
  const palette = g.names.map((name, i) => {
    const own = g.rgb[i];
    const c = own && (own[0] || own[1] || own[2]) ? own : modelIndex.ground[name] || [150, 130, 105];
    return [c[0] / 255, c[1] / 255, c[2] / 255];
  });
  let ymin = Infinity, ymax = -Infinity;
  for (let J = 0; J < H; J++) for (let I = 0; I < W; I++) {
    const i = Math.min(g.w - 1, I * step), j = Math.min(g.h - 1, J * step);
    const y = groundY(g, i, j), k = J * W + I;
    pos[3 * k] = g.x0 + i * g.cell; pos[3 * k + 2] = g.z0 + j * g.cell;
    if (y === null) { pos[3 * k + 1] = 0; continue; }
    ok[k] = 1; pos[3 * k + 1] = y;
    ymin = Math.min(ymin, y); ymax = Math.max(ymax, y);
    const mg = g.mat[j * g.w + i];
    const c = palette[mg & 31] || [0.55, 0.5, 0.42];
    const gr = (mg >> 5) / 7 * 0.8; // grass cover, 0..7
    // a little dither so flat ground still reads as facets
    const d = 0.94 + 0.06 * (((i * 73856093) ^ (j * 19349663)) & 255) / 255;
    col[3 * k] = (c[0] + (GRASS[0] - c[0]) * gr) * d;
    col[3 * k + 1] = (c[1] + (GRASS[1] - c[1]) * gr) * d;
    col[3 * k + 2] = (c[2] + (GRASS[2] - c[2]) * gr) * d;
  }
  const idx = [];
  for (let J = 0; J < H - 1; J++) for (let I = 0; I < W - 1; I++) {
    const a = J * W + I, b = a + 1, c = a + W, d = c + 1;
    if (ok[a] && ok[c] && ok[b]) idx.push(a, c, b);
    if (ok[b] && ok[c] && ok[d]) idx.push(b, c, d);
  }
  const geo = new THREE.BufferGeometry();
  geo.setAttribute("position", new THREE.BufferAttribute(pos, 3));
  geo.setAttribute("color", new THREE.BufferAttribute(col, 3));
  geo.setIndex(idx.length > 65535 ? new THREE.Uint32BufferAttribute(idx, 1) : new THREE.Uint16BufferAttribute(idx, 1));
  if (terrain) { world.remove(terrain); terrain.geometry.dispose(); }
  terrain = new THREE.Mesh(geo, flat);
  world.add(terrain);
  buildWater(g, step);
  if (!isFinite(ymin)) { ymin = 0; ymax = 10; }
  site.min.set(g.x0, ymin, g.z0);
  site.max.set(g.x0 + (g.w - 1) * g.cell, ymax, g.z0 + (g.h - 1) * g.cell);
}

const waterMat = new THREE.MeshLambertMaterial({ color: 0x5f9fc8, transparent: true, opacity: 0.7 });
function buildWater(g, step) {
  if (water) { world.remove(water); water.geometry.dispose(); water = null; }
  const pos = [];
  const half = (step * g.cell) / 2;
  for (let j = 0; j < g.h; j += step) for (let i = 0; i < g.w; i += step) {
    const wv = g.water[j * g.w + i];
    const y = groundY(g, i, j);
    if (!wv || y === null) continue;
    const top = y + wv * g.wscale, x = g.x0 + i * g.cell, z = g.z0 + j * g.cell;
    pos.push(x - half, top, z - half, x - half, top, z + half, x + half, top, z - half,
      x + half, top, z - half, x - half, top, z + half, x + half, top, z + half);
  }
  if (!pos.length) return;
  const geo = new THREE.BufferGeometry();
  geo.setAttribute("position", new THREE.Float32BufferAttribute(pos, 3));
  water = new THREE.Mesh(geo, waterMat);
  world.add(water);
}

async function refreshGround(first) {
  try {
    const r = await get("/api/ground", { headers: groundEtag ? { "If-None-Match": groundEtag } : {} });
    if (!r) return;
    groundEtag = r.headers.get("ETag");
    buildGround(parseGround(await r.arrayBuffer()));
    if (first) frameSite();
  } catch (e) {
    if (first) {
      if (e.status === 404) { lastBannerKey = "no_map_banner"; lastBannerVars = null; lastBannerCls = "warn"; showBanner(tr("no_map_banner"), "warn"); }
      else { lastBannerKey = "ground_err"; lastBannerVars = { msg: e.message }; lastBannerCls = "warn"; showBanner(tr("ground_err", lastBannerVars), "warn"); }
    }
  }
}

// ---- trees and rocks ---------------------------------------------------------------------------
let objectsEtag = null;
const objectGroup = new THREE.Group();
world.add(objectGroup);
const tmpM = new THREE.Matrix4(), tmpQ = new THREE.Quaternion(), tmpP = new THREE.Vector3(), tmpS = new THREE.Vector3();
const UP = new THREE.Vector3(0, 1, 0);

async function refreshObjects() {
  let r;
  try {
    r = await get("/api/objects", { headers: objectsEtag ? { "If-None-Match": objectsEtag } : {} });
  } catch { return; }
  if (!r) return;
  objectsEtag = r.headers.get("ETag");
  const o = await r.json();
  const next = new THREE.Group();
  await addTrees(next, o.trees);
  addRocks(next, o.rocks);
  // the geometries are shared and kept; each InstancedMesh's own instance buffer is freed
  for (const m of objectGroup.children) m.dispose();
  objectGroup.clear();
  objectGroup.add(...next.children);
}

// Ground, trees and rocks, every POLL_MS; one round at a time, so a slow link never stacks them up.
let siteBusy = false;
async function refreshSite() {
  if (siteBusy || document.body.classList.contains("off")) return;
  siteBusy = true;
  try { await refreshGround(false); await refreshObjects(); } finally { siteBusy = false; }
}

const ACROSS = new THREE.Vector3(1, 0, 0);
async function addTrees(group, trees) {
  if (!trees || !trees.list) return;
  const species = trees.species || [];
  // a species' models are tree/<name>/0..n-1; the game's variant picks one of them
  const counts = {};
  for (const name of Object.keys(modelIndex.models)) {
    const m = /^tree\/([^/]+)\/(\d+)$/.exec(name);
    if (m) counts[m[1]] = Math.max(counts[m[1]] || 0, +m[2] + 1);
  }
  const byModel = new Map();
  // the models are one unit tall: the game scales a tree by its species' height and its own scale
  const heights = modelIndex.trees || {};
  // [species, variant, x, y, z, yaw, scale, standing, qx, qy, qz, qw, posed, from, to]
  for (const t of trees.list) {
    const sp = species[t[0]] || "pine";
    t.model = counts[sp] ? `tree/${sp}/${t[1] % counts[sp]}` : "";
    t.from = t[13] > 0.001 ? t[13] : 0; // a cut piece is only part of its tree
    t.to = t[14] != null && t[14] < 0.999 ? t[14] : 1;
    t.height = (heights[sp] && heights[sp].height) || 12;
    const key = `${t.model}|${t.from}|${t.to}`;
    if (!byModel.has(key)) byModel.set(key, []);
    byModel.get(key).push(t);
  }
  const tilt = new THREE.Quaternion(), fall = new THREE.Quaternion();
  for (const list of byModel.values()) {
    const first = list[0];
    let geo = (first.model && await modelGeometry(first.model)) || fallbackTree();
    if (first.from > 0 || first.to < 1) geo = spanGeometry(geo, first.model || "fallback", first.from, first.to);
    const mesh = new THREE.InstancedMesh(geo, flat, list.length);
    list.forEach((t, k) => {
      // the yaw turns it about its trunk; then the tilt, or for a felled tree its body's rotation
      tmpQ.setFromAxisAngle(UP, t[5] || 0);
      if (t.length >= 12) tmpQ.premultiply(tilt.set(t[8], t[9], t[10], t[11]).normalize());
      if (t[7] === 0 && t[12] !== 1) tmpQ.multiply(fall.setFromAxisAngle(ACROSS, Math.PI / 2)); // felled, body unread
      tmpM.compose(tmpP.set(t[2], t[3], t[4]), tmpQ, tmpS.setScalar((t[6] || 1) * t.height));
      mesh.setMatrixAt(k, tmpM);
    });
    mesh.computeBoundingSphere();
    group.add(mesh);
  }
}

// The part of a tree model between two fractions of its height (a cut piece): the triangles whose
// middle lies in it, sharing the model's vertices. Kept for as long as the page is open (a site has
// few felled trees); a piece too short to keep any triangle is a plain log.
const spanGeos = new Map();
function spanGeometry(geo, name, from, to) {
  const key = `${name}|${from}|${to}`;
  if (spanGeos.has(key)) return spanGeos.get(key);
  const pos = geo.attributes.position, idx = geo.index;
  const lo = from > 0 ? from : -Infinity, hi = to < 1 ? to : Infinity;
  const kept = [];
  const n = idx ? idx.count : pos.count;
  for (let i = 0; i + 2 < n; i += 3) {
    const a = idx ? idx.getX(i) : i, b = idx ? idx.getX(i + 1) : i + 1, c = idx ? idx.getX(i + 2) : i + 2;
    const y = (pos.getY(a) + pos.getY(b) + pos.getY(c)) / 3;
    if (y >= lo && y <= hi) kept.push(a, b, c);
  }
  let g;
  if (kept.length) {
    g = new THREE.BufferGeometry();
    for (const [k, attr] of Object.entries(geo.attributes)) g.setAttribute(k, attr);
    g.setIndex(new THREE.BufferAttribute(new Uint32Array(kept), 1));
  } else {
    g = new THREE.CylinderGeometry(0.018, 0.018, Math.max(0.01, to - from), 6).translate(0, (from + to) / 2, 0);
    const m = g.attributes.position.count;
    g.setAttribute("color", new THREE.Float32BufferAttribute(new Array(m).fill(0).flatMap(() => [0.4, 0.26, 0.15]), 3));
  }
  g.computeBoundingSphere();
  spanGeos.set(key, g);
  return g;
}

let fallbackTreeGeo = null;
function fallbackTree() {
  if (!fallbackTreeGeo) {
    const g = new THREE.ConeGeometry(0.15, 0.7, 6).translate(0, 0.65, 0); // one unit tall, like the game's
    const n = g.attributes.position.count;
    g.setAttribute("color", new THREE.Float32BufferAttribute(new Array(n).fill(0).flatMap(() => [0.2, 0.4, 0.2]), 3));
    fallbackTreeGeo = g;
  }
  return fallbackTreeGeo;
}

// The game's unit hull of each variant, as x, y, z, x, y, z, ...; a rock scales it by its half
// size. They only change with the site, so they are built once per set.
let rockShapes = { key: null, list: [] };
let rockBoxGeo = null;
function rockGeometries(shapesIn) {
  const key = JSON.stringify(shapesIn || []);
  if (rockShapes.key === key) return rockShapes.list;
  for (const g of rockShapes.list) if (g) g.dispose();
  const list = (shapesIn || []).map((pts) => {
    if (!pts || pts.length < 12) return null;
    try {
      const v = [];
      for (let i = 0; i + 2 < pts.length; i += 3) v.push(new THREE.Vector3(pts[i], pts[i + 1], pts[i + 2]));
      const g = new ConvexGeometry(v);
      const n = g.attributes.position.count, c = new Float32Array(n * 3);
      for (let i = 0; i < n; i++) { c[3 * i] = 0.58; c[3 * i + 1] = 0.56; c[3 * i + 2] = 0.53; }
      g.setAttribute("color", new THREE.BufferAttribute(c, 3));
      return g;
    } catch { return null; }
  });
  rockShapes = { key, list };
  return list;
}

// Pieces (from blasting or splitting) carry their own hull points, in metres; kept while in use.
let pieceGeos = new Map();
function pieceGeometry(pts) {
  const key = pts.join(",");
  let g = pieceGeos.get(key);
  if (g === undefined) {
    g = null;
    try {
      const v = [];
      for (let i = 0; i + 2 < pts.length; i += 3) v.push(new THREE.Vector3(pts[i], pts[i + 1], pts[i + 2]));
      g = new ConvexGeometry(v);
      const n = g.attributes.position.count, c = new Float32Array(n * 3);
      for (let i = 0; i < n; i++) { c[3 * i] = 0.58; c[3 * i + 1] = 0.56; c[3 * i + 2] = 0.53; }
      g.setAttribute("color", new THREE.BufferAttribute(c, 3));
    } catch { g = null; }
  }
  return [key, g];
}

function addPieces(group, pieces) {
  const used = new Map();
  const byKey = new Map();
  for (const pc of pieces || []) { // [x, y, z, qx, qy, qz, qw, [points]]
    if (!Array.isArray(pc[7]) || pc[7].length < 12) continue;
    const [key, g] = pieceGeometry(pc[7]);
    used.set(key, g);
    if (!g) continue;
    if (!byKey.has(key)) byKey.set(key, []);
    byKey.get(key).push(pc);
  }
  for (const [key, g] of pieceGeos) if (!used.has(key) && g) g.dispose();
  pieceGeos = used;
  for (const [key, list] of byKey) {
    const mesh = new THREE.InstancedMesh(used.get(key), flat, list.length);
    list.forEach((pc, i) => {
      tmpQ.set(pc[3], pc[4], pc[5], pc[6]).normalize();
      tmpM.compose(tmpP.set(pc[0], pc[1], pc[2]), tmpQ, tmpS.setScalar(1));
      mesh.setMatrixAt(i, tmpM);
    });
    mesh.computeBoundingSphere();
    group.add(mesh);
  }
}

function addRocks(group, rocks) {
  if (!rocks) return;
  addPieces(group, rocks.pieces);
  if (!rocks.list) return;
  const shapes = rockGeometries(rocks.shapes);
  if (!rockBoxGeo) {
    rockBoxGeo = new THREE.IcosahedronGeometry(1, 0);
    const n = rockBoxGeo.attributes.position.count;
    rockBoxGeo.setAttribute("color", new THREE.Float32BufferAttribute(new Array(n * 3).fill(0.57), 3));
  }
  const box = rockBoxGeo;
  const byShape = new Map();
  for (const r of rocks.list) { // [variant, x, y, z, qx, qy, qz, qw, half x, half y, half z]
    const k = shapes[r[0]] ? r[0] : -1;
    if (!byShape.has(k)) byShape.set(k, []);
    byShape.get(k).push(r);
  }
  for (const [k, list] of byShape) {
    const mesh = new THREE.InstancedMesh(k >= 0 ? shapes[k] : box, flat, list.length);
    list.forEach((r, i) => {
      tmpQ.set(r[4] || 0, r[5] || 0, r[6] || 0, r[7] ?? 1);
      tmpM.compose(tmpP.set(r[1], r[2], r[3]), tmpQ, tmpS.set(r[8] || 1, r[9] || 1, r[10] || 1));
      mesh.setMatrixAt(i, tmpM);
    });
    mesh.computeBoundingSphere();
    group.add(mesh);
  }
}

// ---- machines and players ----------------------------------------------------------------------
const actors = new Map(); // key -> { obj, target: {p, q}, label, kind, name }
const actorGroup = new THREE.Group();
world.add(actorGroup);

function boxGeometry(size, colour) {
  const g = new THREE.BoxGeometry(...size);
  const n = g.attributes.position.count, c = new Float32Array(n * 3);
  for (let i = 0; i < n; i++) c.set(colour, 3 * i);
  g.setAttribute("color", new THREE.BufferAttribute(c, 3));
  return g;
}

function actor(key, model, fallbackSize, labelText, labelClass) {
  let a = actors.get(key);
  if (a && a.model === model) return a;
  if (a) removeActor(key, a);
  const obj = new THREE.Group();
  const placeholder = new THREE.Mesh(boxGeometry(fallbackSize, [0.85, 0.6, 0.15]), flat);
  placeholder.position.y = fallbackSize[1] / 2;
  obj.add(placeholder);
  let label = null;
  if (labelText) {
    const el = document.createElement("div");
    el.className = `label ${labelClass}`;
    el.textContent = labelText;
    label = new CSS2DObject(el);
    label.position.set(0, fallbackSize[1] + 0.8, 0);
    obj.add(label);
  }
  actorGroup.add(obj);
  a = { obj, label, placeholder, model, target: null, seen: 0 };
  actors.set(key, a);
  modelGeometry(model).then((geo) => {
    if (!geo || actors.get(key) !== a) return;
    obj.remove(placeholder);
    placeholder.geometry.dispose();
    a.placeholder = null;
    obj.add(new THREE.Mesh(geo, flat));
  });
  return a;
}

// Removing a Group does not dispatch the CSS2DObject's removed event on its
// children. Explicitly unlink DOM labels before removing the actor.
function removeActor(key, a) {
  for (const label of [a.label, a.driver]) {
    if (!label) continue;
    label.element.remove();
    label.removeFromParent();
  }
  if (a.placeholder) a.placeholder.geometry.dispose();
  actorGroup.remove(a.obj);
  actors.delete(key);
}

function setTarget(a, p, q) {
  const first = !a.target;
  a.target = { p: new THREE.Vector3(p[0], p[1], p[2]), q: new THREE.Quaternion(q[0], q[1], q[2], q[3]).normalize() };
  if (first) { a.obj.position.copy(a.target.p); a.obj.quaternion.copy(a.target.q); }
}

let snapshot = null, pollSerial = 0;
async function poll() {
  const serial = ++pollSerial;
  try {
    const r = await get("/api/snapshot");
    snapshot = await r.json();
  } catch (e) {
    lastBannerKey = "server_err"; lastBannerVars = { msg: e.message }; lastBannerCls = "bad";
    showBanner(tr("server_err", lastBannerVars), "bad");
    setPill(tr("offline"), "bad");
    return;
  }
  if (serial !== pollSerial) return;
  if (snapshot.off) return showOff();
  if (document.body.classList.contains("off")) return location.reload();  // turned on again: start afresh
  applySnapshot(snapshot);
}

// Turned off on the server's Settings tab: the page shows nothing of the site.
function showOff() {
  document.body.classList.add("off");
  $("title").textContent = tr("title");
  setPill(tr("off"), "bad");
  lastBannerKey = "off_banner"; lastBannerVars = null; lastBannerCls = "";
  showBanner(tr("off_banner"), "");
}

function applySnapshot(s) {
  const age = s.age_s;
  if (s.site_name || s.site) $("title").textContent = s.site_name || s.site;
  else $("title").textContent = tr("title");
  if (age == null) { setPill(tr("no_map_yet"), "warn"); }
  else if (age < 15 && s.hosting !== false) { setPill(tr("live"), "ok"); lastBannerKey = null; hideBanner(); }
  else {
    setPill(tr("age_old", { age: fmtAge(age) }), "warn");
    lastBannerKey = "stale_banner"; lastBannerVars = { age: fmtAge(age) }; lastBannerCls = "warn";
    showBanner(tr("stale_banner", lastBannerVars), "warn");
  }
  const seen = new Set();
  const driving = new Map();
  for (const p of s.players || []) if (p.in != null) driving.set(p.in, p.name);
  for (const m of s.machines || []) {
    const key = `m${m.id}`;
    seen.add(key);
    const a = actor(key, `machine/${m.kind}`, [2.5, 2.5, 4], null, "machine");
    setTarget(a, m.p, m.q || [0, 0, 0, 1]);
    a.kind = m.kind; a.name = driving.get(m.id) || null; a.machine = true;
    setDriverLabel(a, a.name);
  }
  for (const p of s.players || []) {
    if (p.in != null) continue; // drawn as a tag on their machine
    const key = `p${p.slot}`;
    seen.add(key);
    const a = actor(key, "figure", [0.6, 1.8, 0.4], p.name || `Player ${p.slot}`, "player");
    if (a.label) a.label.element.textContent = p.name || tr("player_n", { n: p.slot });
    setTarget(a, p.p, yawQuat(p.yaw || 0));
    a.name = p.name || `Player ${p.slot}`; a.machine = false;
  }
  for (const [key, a] of actors) {
    if (!seen.has(key)) removeActor(key, a);
  }
  renderList(s);
}

function setDriverLabel(a, name) {
  if (!name) { if (a.driver) { a.driver.element.remove(); a.obj.remove(a.driver); a.driver = null; } return; }
  if (!a.driver) {
    const el = document.createElement("div");
    el.className = "label player";
    a.driver = new CSS2DObject(el);
    a.driver.position.set(0, 4.2, 0);
    a.obj.add(a.driver);
  }
  a.driver.element.textContent = name;
}

function yawQuat(yaw) { const q = new THREE.Quaternion().setFromAxisAngle(UP, yaw); return [q.x, q.y, q.z, q.w]; }
const prettyKind = (k) => (k || "machine").replace(/_/g, " ");

function renderList(s) {
  const players = $("players"), machines = $("machines");
  const pl = (s.players || []);
  players.replaceChildren(...(pl.length ? pl.map((p) => listItem(p.name || `Player ${p.slot}`,
    p.in != null ? prettyKind(((s.machines || []).find((m) => m.id === p.in) || {}).kind) : tr("on_foot"),
    p.in != null ? `m${p.in}` : `p${p.slot}`)) : [muted(tr("none"))]));
  const ms = (s.machines || []).filter((m) => !m.kind.startsWith("walker"));
  machines.replaceChildren(...(ms.length ? ms.map((m) => listItem(prettyKind(m.kind),
    m.by || "", `m${m.id}`)) : [muted(tr("none"))]));
}
function listItem(text, sub, key) {
  const li = document.createElement("li");
  const b = document.createElement("button");
  b.type = "button";
  const t = document.createElement("span"); t.textContent = text;
  const s = document.createElement("span"); s.className = "sub"; s.textContent = sub;
  b.append(t, s);
  b.addEventListener("click", () => { const a = actors.get(key); if (a) flyTo(a.obj.position, 25); });
  li.append(b);
  return li;
}
function muted(text) { const li = document.createElement("li"); li.className = "muted"; li.textContent = text; return li; }

// ---- camera moves ------------------------------------------------------------------------------
let flight = null;
function frameSite() {
  flight = null;
  const c = site.min.clone().add(site.max).multiplyScalar(0.5);
  const size = Math.max(site.max.x - site.min.x, site.max.z - site.min.z, 20);
  ortho.userData.half = size * 0.55;
  fitOrtho();
  if (camera === ortho) {
    ortho.position.set(c.x, site.max.y + 500, c.z);
    controls.target.copy(c);
    ortho.zoom = 1; ortho.updateProjectionMatrix();
  } else {
    persp.position.set(c.x + size * 0.35, c.y + size * 0.6, c.z + size * 0.75);
    controls.target.copy(c);
  }
  controls.update();
}

function flyTo(p, dist) {
  const from = controls.target.clone(), to = p.clone();
  const camFrom = camera.position.clone();
  // keep the heading, but look down at least 50 degrees so trees round it do not hide it
  let offset = new THREE.Vector3(0, 500, 0);
  if (camera !== ortho) {
    const d = camera.position.clone().sub(controls.target);
    const flatLen = Math.hypot(d.x, d.z) || 1;
    const minUp = Math.tan(50 * Math.PI / 180) * flatLen;
    if (d.y < minUp) d.y = minUp;
    offset = d.setLength(dist);
  }
  flight = { t: 0, from, to, camFrom, camTo: to.clone().add(offset) };
  if (camera === ortho) { ortho.zoom = Math.max(ortho.zoom, (ortho.userData.half || 100) / 40); ortho.updateProjectionMatrix(); }
}

function setTopDown(on) {
  if (flight) { controls.target.copy(flight.to); flight = null; }
  const target = controls.target.clone();
  controls.dispose();
  camera = on ? ortho : persp;
  if (on) { ortho.position.set(target.x, site.max.y + 500, target.z); fitOrtho(); }
  controls = makeControls(camera);
  controls.target.copy(target);
  controls.update();
  $("view-top").setAttribute("aria-pressed", String(on));
}

$("view-top").addEventListener("click", () => setTopDown(camera !== ortho));
$("view-reset").addEventListener("click", frameSite);
$("list-toggle").addEventListener("click", () => {
  const list = $("list"), hide = !list.classList.contains("hidden");
  list.classList.toggle("hidden", hide);
  $("list-toggle").setAttribute("aria-expanded", String(!hide));
  resize();
});
window.addEventListener("keydown", (e) => {
  if (e.target instanceof HTMLInputElement) return;
  if (e.key === "t" || e.key === "T") setTopDown(camera !== ortho);
  if (e.key === "r" || e.key === "R") frameSite();
});

// ---- status ------------------------------------------------------------------------------------
function setPill(text, cls) { const p = $("pill"); p.textContent = text; p.className = `pill ${cls || ""}`; }
function showBanner(text, cls) { const b = $("banner"); b.textContent = text; b.className = `banner ${cls || ""}`; }
function hideBanner() { $("banner").className = "banner hidden"; }
function fmtAge(s) {
  if (s < 90) return tr("secs", { n: Math.round(s) });
  if (s < 5400) return tr("mins", { n: Math.round(s / 60) });
  if (s < 172800) return tr("hours", { n: Math.round(s / 3600) });
  return tr("days", { n: Math.round(s / 86400) });
}

// ---- loop --------------------------------------------------------------------------------------
const clock = new THREE.Clock();
function frame() {
  const dt = Math.min(0.1, clock.getDelta());
  const k = 1 - Math.exp(-dt * 6);
  for (const a of actors.values()) {
    if (!a.target) continue;
    a.obj.position.lerp(a.target.p, k);
    a.obj.quaternion.slerp(a.target.q, k);
  }
  if (flight) {
    flight.t = Math.min(1, flight.t + dt / 0.7);
    const e = flight.t * flight.t * (3 - 2 * flight.t);
    controls.target.lerpVectors(flight.from, flight.to, e);
    camera.position.lerpVectors(flight.camFrom, flight.camTo, e);
    if (flight.t >= 1) flight = null;
  }
  controls.update();
  renderer.render(scene, camera);
  labels.render(scene, camera);
  requestAnimationFrame(frame);
}

function setPollRate(ms) {
  pollMs = [0, 5000, 10000, 30000].includes(ms) ? ms : 10000;
  try { localStorage.setItem("dt_map_poll", String(pollMs)); } catch { /* ignore */ }
  const sel = $("poll-rate");
  if (sel) sel.value = String(pollMs);
  if (pollTimer) { clearInterval(pollTimer); pollTimer = null; }
  if (siteTimer) { clearInterval(siteTimer); siteTimer = null; }
  if (pollMs > 0) {
    pollTimer = setInterval(poll, pollMs);
    siteTimer = setInterval(refreshSite, Math.max(pollMs, 10000));
  }
}

async function start() {
  for (const btn of document.querySelectorAll(".lang-switch button[data-lang]")) {
    btn.addEventListener("click", () => chooseLang(btn.dataset.lang));
  }
  try {
    const savedPoll = parseInt(localStorage.getItem("dt_map_poll") || "10000", 10);
    if ([0, 5000, 10000, 30000].includes(savedPoll)) pollMs = savedPoll;
  } catch { /* ignore */ }
  const sel = $("poll-rate");
  if (sel) {
    sel.value = String(pollMs);
    sel.addEventListener("change", () => setPollRate(parseInt(sel.value, 10)));
  }
  applyLang(lang, false);
  resize();
  await poll();
  if (snapshot && snapshot.off) { setPollRate(pollMs); return; }
  try {
    const r = await get("/api/models");
    modelIndex = await r.json();
  } catch (e) {
    lastBannerKey = "models_err"; lastBannerVars = { msg: e.message }; lastBannerCls = "warn";
    showBanner(tr("models_err", lastBannerVars), "warn");
  }
  await refreshGround(true);
  await refreshObjects();
  await poll();
  setPollRate(pollMs);
  requestAnimationFrame(frame);
}
start();
