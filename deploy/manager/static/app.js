"use strict";
// Dirt Town server manager: the page. Talks to dtmanager.py's /api.

const $ = (id) => document.getElementById(id);

function h(tag, props, ...kids) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (v == null || v === false) continue;
    if (k === "class") e.className = v;
    else if (k === "value") e.value = v;
    else if (k.startsWith("on")) e.addEventListener(k.slice(2), v);
    else if (k in e && typeof v !== "string") e[k] = v;
    else e.setAttribute(k, v === true ? "" : v);
  }
  for (const kid of kids.flat()) if (kid != null && kid !== false) e.append(kid instanceof Node ? kid : String(kid));
  return e;
}

async function api(path, opts = {}) {
  const post = opts.body !== undefined || opts.raw !== undefined;
  const init = { method: post ? "POST" : "GET", headers: {}, credentials: "same-origin" };
  if (post) init.headers["X-DT"] = "1";
  if (opts.raw !== undefined) {
    init.body = opts.raw;
    init.headers["Content-Type"] = "application/octet-stream";
  } else if (post) {
    init.body = JSON.stringify(opts.body);
    init.headers["Content-Type"] = "application/json";
  }
  const r = await fetch(path, init);
  let data = null;
  try { data = await r.json(); } catch { /* not JSON */ }
  if (!r.ok) throw new Error((data && data.error) || `${r.status} ${r.statusText}`);
  return data;
}

let bannerTimer = null;
function banner(msg, kind = "ok", extra = null) {
  const b = $("banner");
  b.className = `banner ${kind}`;
  b.replaceChildren(msg, extra ? " " : "", extra || "");
  clearTimeout(bannerTimer);
  if (kind === "ok" && !extra) bannerTimer = setTimeout(() => b.classList.add("hidden"), 8000);
}
const fail = (e) => banner(e.message || String(e), "bad");

// A yes/no box in the page, in place of confirm() and prompt(), which some browsers block or
// answer by themselves. Resolves to true (or the typed text, with input) for OK, null for Cancel.
let askDone = null;
function ask(message, { ok = "OK", danger = false, input = null } = {}) {
  if (askDone) askDone(null);
  const dlg = $("ask"), field = $("ask-input");
  $("ask-text").textContent = message;
  $("ask-field").classList.toggle("hidden", !input);
  if (input) {
    $("ask-label").textContent = input.label || "";
    field.value = input.value || "";
    field.placeholder = input.placeholder || "";
  }
  $("ask-ok").textContent = ok;
  $("ask-ok").className = danger ? "danger-fill" : "primary";
  return new Promise((resolve) => {
    askDone = (v) => {
      askDone = null;
      if (dlg.open) dlg.close();
      resolve(v);
    };
    dlg.showModal();
    (input ? field : $("ask-ok")).focus();
  });
}

function askSetup() {
  const answer = (v) => askDone && askDone(v);
  $("ask-form").onsubmit = (ev) => { ev.preventDefault(); answer($("ask-field").classList.contains("hidden") ? true : $("ask-input").value); };
  $("ask-cancel").onclick = () => answer(null);
  $("ask").oncancel = (ev) => { ev.preventDefault(); answer(null); };  // Esc
  $("ask").onclick = (ev) => { if (ev.target === $("ask")) answer(null); };  // a click on the backdrop
}

function duration(s) {
  if (s == null) return "–";
  s = Math.max(0, Math.round(s));
  const d = Math.floor(s / 86400), hh = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  if (d) return `${d} d ${hh} h`;
  if (hh) return `${hh} h ${String(m).padStart(2, "0")} min`;
  if (m) return `${m} min ${s % 60} s`;
  return `${s} s`;
}
const ago = (t) => (t ? `${duration(Date.now() / 1000 - t)} ago` : "–");
const when = (t) => new Date(t * 1000).toLocaleString();
function bytes(n) {
  if (n < 1024) return `${n} B`;
  if (n < 1048576) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / 1048576).toFixed(1)} MB`;
}
const pct = (v) => `${v < 10 ? v.toFixed(1) : Math.round(v)}%`;
const warnSeconds = () => Math.max(0, Math.min(600, parseInt($("warn").value || "10", 10) || 0));

// ---- state and header ---------------------------------------------------------------------------
let state = null;

function isUp() {
  return state && ["starting", "running"].includes(state.process.state);
}

function pillFor(st) {
  const p = st.process, s = st.server;
  if (p.job) return [p.job + "…", "warn"];
  switch (p.state) {
    case "running": return ["Hosting", "ok"];
    case "starting": return [s ? "Loading the site" : "Starting", "warn"];
    case "stopping": return ["Stopping", "warn"];
    case "setup": return ["Waiting for a public IP address (Settings)", "bad"];
    case "exited":
      return [p.next_start_at ? `Exited, restarting in ${duration(p.next_start_at - st.now)}` : "Exited", "bad"];
    default: return ["Stopped", ""];
  }
}

function playerCount(s) {
  const n = s.players_connected, of = Math.max(0, s.cap - 1);
  return `${n} of ${of} player${of === 1 ? "" : "s"}`;
}

function renderHeader() {
  const p = state.process, s = state.server;
  const name = (s && s.name) || state.config.name || "Dirt Town server";
  $("title").textContent = name;
  document.title = `${name} · Dirt Town server`;
  let [text, kind] = pillFor(state);
  if (!p.job && p.state === "running" && s) text += ` · ${playerCount(s)}`;
  $("pill").textContent = text;
  $("pill").className = `pill ${kind}`;
  const busy = !!p.job;
  $("btn-start").disabled = busy || isUp() || p.state === "stopping";
  $("btn-stop").disabled = busy || !isUp();
  $("btn-restart").disabled = busy || !isUp();
  $("btn-kill").disabled = !isUp() && p.state !== "stopping";
  $("site-restart-label").textContent = isUp() ? "Restart now" : "Start now";
  $("foot").textContent = `dtmanager ${state.version}` + (state.server ? ` · shim ${state.server.version}, game build ${state.server.build_id}` : "");
}

function kv(dl, rows) {
  dl.replaceChildren(...rows.filter(Boolean).flatMap(([k, v]) => [h("dt", {}, k), h("dd", {}, v)]));
}

function copyButton(text) {
  return h("button", {
    class: "small", type: "button",
    onclick: async (ev) => {
      try { await navigator.clipboard.writeText(text); ev.target.textContent = "Copied"; }
      catch { ev.target.textContent = "Select and copy"; }
      setTimeout(() => (ev.target.textContent = "Copy"), 1500);
    },
  }, "Copy");
}

const notRunning = () => (state.process.state === "stopping" ? "The server is stopping." : "The server is not running.");

function renderOverview() {
  const p = state.process, s = state.server, c = state.config, m = state.metrics || {}, u = state.usage || {};
  const join = s ? `+connect ${s.server_id}` : null;
  const lastExit = p.last_exit
    ? `status ${p.last_exit.code} ${ago(p.last_exit.at)}${p.last_exit.requested ? " (asked for)" : ""}, after ${duration(p.last_exit.uptime_s)}` +
      (p.last_exit.fatal ? `. The game said: ${p.last_exit.fatal}` : "")
    : null;
  const auto = h("label", { class: "inline" },
    h("input", {
      type: "checkbox", checked: p.auto_restart,
      onchange: (e) => api("/api/server", { body: { action: "auto_restart", on: e.target.checked } }).then(refresh, fail),
    }), "start it again if it exits");
  kv($("status"), [
    ["State", pillFor(state)[0]],
    ["Site", c.site_label || c.site || "none (the game's menu)"],
    ["Save", c.save === "new" ? "start over (this start only, then its latest save)" : c.save || "the latest"],
    s && ["Host", s.host],
    join && ["Join", h("span", {}, h("code", {}, join), " ", copyButton(join))],
    s && ["Address", `${s.endpoint}`],
    s && ["Players", `${playerCount(s)} connected (player_cap ${s.cap} counts the server's own seat)`],
    p.started_at && isUp() && ["Up for", duration(state.now - p.started_at)],
    s && ["Patches", h("span", {}, ...s.patches.map((x, i) =>
      h("span", { title: x.detail }, (i ? ", " : ""), x.applied ? x.name : `${x.name} (off)`)))],
    lastExit && ["Last exit", lastExit],
    ["Restarts", h("span", {}, `${p.restarts} `, auto)],
    p.last_job && !p.last_job.ok && ["Last task", `${p.last_job.title} failed: ${p.last_job.error}`],
    // While the site loads, the game is too busy to answer the console: only an error once it hosts.
    p.state === "running" && state.console_error && ["Console", state.console_error],
    p.pending_game_settings.length && ["Waiting", `game settings for the next start: ${p.pending_game_settings.join(", ")}`],
  ]);

  // The game log's figures belong to this run only once it has written one since starting.
  const fresh = isUp() && m.age_s != null && p.started_at && state.now - m.age_s > p.started_at;
  const t = fresh ? m.tick : null, g = fresh ? m.gpu : null;
  const up = isUp(), gu = u.gpu;
  const engines = gu && Object.entries(gu.engines || {}).filter(([, v]) => v > 0)
    .map(([e, v]) => `${e} ${pct(v)}`).join(", ");
  const gpuText = !up ? "–"
    : !gu ? "none: llvmpipe does the GPU work on the CPU"
    : gu.busy == null ? (gu.driver === "nvidia" ? "in use (its busy figure needs nvidia-smi in the container)" : "measuring…")
    : `${pct(gu.busy)} busy` + (engines && Object.keys(gu.engines).length > 1 ? ` (${engines})` : "") +
      (gu.scope === "gpu" ? ", the whole GPU" : "");
  kv($("metrics"), [
    ["CPU", !up || u.cpu_percent == null ? "–" : `${pct(u.cpu_percent)} of ${u.cpus} CPUs (${u.cpu_cores.toFixed(2)} cores)`],
    ["GPU", up && gu && gu.name ? h("span", {}, gpuText, h("span", { class: "muted" }, ` · ${gu.name}`)) : gpuText],
    up && gu && gu.vram_mb > 0 && ["Video memory", `${(gu.vram_mb / 1024).toFixed(1)} GB`],
    ["Memory", !up || u.rss_mb == null ? "–" : `${(u.rss_mb / 1024).toFixed(1)} GB in ${u.processes} processes`],
    t && ["Ticks", `${(t.ticks / 60).toFixed(1)} a second (${t.ticks} in the last minute)`],
    t && ["Tick time", `${t.mean_ms.toFixed(1)} ms average, ${t.p99_ms.toFixed(1)} ms slow ones`],
    t && ["Frames", `${t.fps.toFixed(1)} a second`],
    g && ["GPU work", `${g.mean_ms.toFixed(1)} ms a frame` +
      (t && t.fps > 0 ? ` (${pct((100 * g.mean_ms * t.fps) / 1000)} of the frame time)` : "")],
    t && t.graphics && ["Graphics", `${t.graphics}, ${t.scale}%, ${t.px} px`],
    fresh && m.sent && ["Sent", `${bytes(m.sent.bytes_per_s)}/s to each player`],
  ]);
  $("metrics-note").textContent = !isUp() ? notRunning()
    : fresh ? `From the game log ${m.log}, written ${duration(m.age_s)} ago. The game logs these once a minute.`
    : "The game logs these once a minute, the first about a minute after the site opens.";

  const players = s ? s.players : [];
  $("pcount").textContent = s ? `${players.length} connected` : "";
  const head = h("tr", {}, ["#", "Name", "SteamID", "Address", "State", "Ping", "Quality", "Time", ""].map((x, i) =>
    h("th", { class: i >= 5 && i <= 7 ? "num" : "" }, x)));
  const rows = players.map((r) => h("tr", {},
    h("td", {}, r.index), h("td", {}, r.name || h("span", { class: "muted" }, "(no dtclient)")),
    h("td", { class: "mono" }, r.steam_id), h("td", { class: "mono" }, r.address), h("td", {}, r.state),
    h("td", { class: "num" }, r.ping_ms >= 0 ? `${r.ping_ms} ms` : "–"),
    h("td", { class: "num" }, r.quality >= 0 ? r.quality.toFixed(2) : "–"),
    h("td", { class: "num" }, duration(r.connected_s)),
    h("td", { class: "actions" },
      h("button", { class: "small", onclick: () => kick(r) }, "Kick"),
      h("button", { class: "small danger", onclick: () => ban(r) }, "Ban"))));
  $("players").replaceChildren(h("thead", {}, head), h("tbody", {},
    rows.length ? rows : h("tr", {}, h("td", { class: "empty", colSpan: 9 }, isUp() ? "Nobody is connected." : notRunning()))));
}

async function command(line) {
  const r = await api("/api/console", { body: { line } });
  return r.reply;
}

async function kick(r) {
  const reason = await ask(`Kick ${r.name || r.steam_id}?`,
    { ok: "Kick", danger: true, input: { label: "Reason shown to them", value: "kicked by the server" } });
  if (reason === null) return;
  try { banner(await command(`kick ${r.conn} ${reason}`)); refresh(); } catch (e) { fail(e); }
}

async function ban(r) {
  const reason = await ask(`Ban ${r.name || r.steam_id} and kick them?`,
    { ok: "Ban", danger: true, input: { label: "Reason", placeholder: "optional" } });
  if (reason === null) return;
  try { banner(await command(`ban ${r.index} ${reason}`)); refresh(); } catch (e) { fail(e); }
}

let lastJob = null;
async function refresh() {
  try {
    state = await api("/api/state");
    renderHeader();
    renderOverview();
    // A finished task (a site switch, a save put in place) changes what the Site and Saves tabs show.
    const job = state.process.job;
    if (lastJob && !job && (tab === "site" || tab === "saves")) loaders[tab]();
    lastJob = job;
  } catch (e) {
    $("pill").textContent = "No answer from the manager";
    $("pill").className = "pill bad";
  }
}

async function serverAction(action) {
  const seconds = warnSeconds();
  const verbs = { stop: "Stop", restart: "Restart", kill: "Kill" };
  if (action === "kill" &&
      !await ask("End the game at once? It does not save, and players drop without a warning.", { ok: "Kill", danger: true })) return;
  if ((action === "stop" || action === "restart") && state && state.server && state.server.players_connected &&
      !await ask(`${verbs[action]} the server? ${state.server.players_connected} player(s) are warned for ${seconds} s.`,
        { ok: verbs[action] })) return;
  try {
    await api("/api/server", { body: { action, seconds } });
    banner(`${verbs[action] || "Start"}: under way`);
    refresh();
  } catch (e) { fail(e); }
}

// ---- site ---------------------------------------------------------------------------------------
let levels = null;

async function loadSite() {
  try { levels = await api("/api/levels"); } catch (e) { return fail(e); }
  const cur = levels.site;
  const known = levels.sites.some((s) => s.id === cur);
  $("site-current").textContent = cur
    ? `Now: ${(levels.sites.find((s) => s.id === cur) || { label: cur }).label}, ${levels.save === "new" ? "starting over" : levels.save ? `save ${levels.save}` : "its latest save"}`
    : "Now: no site; the game starts at its menu.";
  $("site-custom").value = known ? "" : cur;
  // Another site starts from its latest save: a save choice (above all "start over") never
  // carries over from one site to the next.
  $("site-list").replaceChildren(...levels.sites.map((s) => h("label", { class: "choice" },
    h("input", { type: "radio", name: "site", value: s.id, checked: s.id === cur, onchange: () => { $("site-custom").value = ""; renderSaves(""); } }),
    h("span", {}, s.label, h("small", {}, s.kind)))));
  renderSaves(levels.save);
}

function chosenSite() {
  const custom = $("site-custom").value.trim();
  if (custom) return custom;
  const r = document.querySelector("input[name=site]:checked");
  return r ? r.value : "";
}

function renderSaves(selected) {
  const site = chosenSite();
  const stem = site.replace(/^.*[\\/]/, "").replace(/\.toml$/, "");
  const files = levels.saves.filter((s) => s.site === stem);
  const sel = selected !== undefined ? selected : (document.querySelector("input[name=save]:checked") || {}).value || "";
  const opt = (value, title, sub) => h("label", { class: "choice" },
    h("input", { type: "radio", name: "save", value, checked: value === sel || (value === "" && sel === "latest") }),
    h("span", {}, title, h("small", {}, sub)));
  $("save-list").replaceChildren(
    opt("", "Latest save", files.length ? `${files[0].name}, ${ago(files[0].mtime)}` : "none yet: the site starts fresh"),
    opt("new", "Start over", "the site new, for this one start; its saves stay, and later starts continue the new one"),
    ...files.map((f) => opt(f.name, f.name, `${bytes(f.size)}, ${when(f.mtime)}`)));
}

async function applySite() {
  const site = chosenSite();
  const save = (document.querySelector("input[name=save]:checked") || {}).value || "";
  const restart = $("site-restart").checked;
  const seconds = warnSeconds();
  const up = isUp();
  const what = site ? (levels.sites.find((s) => s.id === site) || { label: site }).label : "no site (the game's menu)";
  const from = save === "new" ? "started over" : save ? `from ${save}` : "from its latest save";
  let msg = !restart ? `Host ${what}, ${from}, at the server's next start?`
    : up ? `Host ${what}, ${from}, now?\nPlayers are warned for ${seconds} s, the game saves the current site as it closes, and the server restarts.`
    : `Start the server with ${what}, ${from}?`;
  if (save === "new") msg += "\nStarting over makes the site new for this one start; its saves stay (Saves tab), and later starts continue the new one.";
  if (!await ask(msg, { ok: !restart ? "Set" : up ? "Switch" : "Start", danger: save === "new" })) return;
  try {
    await api("/api/level", { body: { site, save, restart, seconds } });
    banner(!restart ? `${what} is set for the next start` : up ? `Switching to ${what}: the server is restarting` : `Starting the server with ${what}`);
    setTimeout(loadSite, 1000);
    refresh();
  } catch (e) { fail(e); }
}

// ---- settings -----------------------------------------------------------------------------------
let settings = null;
const changed = new Map(); // id -> value
const gameChanged = new Map();
let activeSettingsGroup = localStorage.getItem("dt_settings_tab") || "server";
let autoSaveTimer = null;
let autoSaveToastTimer = null;

const SETTINGS_GROUPS = [
  { id: "server",      label: "Server",           secs: ["server", "host", "steam"] },
  { id: "perf",        label: "Render & Network", secs: ["render", "net"] },
  { id: "autorestart", label: "Auto-Restart",     secs: ["autorestart"] },
  { id: "map",         label: "Map & Advanced",   secs: ["map", "autohost", "autosave"] },
  { id: "game",        label: "Game",             secs: [] },
];

function isAutoSaveOn() {
  return localStorage.getItem("dt_settings_autosave") === "1";
}

function setAutoSaveState(msg, autoHideMs = 0) {
  const el = $("autosave-toast");
  if (!el) return;
  clearTimeout(autoSaveToastTimer);
  if (!msg) {
    el.classList.remove("show");
    return;
  }
  el.textContent = msg;
  el.classList.toggle("err", msg.includes("Error"));
  el.classList.add("show");
  if (autoHideMs > 0) {
    autoSaveToastTimer = setTimeout(() => el.classList.remove("show"), autoHideMs);
  }
}

function applySettingsSubtab(groupId) {
  activeSettingsGroup = groupId;
  localStorage.setItem("dt_settings_tab", groupId);
  const g = SETTINGS_GROUPS.find((x) => x.id === groupId) || SETTINGS_GROUPS[0];
  document.querySelectorAll("#settings-subtabs .subtab").forEach((b) => {
    b.classList.toggle("active", b.dataset.group === g.id);
    b.setAttribute("aria-selected", b.dataset.group === g.id ? "true" : "false");
  });
  document.querySelectorAll("#settings-form .card").forEach((c) => {
    c.classList.toggle("hidden", !g.secs.includes(c.dataset.section));
  });
  const gameCard = $("settings-card-game");
  if (gameCard) gameCard.classList.toggle("hidden", g.id !== "game");
}

function renderSettingsSubtabs() {
  const bar = $("settings-subtabs");
  if (!bar) return;
  bar.replaceChildren(...SETTINGS_GROUPS.map((g) => {
    const dirty = g.id === "game"
      ? gameChanged.size > 0
      : g.secs.some((s) => [...changed.keys()].some((k) => k.startsWith(s + ".")));
    return h("button", {
      type: "button",
      class: "subtab" + (g.id === activeSettingsGroup ? " active" : "") + (dirty ? " dirty" : ""),
      role: "tab",
      "data-group": g.id,
      onclick: () => applySettingsSubtab(g.id),
    }, g.label, dirty ? h("span", { class: "dot" }, " ●") : "");
  }));
  const as = $("settings-autosave");
  if (as) {
    as.checked = isAutoSaveOn();
    as.onchange = () => {
      localStorage.setItem("dt_settings_autosave", as.checked ? "1" : "0");
      setAutoSaveState("");
      if (as.checked && (changed.size || gameChanged.size)) scheduleAutoSave();
      updateSavebar();
    };
  }
}

function scheduleAutoSave() {
  if (!isAutoSaveOn()) return;
  clearTimeout(autoSaveTimer);
  setAutoSaveState("Saving...");
  autoSaveTimer = setTimeout(() => {
    if (changed.size || gameChanged.size) saveSettings(true);
  }, 1200);
}

function fieldInput(kind, value, onchange, opts = {}) {
  if (kind === "bool") {
    return h("input", { type: "checkbox", checked: !!value, disabled: opts.disabled, onchange: (e) => onchange(e.target.checked) });
  }
  if (kind === "list") {
    return h("textarea", { value: (value || []).join("\n"), oninput: (e) => onchange(e.target.value.split("\n").map((x) => x.trim()).filter(Boolean)) });
  }
  if (kind === "int" || kind === "float") {
    return h("input", {
      type: "number", value: String(value), step: kind === "float" ? "any" : "1", disabled: opts.disabled,
      min: opts.min ?? undefined, max: opts.max ?? undefined,
      oninput: (e) => e.target.value !== "" && onchange(kind === "int" ? parseInt(e.target.value, 10) : parseFloat(e.target.value)),
    });
  }
  return h("input", {
    type: kind === "secret" ? "password" : "text", value: value ?? "", disabled: opts.disabled,
    placeholder: kind === "secret" ? "unchanged" : "", autocomplete: kind === "secret" ? "new-password" : "off",
    oninput: (e) => onchange(e.target.value),
  });
}

function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }

async function loadSettings() {
  try { settings = await api("/api/settings"); } catch (e) { return fail(e); }
  changed.clear();
  gameChanged.clear();
  const bySection = {};
  for (const k of settings.schema) (bySection[k.section] ||= []).push(k);
  const cards = Object.entries(settings.sections).map(([sec, title]) => {
    const rows = (bySection[sec] || []).flatMap((k) => {
      const orig = settings.values[k.id];
      const wrap = h("div", { class: "field" });
      const label = h("div", { class: "label" }, k.label,
        h("span", { class: k.live ? "tag live" : "tag" }, k.live ? "applies at once" : "on restart"),
        h("small", {}, `${k.section}.${k.key}`));
      const input = fieldInput(k.kind, k.kind === "secret" ? "" : orig, (v) => {
        if (k.kind === "secret" ? v === "" : same(v, orig)) changed.delete(k.id); else changed.set(k.id, v);
        label.style.color = changed.has(k.id) ? "var(--accent)" : "";
        updateSavebar();
      }, { min: k.min, max: k.max });
      if (k.kind === "secret" && orig) input.placeholder = "set; type to change";
      wrap.append(input, k.help ? h("div", { class: "help" }, k.help) : "");
      return [label, wrap];
    });
    return h("div", { class: "card", "data-section": sec }, h("h2", {}, title), h("div", { class: "fields" }, rows));
  });
  $("settings-form").replaceChildren(...cards);

  const g = settings.game;
  $("game-path").textContent = g.path
    ? `The game's own settings, ${g.path}. The game reads them as it starts, so changes wait for a restart.`
    : "The game's data folder is unknown: set [server] public_ip.";
  const gameRow = (s) => {
    const label = h("div", { class: "label" }, s.key, s.managed ? h("span", { class: "tag" }, "set by low_settings") : "");
    const field = h("div", { class: "field" }, fieldInput(s.kind, s.value, (v) => {
      if (same(v, s.value)) gameChanged.delete(s.key); else gameChanged.set(s.key, v);
      label.style.color = gameChanged.has(s.key) ? "var(--accent)" : "";
      updateSavebar();
    }, { disabled: s.managed }),
    s.help ? h("div", { class: "help" }, s.help) : "",
    s.managed ? h("div", { class: "help" }, "Written at every start while [render] low_settings and offscreen are on.") : "");
    return [label, field];
  };
  const main = g.values.filter((s) => !s.player_side), player = g.values.filter((s) => s.player_side);
  $("game-form").replaceChildren(
    h("div", { class: "fields" }, main.flatMap(gameRow)),
    player.length ? h("details", {}, h("summary", {}, "Player-side settings (no effect on a server)"),
      h("div", { class: "fields" }, player.flatMap(gameRow))) : "");
  updateSavebar();
  renderSettingsSubtabs();
  applySettingsSubtab(activeSettingsGroup);
}

function updateSavebar() {
  const n = changed.size + gameChanged.size;
  $("savebar").classList.toggle("hidden", n === 0 || isAutoSaveOn());
  $("savebar-text").textContent = `${n} unsaved change${n === 1 ? "" : "s"}`;
  renderSettingsSubtabs();
  if (n > 0 && isAutoSaveOn()) scheduleAutoSave();
}

async function saveSettings(isAuto = false) {
  clearTimeout(autoSaveTimer);
  try {
    const parts = [];
    let restartNeeded = false;
    if (changed.size) {
      const r = await api("/api/settings", { body: { values: Object.fromEntries(changed) } });
      if (r.live.length) parts.push(`Applied now: ${r.live.map((x) => `${x.id} (${x.reply})`).join("; ")}.`);
      if (r.restart.length) { parts.push(`On restart: ${r.restart.join(", ")}.`); restartNeeded = true; }
      if (isAuto && settings) {
        for (const [k, v] of changed.entries()) settings.values[k] = v;
        changed.clear();
      }
    }
    if (gameChanged.size) {
      const r = await api("/api/game-settings", { body: { values: Object.fromEntries(gameChanged) } });
      parts.push(`Game settings saved${r.restart ? " for the next start" : ""}.`);
      restartNeeded ||= r.restart;
      if (isAuto && settings && settings.game) {
        for (const s of settings.game.values) {
          if (gameChanged.has(s.key)) s.value = gameChanged.get(s.key);
        }
        gameChanged.clear();
      }
    }
    if (isAuto) {
      updateSavebar();
      setAutoSaveState(restartNeeded ? "Saved ✓ (restart needed)" : "Saved ✓", 4000);
      refresh();
      return;
    }
    const btn = restartNeeded && isUp() ? h("button", { class: "small", onclick: () => serverAction("restart") }, "Restart now") : null;
    banner(`Saved. ${parts.join(" ")}`, "ok", btn);
    loadSettings();
    refresh();
  } catch (e) {
    if (isAuto) setAutoSaveState("Error!", 4000);
    fail(e);
  }
}

// ---- saves --------------------------------------------------------------------------------------
async function loadSaves() {
  let r;
  try { r = await api("/api/saves"); } catch (e) { return fail(e); }
  const link = (kind, name) => h("a", { href: `/api/saves/file?kind=${kind}&name=${encodeURIComponent(name)}`, download: name }, "Download");
  const table = (el, rows, kind) => {
    const head = h("tr", {}, ["Name", "Site", "Size", "Changed", ""].map((x, i) => h("th", { class: i === 2 ? "num" : "" }, x)));
    const body = rows.map((f) => h("tr", {},
      h("td", { class: "mono" }, f.name), h("td", {}, f.site), h("td", { class: "num" }, bytes(f.size)),
      h("td", { title: when(f.mtime) }, ago(f.mtime)),
      h("td", { class: "actions" }, link(kind, f.name), " ",
        kind === "backup" ? h("button", { class: "small", onclick: () => restore(f.name) }, "Restore") : "",
        h("button", { class: "small danger", onclick: () => removeSave(kind, f.name) }, kind === "backup" ? "Delete" : "Remove"))));
    el.replaceChildren(h("thead", {}, head), h("tbody", {}, body.length ? body : h("tr", {}, h("td", { class: "empty", colSpan: 5 }, "None."))));
  };
  table($("saves"), r.saves, "saves");
  table($("backups"), r.backups, "backup");
}

async function removeSave(kind, name) {
  const msg = kind === "backup"
    ? `Delete the backup ${name} for good? This cannot be undone.`
    : `Move ${name} to the backups?${isUp() ? ` The server restarts for it (players warned for ${warnSeconds()} s).` : ""}`;
  if (!await ask(msg, { ok: kind === "backup" ? "Delete" : "Remove", danger: true })) return;
  try {
    await api("/api/saves/remove", { body: { kind, name, restart: kind === "saves" && isUp(), seconds: warnSeconds() } });
    banner(kind === "backup" ? `Deleted ${name}` : `Moving ${name} to the backups`);
    setTimeout(loadSaves, 800);
  } catch (e) { fail(e); }
}

async function restore(name) {
  const target = name.replace(/-\d{8}-\d{6}(?:-\d+)?(?=\.save$)/, "");
  if (!await ask(`Restore ${name} as ${target}? The current ${target} moves to the backups.` +
      (isUp() ? ` The server restarts for it (players warned for ${warnSeconds()} s).` : ""), { ok: "Restore" })) return;
  try {
    await api("/api/saves/restore", { body: { name, restart: isUp(), seconds: warnSeconds() } });
    banner(`Restoring ${target}`);
    setTimeout(loadSaves, 800);
    refresh();
  } catch (e) { fail(e); }
}

async function upload(ev) {
  ev.preventDefault();
  const file = $("upload-file").files[0];
  if (!file) return banner("Choose a .save file first", "bad");
  const restart = $("upload-restart").checked && isUp();
  try {
    await api(`/api/saves/upload?name=${encodeURIComponent(file.name)}&restart=${restart ? 1 : 0}&seconds=${warnSeconds()}`, { raw: file });
    banner(`Uploaded ${file.name}${restart ? "; the server restarts to put it in place" : ""}`);
    $("upload-file").value = "";
    setTimeout(loadSaves, 800);
  } catch (e) { fail(e); }
}

// ---- bans ---------------------------------------------------------------------------------------
async function loadBans() {
  let r;
  try { r = await api("/api/bans"); } catch (e) { return fail(e); }
  $("bans-source").textContent = r.source === "console"
    ? "From the running server. Bans take effect at once."
    : "From the ban file (the server is not running). Changes are read at the next start.";
  const items = r.lines.filter((l) => !l.startsWith("#")).map((l) => {
    const entry = l.split("#")[0].trim();
    return h("li", {}, h("span", {}, l), h("button", { class: "small", onclick: () => unban(entry) }, "Unban"));
  });
  $("bans").replaceChildren(...(items.length ? items : [h("li", { class: "muted" }, "Nobody is banned.")]));
}

async function unban(entry) {
  if (!await ask(`Unban ${entry}?`, { ok: "Unban" })) return;
  try { banner((await api("/api/bans", { body: { action: "remove", entry } })).reply); loadBans(); } catch (e) { fail(e); }
}

async function addBan(ev) {
  ev.preventDefault();
  const entry = $("ban-entry").value.trim(), note = $("ban-note").value.trim();
  try {
    banner((await api("/api/bans", { body: { action: "add", entry, note } })).reply);
    $("ban-entry").value = $("ban-note").value = "";
    loadBans();
  } catch (e) { fail(e); }
}

// ---- console ------------------------------------------------------------------------------------
const history = [];
let histPos = 0;

async function sendConsole(ev) {
  ev.preventDefault();
  const line = $("console-in").value.trim();
  if (!line) return;
  history.push(line);
  histPos = history.length;
  $("console-in").value = "";
  const out = $("console-out");
  out.append(h("span", { class: "cmd" }, `> ${line}\n`));
  try { out.append(`${await command(line)}\n`); } catch (e) { out.append(`${e.message}\n`); }
  out.scrollTop = out.scrollHeight;
}

function consoleKeys(ev) {
  if (ev.key === "ArrowUp" && histPos > 0) { histPos--; ev.target.value = history[histPos]; ev.preventDefault(); }
  if (ev.key === "ArrowDown") { histPos = Math.min(history.length, histPos + 1); ev.target.value = history[histPos] || ""; ev.preventDefault(); }
}

// ---- logs ---------------------------------------------------------------------------------------
async function loadLog() {
  const out = $("log-out");
  const atEnd = out.scrollTop + out.clientHeight >= out.scrollHeight - 30;
  try {
    const r = await api(`/api/log?source=${$("log-source").value}&lines=${$("log-lines").value}`);
    $("log-path").textContent = r.path || "";
    out.textContent = r.lines.join("\n") || "(empty)";
    if (atEnd) out.scrollTop = out.scrollHeight;
  } catch (e) { out.textContent = e.message; }
}

// ---- tabs and start-up --------------------------------------------------------------------------
const loaders = { site: loadSite, settings: loadSettings, saves: loadSaves, bans: loadBans, logs: loadLog };
let tab = "overview";

function showTab() {
  const want = location.hash.slice(1) || "overview";
  tab = $(`tab-${want}`) ? want : "overview";
  for (const a of document.querySelectorAll("#tabs a")) a.classList.toggle("active", a.getAttribute("href") === `#${tab}`);
  for (const s of document.querySelectorAll(".tab")) s.classList.toggle("active", s.id === `tab-${tab}`);
  $("savebar").classList.toggle("hidden", tab !== "settings" || changed.size + gameChanged.size === 0);
  if (loaders[tab]) loaders[tab]();
  if (tab === "console") $("console-in").focus();
}

document.addEventListener("DOMContentLoaded", () => {
  askSetup();
  $("btn-start").onclick = () => serverAction("start");
  $("btn-stop").onclick = () => serverAction("stop");
  $("btn-restart").onclick = () => serverAction("restart");
  $("btn-kill").onclick = () => serverAction("kill");
  $("say-form").onsubmit = async (ev) => {
    ev.preventDefault();
    const text = $("say").value.trim();
    if (!text) return;
    try { banner(await command(`say ${text}`)); $("say").value = ""; } catch (e) { fail(e); }
  };
  $("site-apply").onclick = applySite;
  $("site-custom").oninput = () => {
    if ($("site-custom").value.trim()) for (const r of document.querySelectorAll("input[name=site]")) r.checked = false;
    renderSaves("");
  };
  $("settings-save").onclick = saveSettings;
  $("settings-revert").onclick = loadSettings;
  $("upload-form").onsubmit = upload;
  $("ban-form").onsubmit = addBan;
  $("console-form").onsubmit = sendConsole;
  $("console-in").onkeydown = consoleKeys;
  $("log-refresh").onclick = loadLog;
  $("log-source").onchange = loadLog;
  $("log-lines").onchange = loadLog;
  window.addEventListener("hashchange", showTab);
  window.addEventListener("beforeunload", (e) => { if (changed.size + gameChanged.size) e.preventDefault(); });
  showTab();
  refresh();
  setInterval(() => {
    refresh();
    if (tab === "logs" && $("log-follow").checked) loadLog();
  }, 3000);
});
