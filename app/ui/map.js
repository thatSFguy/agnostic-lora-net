// The map: nodes where they are, and the links between them coloured by how well each side
// hears the other. Loaded after the main script and shares its globals (gw, names, selected…).
//
// A node's place is one of three kinds, each drawn with its own shape and colour:
// - reported: the 1 km map cell the node itself broadcasts (drawn as that area, with a dot);
// - placed:   where the operator put it on this map (kept in the app only, never sent);
// - estimated: worked out here from neighbours with a reported or placed position. Only ever
//   shown: never used to estimate another node, never written to a node, never sent anywhere.

let netMode = localStorage.getItem('netMode') || 'list';
let placed = {};                 // id -> {lat, lon, ts}
let placing = null;              // id being placed or moved
let moving = null;               // {at: [lat, lon]} while a node is dragged to a new spot
let picking = null;              // id whose Location setting is being picked on the map
const locDraft = {};             // id -> Location text typed or picked, not yet sent
const mapView = JSON.parse(localStorage.getItem('mapView') || 'null') || { cx: 0.5, cy: 0.5, scale: 512, fitted: false };
const canvas = $('#map'), ctx = canvas.getContext('2d');
let hits = [];                   // what the pointer can hover: nodes and links

document.querySelectorAll('#netmode button').forEach((b) => b.onclick = () => {
  netMode = b.dataset.m; localStorage.setItem('netMode', netMode); render();
});
function showMap(on) {
  $('#leftbd').hidden = on; $('#mapwrap').hidden = !on;
  document.querySelectorAll('#netmode button').forEach((b) => b.classList.toggle('on', b.dataset.m === netMode));
}
async function loadPlaced() { try { placed = await invoke('placed_list'); } catch (e) { placed = {}; } }
if (invoke) loadPlaced().then(render);

// ---- geometry: Web Mercator, world 0..1 ----
const cssv = (v) => getComputedStyle(document.documentElement).getPropertyValue(v).trim();
function merc(lat, lon) {
  const s = Math.sin(Math.max(-85, Math.min(85, lat)) * Math.PI / 180);
  return [(lon + 180) / 360, 0.5 - Math.log((1 + s) / (1 - s)) / (4 * Math.PI)];
}
function unmerc(x, y) {
  return [Math.atan(Math.sinh(Math.PI * (1 - 2 * y))) * 180 / Math.PI, x * 360 - 180];
}
function toXY(lat, lon) {
  const [x, y] = merc(lat, lon);
  return [canvas.clientWidth / 2 + (x - mapView.cx) * mapView.scale, canvas.clientHeight / 2 + (y - mapView.cy) * mapView.scale];
}
function fromXY(px, py) {
  return unmerc(mapView.cx + (px - canvas.clientWidth / 2) / mapView.scale, mapView.cy + (py - canvas.clientHeight / 2) / mapView.scale);
}
function metersPerPx() {
  const lat = Math.atan(Math.sinh(Math.PI * (1 - 2 * mapView.cy)));
  return 40075016.7 * Math.cos(lat) / mapView.scale;
}
function distM(a, b) {
  const r = Math.PI / 180, dl = (b.lat - a.lat) * r, dn = (b.lon - a.lon) * r;
  const h = Math.sin(dl / 2) ** 2 + Math.cos(a.lat * r) * Math.cos(b.lat * r) * Math.sin(dn / 2) ** 2;
  return 2 * 6371000 * Math.asin(Math.sqrt(h));
}
const km = (m) => m < 1000 ? `${Math.round(m / 10) * 10} m` : `${(m / 1000).toFixed(m < 10000 ? 1 : 0)} km`;
function saveView() { localStorage.setItem('mapView', JSON.stringify(mapView)); }

// ---- the 1 km cell a node broadcasts ----
function cellInfo(text) {
  if (!text || !window.SixCell) return null;
  const r = SixCell.fromText(text);
  if (r.err !== 'OK') return null;
  const c = SixCell.center(r.id), o = SixCell.outline(r.id, 4);
  return c.err === 'OK' ? { center: c.point, outline: o.err === 'OK' ? o.points : [] } : null;
}
function cellOf(p) {
  if (!p || !window.SixCell) return null;
  const r = SixCell.encode(p.lat, p.lon, 13);
  return r.err === 'OK' ? SixCell.toText(r.id).text : null;
}

// What the Location field holds, as the text to send: a cell, '' for none, or null if it is
// neither a cell nor "lat, lon".
const LATLON = /^\s*(-?\d+(?:\.\d+)?)\s*[, ]\s*(-?\d+(?:\.\d+)?)\s*$/;
function locText(t) {
  t = (t || '').trim();
  if (!t) return '';
  const m = LATLON.exec(t);
  if (m) { const lat = +m[1], lon = +m[2]; return Math.abs(lat) <= 90 && Math.abs(lon) <= 180 ? cellOf({ lat, lon }) : null; }
  return cellInfo(t.toUpperCase()) ? t.toUpperCase() : null;
}
function locWhere(t) {
  const c = locText(t);
  if (c == null) return '<span class="err">Not a map cell or a latitude, longitude.</span>';
  if (!c) return '';
  const i = cellInfo(c), ll = `${i.center.lat.toFixed(4)}, ${i.center.lon.toFixed(4)}`;
  return LATLON.test(t) ? `Cell <b>${esc(c)}</b>, centred on ${ll}` : `Centred on ${ll}`;
}
const canCommand = (v) => gw && gw.running && gw.key_pub && v.acl === 'allowed';

// ---- who hears whom ----
// hears(a, b): how well a hears b, from a's own report if it has one, else from b's report of
// how well a hears it. {q, rssi, snr, from} or null when not heard, undefined when unknown.
function nbrOf(a, b) { const s = gw.nodes[a] && gw.nodes[a].status; return s ? s.nbrs.find((x) => x.id === b) : undefined; }
function hears(a, b) {
  const own = nbrOf(a, b);
  if (own) return own.q_rx == null ? null : { q: own.q_rx, rssi: own.rssi, snr: own.snr, from: a };
  const their = nbrOf(b, a);
  if (their) return their.q_tx == null ? null : { q: their.q_tx, from: b };
  return undefined;
}
function links() {
  const seen = new Map();
  for (const v of Object.values(gw.nodes)) for (const x of (v.status ? v.status.nbrs : [])) {
    const key = [v.id, x.id].sort().join('|');
    if (seen.has(key)) continue;
    const [a, b] = key.split('|');
    const ab = hears(a, b), ba = hears(b, a);
    const qs = [ab, ba].filter((h) => h).map((h) => h.q);
    let kind;
    if (ab === null || ba === null) kind = 'oneway';
    else if (!qs.length) continue;
    else { const m = Math.min(...qs); kind = m >= 80 ? 'good' : m >= 40 ? 'weak' : 'poor'; }
    seen.set(key, { a, b, ab, ba, kind });
  }
  return [...seen.values()];
}
const LINK = {
  good: { color: '--good', short: 'good', text: 'both hear each other well (80% or more)' },
  weak: { color: '--warn', short: 'weak', text: 'weak (40–79% of packets heard)' },
  poor: { color: '--bad', short: 'poor', text: 'poor (under 40%)' },
  oneway: { color: '--bad', short: 'one way', text: 'one way: one side does not hear the other', dash: [6, 5] },
};

// ---- where each node is ----
function positions() {
  const pos = {};
  for (const v of Object.values(gw.nodes)) {
    const c = cellInfo(v.status && v.status.cell);
    if (c) pos[v.id] = { kind: 'reported', lat: c.center.lat, lon: c.center.lon, outline: c.outline, cell: v.status.cell };
    else if (placed[v.id]) pos[v.id] = { kind: 'placed', lat: placed[v.id].lat, lon: placed[v.id].lon };
  }
  // estimates rest only on reported or placed neighbours, never on other estimates
  const known = { ...pos };
  for (const v of Object.values(gw.nodes)) {
    if (pos[v.id]) continue;
    const from = [];
    for (const k of Object.keys(known)) {
      const h1 = hears(v.id, k), h2 = hears(k, v.id);
      if (!h1 && !h2) continue;
      const snrs = [h1, h2].filter((h) => h && h.snr != null).map((h) => h.snr);
      const snr = snrs.length ? Math.max(...snrs) : null;
      from.push({ id: k, p: known[k], snr, w: snr == null ? 5 : Math.max(1, Math.min(30, snr + 15)) });
    }
    if (!from.length) continue;
    const W = from.reduce((t, f) => t + f.w, 0);
    const lat = from.reduce((t, f) => t + f.p.lat * f.w, 0) / W, lon = from.reduce((t, f) => t + f.p.lon * f.w, 0) / W;
    const spread = Math.max(...from.map((f) => distM({ lat, lon }, f.p)));
    // honest about what it doesn't know: wide with one neighbour, narrower with several
    const r = from.length === 1 ? 5000 : Math.max(2000, spread * 1.2);
    // with one neighbour there is no point to put it at, only an area around that neighbour
    pos[v.id] = { kind: 'estimated', lat, lon, r, from, single: from.length === 1 };
  }
  return pos;
}

function mapLine(v) {
  const p = gw && positions()[v.id];
  if (placing === v.id) return '<span class="muted">click on the map where it is…</span>';
  if (!p) return '<span class="muted">not on the map</span> · <button class="link" id="mapplace">place it</button>';
  if (p.kind === 'reported') return `its own cell ${esc(p.cell)} (about 1 km)`;
  if (p.kind === 'placed') {
    const c = cellOf(p), s = v.status || {};
    const sendIt = c && c !== s.cell && canCommand(v)
      ? `<div><button id="mapsend"${v.pending ? ' disabled' : ''} title="Signs and sends Location = ${esc(c)} to the node, which then broadcasts it to everyone in range">Send this place to the node as its location (cell ${esc(c)})</button></div>` : '';
    return `placed by you · <button class="link" id="mapplace">move</button> · <button class="link" id="mapunplace">remove</button>${sendIt}`;
  }
  return `<span style="color:var(--est)">estimated</span> from ${p.from.map((f) => esc(names[f.id] || shortId(f.id))).join(', ')} · <button class="link" id="mapplace">place it</button>`;
}
function bindMapLine(v) {
  const p = $('#mapplace'); if (p) p.onclick = () => startPlacing(v.id);
  const sn = $('#mapsend'); if (sn) sn.onclick = () => { const c = cellOf(placed[v.id]); if (c) send('loc', c); };
  const u = $('#mapunplace'); if (u) u.onclick = async () => { await invoke('place_node', { id: v.id, lat: null, lon: null }); await loadPlaced(); setKey = null; render(); };
}

// ---- picking a node's Location setting on the map ----
function startPicking(id) {
  if (placing) stopPlacing();
  picking = id; netMode = 'map'; localStorage.setItem('netMode', 'map');
  const el = $('#placing');
  el.hidden = false;
  el.innerHTML = `<b>Click where ${esc(names[id] || shortId(id))} should say it is</b>${streets ? '' : ' (turn on the street map to see where you click)'}
    <div class="note">This fills in its Location setting with the 1 km cell there. Nothing is sent until you press Set.</div>
    <div style="margin-top:5px"><button id="placecancel">Cancel</button></div>`;
  $('#placecancel').onclick = stopPicking;
  canvas.classList.add('placing');
  setKey = null; render();
}
function stopPicking() { picking = null; $('#placing').hidden = true; canvas.classList.remove('placing'); setKey = null; render(); }

// ---- placing a node by hand ----
function startPlacing(id) {
  if (picking) stopPicking();
  placing = id; netMode = 'map'; localStorage.setItem('netMode', 'map');
  const el = $('#placing');
  el.hidden = false;
  const reports = !!cellInfo(gw.nodes[id] && gw.nodes[id].status && gw.nodes[id].status.cell);
  const onMap = reports || placed[id];
  el.innerHTML = `<b>${onMap ? `Drag ${esc(names[id] || shortId(id))} to its new spot, or click there` : `Click where ${esc(names[id] || shortId(id))} is`}</b>${streets ? '' : ' (turn on the street map to see where you click)'}
    ${reports ? '<div class="note">It reports its own location, so the new spot becomes a new Location for you to send to it.</div>' : ''}
    <div style="margin-top:5px;display:flex;gap:6px;align-items:center;flex-wrap:wrap">or type latitude, longitude
    <input id="placell" placeholder="37.82, -122.48"><button id="placeset" class="primary">Set</button><button id="placecancel">Cancel</button></div>
    <div class="note">Kept on this computer only. Once it is placed, its details offer to send the place to the node as its Location.</div>`;
  $('#placecancel').onclick = stopPlacing;
  $('#placeset').onclick = () => {
    const m = /^\s*(-?\d+(?:\.\d+)?)\s*[, ]\s*(-?\d+(?:\.\d+)?)\s*$/.exec($('#placell').value);
    if (!m) { $('#placell').focus(); return; }
    dropAt(id, +m[1], +m[2], null, true);
  };
  canvas.classList.add('placing');
  setKey = null; render();
}
function stopPlacing() { placing = null; moving = null; $('#placing').hidden = true; canvas.classList.remove('placing'); setKey = null; render(); }
// Where a node is dropped: a node that reports its own cell gets a new Location to send (its
// reported cell stays where it is drawn until it changes); any other node is placed here.
async function dropAt(id, lat, lon, at, centre) {
  if (cellInfo(gw.nodes[id] && gw.nodes[id].status && gw.nodes[id].status.cell)) {
    const c = cellOf({ lat, lon }); if (c) locDraft[id] = c;
    selected = id; stopPlacing();
  } else await place(lat, lon, centre);
  if (at) openMenu(id, at[0], at[1]);
}
async function place(lat, lon, centre) {
  const id = placing;
  try { await invoke('place_node', { id, lat, lon }); } catch (e) { alert(e); return; }
  await loadPlaced();
  if (centre) { const [x, y] = merc(lat, lon); mapView.cx = x; mapView.cy = y; if (mapView.scale < 256 * 2 ** 12) mapView.scale = 256 * 2 ** 13; saveView(); }
  selected = id; stopPlacing();
}

// ---- street tiles, through the app's cache ----
const TILE_BASE = navigator.userAgent.includes('Windows') ? 'http://tiles.localhost/' : 'tiles://localhost/';
const tileImgs = new Map();
let streets = localStorage.getItem('streets') === '1';
$('#streets').checked = streets;
$('#streets').onchange = () => { streets = $('#streets').checked; localStorage.setItem('streets', streets ? '1' : '0'); if (placing) startPlacing(placing); drawMap(); };
function drawTiles(w, h) {
  const z = Math.max(0, Math.min(19, Math.round(Math.log2(mapView.scale / 256))));
  const n = 2 ** z, size = mapView.scale / n;
  const x0 = Math.floor((mapView.cx - w / 2 / mapView.scale) * n), x1 = Math.floor((mapView.cx + w / 2 / mapView.scale) * n);
  const y0 = Math.max(0, Math.floor((mapView.cy - h / 2 / mapView.scale) * n)), y1 = Math.min(n - 1, Math.floor((mapView.cy + h / 2 / mapView.scale) * n));
  for (let ty = y0; ty <= y1; ty++) for (let tx = x0; tx <= x1; tx++) {
    const key = `${z}/${((tx % n) + n) % n}/${ty}`;
    let img = tileImgs.get(key);
    if (!img) { img = new Image(); img.onload = () => drawMap(); img.src = `${TILE_BASE}${key}.png`; tileImgs.set(key, img); }
    if (img.complete && img.naturalWidth) {
      const x = Math.floor(w / 2 + (tx / n - mapView.cx) * mapView.scale), y = Math.floor(h / 2 + (ty / n - mapView.cy) * mapView.scale);
      ctx.drawImage(img, x, y, Math.ceil(size) + 1, Math.ceil(size) + 1);
    }
  }
  // one light wash so the links and markers stand out from the streets
  ctx.fillStyle = matchMedia('(prefers-color-scheme: dark)').matches ? 'rgba(17,22,27,.55)' : 'rgba(255,255,255,.45)';
  ctx.fillRect(0, 0, w, h);
}

function fitMap(pos) {
  const pts = Object.values(pos).filter((p) => p.kind !== 'estimated').map((p) => merc(p.lat, p.lon));
  if (!pts.length) return false;
  let a = Infinity, b = -Infinity, c = Infinity, d = -Infinity;
  for (const [x, y] of pts) { a = Math.min(a, x); b = Math.max(b, x); c = Math.min(c, y); d = Math.max(d, y); }
  mapView.cx = (a + b) / 2; mapView.cy = (c + d) / 2;
  const w = canvas.clientWidth, h = canvas.clientHeight;
  // leave room for the tray (top left) and the legend (bottom left), and for names
  const L = Math.min(w / 3, ($('#tray').offsetWidth || 0) + 30), B = ($('#legend').offsetHeight || 90) + 30, T = 50, Rr = 140;
  mapView.scale = Math.min((w - L - Rr) / Math.max(b - a, 1e-7), (h - T - B) / Math.max(d - c, 1e-7), 256 * 2 ** 15);
  mapView.cx -= (L - Rr) / 2 / mapView.scale; mapView.cy -= (T - B) / 2 / mapView.scale;
  mapView.fitted = true; saveView();
  return true;
}

// ---- markers: shape says the kind as much as colour does ----
function marker(kind, x, y, sel) {
  const r = sel ? 8 : 6.5;
  ctx.lineWidth = 2; ctx.setLineDash([]);
  ctx.beginPath();
  if (kind === 'reported') { ctx.arc(x, y, r, 0, Math.PI * 2); ctx.fillStyle = cssv('--accent'); ctx.fill(); ctx.strokeStyle = cssv('--panel'); ctx.stroke(); }
  else if (kind === 'placed') { ctx.rect(x - r, y - r, 2 * r, 2 * r); ctx.fillStyle = cssv('--placed'); ctx.fill(); ctx.strokeStyle = cssv('--panel'); ctx.stroke(); }
  else { // estimated: hollow, dashed triangle
    ctx.moveTo(x, y - r * 1.25); ctx.lineTo(x + r * 1.15, y + r * 0.8); ctx.lineTo(x - r * 1.15, y + r * 0.8); ctx.closePath();
    ctx.fillStyle = cssv('--panel'); ctx.fill(); ctx.setLineDash([3, 2]); ctx.strokeStyle = cssv('--est'); ctx.stroke(); ctx.setLineDash([]);
  }
  if (sel) { ctx.beginPath(); ctx.arc(x, y, r + 6, 0, Math.PI * 2); ctx.lineWidth = 2; ctx.strokeStyle = cssv('--accent'); ctx.stroke(); }
}

function drawMap() {
  if (!gw || $('#mapwrap').hidden) return;
  const dpr = window.devicePixelRatio || 1, w = canvas.clientWidth, h = canvas.clientHeight;
  if (!w || !h) return;
  canvas.width = w * dpr; canvas.height = h * dpr;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  const pos = positions();
  if (moving && moving.at && placing) pos[placing] = { ...(pos[placing] || {}), kind: pos[placing] && pos[placing].kind === 'reported' ? 'reported' : 'placed', lat: moving.at[0], lon: moving.at[1], outline: [] };
  const needFit = !mapView.fitted;
  $('#attr').hidden = !streets;
  if (streets) drawTiles(w, h);
  const mpp = metersPerPx();
  hits = [];
  // areas: a reported cell, and the circle an estimate could be anywhere in
  for (const [id, p] of Object.entries(pos)) {
    if (p.kind === 'reported' && p.outline.length) {
      ctx.beginPath();
      p.outline.forEach((q, i) => { const [x, y] = toXY(q.lat, q.lon); i ? ctx.lineTo(x, y) : ctx.moveTo(x, y); });
      ctx.closePath(); ctx.globalAlpha = 0.12; ctx.fillStyle = cssv('--accent'); ctx.fill(); ctx.globalAlpha = 0.6;
      ctx.lineWidth = 1; ctx.strokeStyle = cssv('--accent'); ctx.stroke(); ctx.globalAlpha = 1;
    } else if (p.kind === 'estimated') {
      const [x, y] = toXY(p.lat, p.lon);
      ctx.beginPath(); ctx.arc(x, y, Math.max(12, p.r / mpp), 0, Math.PI * 2);
      ctx.globalAlpha = 0.07; ctx.fillStyle = cssv('--est'); ctx.fill(); ctx.globalAlpha = 0.7;
      ctx.setLineDash([5, 5]); ctx.lineWidth = 1.5; ctx.strokeStyle = cssv('--est'); ctx.stroke(); ctx.setLineDash([]); ctx.globalAlpha = 1;
    }
  }
  // links
  const ls = links();
  for (const l of ls) {
    const pa = pos[l.a], pb = pos[l.b];
    if (!pa || !pb || pa.single || pb.single) continue;
    const [x1, y1] = toXY(pa.lat, pa.lon), [x2, y2] = toXY(pb.lat, pb.lon);
    const touches = selected && (l.a === selected || l.b === selected);
    const guess = pa.kind === 'estimated' || pb.kind === 'estimated';
    ctx.globalAlpha = guess ? 0.4 : (selected && !touches ? 0.35 : 1);
    ctx.lineWidth = touches ? 3.5 : 2.2; ctx.lineCap = 'round';
    ctx.setLineDash(LINK[l.kind].dash || []);
    ctx.strokeStyle = cssv(LINK[l.kind].color);
    ctx.beginPath(); ctx.moveTo(x1, y1); ctx.lineTo(x2, y2); ctx.stroke();
    ctx.setLineDash([]); ctx.globalAlpha = 1;
    hits.push({ link: l, x1, y1, x2, y2, guess, d: guess ? null : distM(pa, pb) });
    // with a node selected, its links say how well each side hears the other
    if (touches) {
      const other = l.a === selected ? l.b : l.a;
      const out = hears(other, selected), inn = hears(selected, other);
      const t = `${inn === null ? '✕' : inn ? inn.q + '%' : '?'} / ${out === null ? '✕' : out ? out.q + '%' : '?'}`;
      const mx = (x1 + x2) / 2, my = (y1 + y2) / 2;
      ctx.font = '600 11px system-ui'; const tw = ctx.measureText(t).width;
      ctx.fillStyle = cssv('--panel'); ctx.fillRect(mx - tw / 2 - 4, my - 8, tw + 8, 16);
      ctx.fillStyle = cssv('--ink'); ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.fillText(t, mx, my);
    }
  }
  // nodes, with names
  ctx.font = '12px system-ui'; ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
  const order = Object.entries(pos).sort((a, b) => (a[0] === selected) - (b[0] === selected));
  const around = {};
  for (const [id, p] of order) {
    let [x, y] = toXY(p.lat, p.lon);
    if (p.single) {
      // name on the top of its dashed circle, stacked when several share one neighbour
      const k = p.from[0].id, i = around[k] = (around[k] || 0) + 1;
      y = y - Math.max(12, p.r / mpp) + 4 + (i - 1) * 16;
      const t = `${names[id] || shortId(id)}: somewhere around ${names[k] || shortId(k)}`;
      ctx.font = (id === selected ? '600 ' : '') + '12px system-ui'; ctx.textAlign = 'center';
      ctx.lineWidth = 3; ctx.strokeStyle = cssv('--panel'); ctx.strokeText(t, x, y);
      ctx.fillStyle = cssv('--est'); ctx.fillText(t, x, y); ctx.textAlign = 'left'; ctx.font = '12px system-ui';
      const tw = ctx.measureText(t).width;
      hits.push({ node: id, p, x, y, w: tw / 2 + 4 });
      continue;
    }
    marker(p.kind, x, y, id === selected);
    const name = names[id] || shortId(id);
    const t = p.kind === 'estimated' ? `${name} (estimated)` : name;
    ctx.lineWidth = 3; ctx.strokeStyle = cssv('--panel'); ctx.strokeText(t, x + 11, y);
    ctx.fillStyle = p.kind === 'estimated' ? cssv('--est') : cssv('--ink'); ctx.fillText(t, x + 11, y);
    hits.push({ node: id, p, x, y });
  }
  drawDraft();
  drawScale(w, h, mpp);
  // the tray: nodes not on the map
  const missing = Object.values(gw.nodes).filter((v) => !pos[v.id] || pos[v.id].kind === 'estimated');
  $('#tray').innerHTML = missing.length ? `<div class="muted" style="margin-bottom:3px">Not placed${Object.keys(pos).length ? '' : ' — no node has a position yet'}</div>` +
    missing.map((v) => `<div class="r"><span>${label(v.id)}${pos[v.id] ? ' <span style="color:var(--est)">est.</span>' : ''}</span>
      <button data-place="${esc(v.id)}"${placing === v.id ? ' class="primary"' : ''}>Place</button></div>`).join('') : '';
  $('#tray').hidden = !!placing;
  $('#tray').querySelectorAll('button[data-place]').forEach((b) => b.onclick = () => startPlacing(b.dataset.place));
  renderLegend(pos, ls);
  if (needFit && fitMap(pos)) drawMap();   // now the overlays have their size
}

// The cell typed or picked for the selected node's Location but not sent: an outline only, no
// marker, so it never reads as where the node is.
function drawDraft() {
  const v = selected && gw.nodes[selected];
  if (!v || locDraft[v.id] == null) return;
  const c = locText(locDraft[v.id]);
  if (!c || c === (v.status || {}).cell) return;
  const i = cellInfo(c); if (!i || !i.outline.length) return;
  ctx.beginPath();
  i.outline.forEach((q, k) => { const [x, y] = toXY(q.lat, q.lon); k ? ctx.lineTo(x, y) : ctx.moveTo(x, y); });
  ctx.closePath(); ctx.setLineDash([3, 3]); ctx.lineWidth = 1.5; ctx.strokeStyle = cssv('--ink'); ctx.stroke(); ctx.setLineDash([]);
  const pts = i.outline.map((q) => toXY(q.lat, q.lon)), top = Math.min(...pts.map((q) => q[1]));
  const cx = pts.reduce((a, q) => a + q[0], 0) / pts.length, t = `${names[v.id] || shortId(v.id)}: Location ${c}, not sent`;
  ctx.font = '11.5px system-ui, sans-serif'; ctx.textBaseline = 'alphabetic'; ctx.textAlign = 'center'; ctx.lineWidth = 3;
  const half = ctx.measureText(t).width / 2, tx = Math.max(half + 6, Math.min(canvas.clientWidth - half - 6, cx)), ty = Math.max(16, top - 6);
  ctx.strokeStyle = cssv('--panel'); ctx.strokeText(t, tx, ty);
  ctx.fillStyle = cssv('--ink'); ctx.fillText(t, tx, ty); ctx.textAlign = 'left';
}
function drawScale(w, h, mpp) {
  const nice = [10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000, 500000, 1e6, 2e6].find((n) => n >= mpp * 60) || 2e6;
  const px = nice / mpp, x0 = w - 14 - px, y0 = h - (streets ? 30 : 14);
  ctx.strokeStyle = cssv('--ink'); ctx.lineWidth = 2; ctx.setLineDash([]);
  ctx.beginPath(); ctx.moveTo(x0, y0 - 4); ctx.lineTo(x0, y0); ctx.lineTo(x0 + px, y0); ctx.lineTo(x0 + px, y0 - 4); ctx.stroke();
  ctx.fillStyle = cssv('--ink'); ctx.textAlign = 'right'; ctx.textBaseline = 'alphabetic'; ctx.font = '11px system-ui';
  ctx.fillText(km(nice), w - 14, y0 - 6);
}

function renderLegend(pos, ls) {
  const kinds = new Set(Object.values(pos).map((p) => p.kind));
  const lk = new Set(ls.filter((l) => pos[l.a] && pos[l.b]).map((l) => l.kind));
  const sw = {
    reported: '<svg width="14" height="14"><circle cx="7" cy="7" r="5.5" fill="var(--accent)"/></svg>',
    placed: '<svg width="14" height="14"><rect x="1.5" y="1.5" width="11" height="11" fill="var(--placed)"/></svg>',
    estimated: '<svg width="14" height="14"><path d="M7 1.5 L13 12 L1 12 Z" fill="none" stroke="var(--est)" stroke-width="1.6" stroke-dasharray="3 2"/></svg>',
  };
  const line = (k) => `<svg width="22" height="10"><line x1="1" y1="5" x2="21" y2="5" stroke="var(${LINK[k].color})" stroke-width="2.4" ${LINK[k].dash ? 'stroke-dasharray="5 4"' : ''}/></svg>`;
  const rows = [];
  if (kinds.has('reported')) rows.push(`${sw.reported}reported by the node (1 km cell)`);
  if (kinds.has('placed')) rows.push(`${sw.placed}placed by you`);
  if (kinds.has('estimated')) rows.push(`${sw.estimated}<span style="color:var(--est)">estimated: a guess, somewhere in its dashed circle</span>`);
  const lrows = ['good', 'weak', 'poor', 'oneway'].filter((k) => lk.has(k)).map((k) => `<span style="white-space:nowrap">${line(k)}${LINK[k].short}</span>`);
  if (lrows.length) rows.push('Links: ' + lrows.join(' &nbsp;'));
  if (selected && lk.size) rows.push('<span class="muted">On its links: it hears / is heard</span>');
  $('#legend').innerHTML = rows.join('<br>');
  $('#legend').hidden = !rows.length;
}

// ---- pointer: pan, zoom, hover, select, place ----
function segDist(px, py, h) {
  const dx = h.x2 - h.x1, dy = h.y2 - h.y1, L = dx * dx + dy * dy || 1;
  const t = Math.max(0, Math.min(1, ((px - h.x1) * dx + (py - h.y1) * dy) / L));
  return Math.hypot(px - (h.x1 + t * dx), py - (h.y1 + t * dy));
}
function hitAt(mx, my) {
  const n = hits.filter((h) => h.node).find((h) => h.w ? Math.abs(h.x - mx) < h.w && Math.abs(h.y - my) < 9 : Math.hypot(h.x - mx, h.y - my) < 11);
  if (n) return n;
  return hits.filter((h) => h.link).map((h) => [segDist(mx, my, h), h]).filter(([d]) => d < 6).sort((a, b) => a[0] - b[0]).map((x) => x[1])[0];
}
function hearsText(a, b) {
  const h = hears(a, b), who = names[a] || shortId(a), whom = names[b] || shortId(b);
  if (h === null) return `${esc(who)} does not hear ${esc(whom)}`;
  if (!h) return `${esc(who)} hearing ${esc(whom)}: not reported`;
  return `${esc(who)} hears ${esc(whom)}: ${h.q}%${h.rssi ? ` · ${h.rssi} dBm · ${h.snr} dB` : ''}`;
}
function tipFor(h) {
  if (h.link) {
    const l = h.link;
    return `<b>${LINK[l.kind].text}</b><br>${hearsText(l.a, l.b)}<br>${hearsText(l.b, l.a)}${h.d != null ? `<br><span class="muted">${km(h.d)} apart</span>` : '<br><span class="muted">one end is estimated: no distance</span>'}`;
  }
  const p = h.p, name = esc(names[h.node] || shortId(h.node));
  if (p.kind === 'reported') return `<b>${name}</b><br>Reported by the node: somewhere in cell ${esc(p.cell)}, about 1 km across`;
  if (p.kind === 'placed') return `<b>${name}</b><br>Placed by you on this map`;
  return `<b>${name}</b> — <span style="color:var(--est)">estimated</span><br>From ${p.from.map((f) => `${esc(names[f.id] || shortId(f.id))}${f.snr != null ? ` (${f.snr} dB)` : ''}`).join(', ')}.
    Signal strength is a poor ruler: hills, height and antennas matter more than distance. Place it to replace the guess.`;
}
let drag = null;
canvas.addEventListener('pointerdown', (e) => {
  if (e.button !== 0) return;
  closeMenu();
  const b = canvas.getBoundingClientRect(), h = placing ? hitAt(e.clientX - b.left, e.clientY - b.top) : null;
  drag = { x: e.clientX, y: e.clientY, cx: mapView.cx, cy: mapView.cy, moved: false, node: h && h.node === placing ? placing : null };
  canvas.setPointerCapture(e.pointerId);
});
canvas.addEventListener('pointerup', (e) => {
  const d = drag; drag = null;
  const b = canvas.getBoundingClientRect(), mx = e.clientX - b.left, my = e.clientY - b.top;
  if (d && d.node && d.moved && placing) { const [lat, lon] = fromXY(mx, my); dropAt(placing, lat, lon, [mx, my], false); return; }
  if (!d || d.moved) { saveView(); return; }
  if (placing) { const [lat, lon] = fromXY(mx, my); dropAt(placing, lat, lon, [mx, my], false); return; }
  if (picking) { const [lat, lon] = fromXY(mx, my), c = cellOf({ lat, lon }); if (c) locDraft[picking] = c; selected = picking; stopPicking(); return; }
  const h = hitAt(mx, my);
  if (h && h.node) { selected = h.node; setKey = null; render(); }
});
canvas.addEventListener('pointermove', (e) => {
  const b = canvas.getBoundingClientRect(), mx = e.clientX - b.left, my = e.clientY - b.top;
  if (drag) {
    if (Math.hypot(e.clientX - drag.x, e.clientY - drag.y) > 3) drag.moved = true;
    if (drag.node) { if (drag.moved) { moving = { at: fromXY(mx, my) }; drawMap(); } return; }
    if (drag.moved) { mapView.cx = drag.cx - (e.clientX - drag.x) / mapView.scale; mapView.cy = drag.cy - (e.clientY - drag.y) / mapView.scale; mapView.fitted = true; drawMap(); }
    return;
  }
  const h = picking ? null : hitAt(mx, my), tip = $('#tip');
  if (placing) { tip.hidden = true; canvas.style.cursor = h && h.node === placing ? 'move' : 'crosshair'; return; }
  canvas.style.cursor = placing && h && h.node === placing ? 'move' : placing || picking ? 'crosshair' : h && h.node ? 'pointer' : 'grab';
  if (!h) { tip.hidden = true; return; }
  tip.innerHTML = tipFor(h); tip.hidden = false;
  tip.style.left = Math.min(mx + 14, b.width - tip.offsetWidth - 6) + 'px';
  tip.style.top = Math.min(my + 14, b.height - tip.offsetHeight - 6) + 'px';
});
canvas.addEventListener('pointerleave', () => { $('#tip').hidden = true; });
canvas.addEventListener('wheel', (e) => {
  e.preventDefault();
  const b = canvas.getBoundingClientRect(), mx = e.clientX - b.left - b.width / 2, my = e.clientY - b.top - b.height / 2;
  const wx = mapView.cx + mx / mapView.scale, wy = mapView.cy + my / mapView.scale;
  mapView.scale = Math.max(256, Math.min(256 * 2 ** 19, mapView.scale * (e.deltaY < 0 ? 1.25 : 0.8)));
  mapView.cx = wx - mx / mapView.scale; mapView.cy = wy - my / mapView.scale; mapView.fitted = true; saveView();
  drawMap();
}, { passive: false });
canvas.addEventListener('dblclick', () => { if (!placing && !picking && fitMap(positions())) drawMap(); });
window.addEventListener('resize', () => drawMap());
addEventListener('keydown', (e) => { if (e.key === 'Escape') { closeMenu(); if (placing) stopPlacing(); if (picking) stopPicking(); } });

// ---- right-click on a node: move it, send its place, remove it ----
function closeMenu() { $('#ctx').hidden = true; }
function openMenu(id, mx, my) {
  const v = gw.nodes[id]; if (!v) return;
  const s = v.status || {}, p = positions()[id], m = $('#ctx');
  const items = [];
  const sendable = canCommand(v);
  const why = !gw.key_pub ? 'load the controller key' : v.acl === 'pending' ? 'approve the node first' : v.acl !== 'allowed' ? 'wait until its identity is verified' : '';
  const sendItem = (c, what) => sendable
    ? `<button data-act="send" data-cell="${esc(c)}"${v.pending ? ' disabled' : ''}>${what} (cell ${esc(c)})</button>`
    : `<div class="t">To write it to the node, ${why}.</div>`;
  if (p && p.kind === 'reported') {
    items.push(`<div class="t">It reports Location ${esc(s.cell)}</div>`);
    const d = locText(locDraft[id] ?? '');
    if (d && d !== s.cell) items.push(sendItem(d, 'Send the new Location to the node'));
    items.push('<button data-act="move">Move it…</button>');
  } else if (p && p.kind === 'placed') {
    const c = cellOf(p);
    if (c && c !== s.cell) items.push(sendItem(c, 'Write this place to the node as its Location'));
    items.push('<button data-act="move">Move it…</button>', '<button data-act="remove">Remove from the map</button>');
  } else {
    items.push('<button data-act="move">Place it…</button>');
  }
  items.push('<button data-act="details">Show its details</button>');
  m.innerHTML = `<div class="h">${esc(names[id] || shortId(id))}${p && p.kind === 'estimated' ? ' <span style="color:var(--est);font-weight:400">(estimated)</span>' : ''}</div>${items.join('')}`;
  m.hidden = false;
  const W = canvas.clientWidth, H = canvas.clientHeight;
  m.style.left = Math.max(4, Math.min(mx + 4, W - m.offsetWidth - 4)) + 'px';
  m.style.top = Math.max(4, Math.min(my + 4, H - m.offsetHeight - 4)) + 'px';
  m.querySelectorAll('button[data-act]').forEach((b) => b.onclick = async () => {
    closeMenu();
    const a = b.dataset.act;
    if (a === 'move') { selected = id; startPlacing(id); }
    else if (a === 'remove') { await invoke('place_node', { id, lat: null, lon: null }); await loadPlaced(); setKey = null; render(); }
    else if (a === 'send') { selected = id; setKey = null; render(); delete locDraft[id]; send('loc', b.dataset.cell); }
    else { selected = id; setKey = null; render(); }
  });
}
canvas.addEventListener('contextmenu', (e) => {
  e.preventDefault();
  if (placing || picking) return;
  const b = canvas.getBoundingClientRect(), mx = e.clientX - b.left, my = e.clientY - b.top, h = hitAt(mx, my);
  $('#tip').hidden = true;
  if (h && h.node) { selected = h.node; setKey = null; render(); openMenu(h.node, mx, my); } else closeMenu();
});
