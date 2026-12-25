// remote.js: signed commands and firmware updates for nodes out of reach, sent through
// the node on USB (index.html, "Remote nodes"). Uses the connection, the controller key
// and the helpers of hub.js.
//
// A command is ver | cmd | target id (16) | arguments | counter (4, LE), signed with the
// controller key (Ed25519 over "AGN-CTRL-1" + those bytes) and flooded by the local node's
// `ctrlsend <hex>`. A node obeys it only if it holds the matching public key (`ctrlkey`).
// The counter must rise with every command; it is the wall-clock second, never reused.
'use strict';
const CTRL_DOMAIN = new TextEncoder().encode('AGN-CTRL-1');
const FWX_CHUNK = 192, FWX_STATE = ['idle','erasing','receiving','staged','bad hash'];
const SET_NAMES = {1:'restart',2:'name',3:'beacon interval',5:'sleep',6:'low-battery cut-off',7:'controller key',8:'firmware manifest',9:'firmware install',10:'location'};
const hexOf = b => [...b].map(x=>x.toString(16).padStart(2,'0')).join('');

function rlog(m){ const el=$('remLog'); el.textContent=(el.textContent+m+'\n').split('\n').slice(-300).join('\n'); el.scrollTop=el.scrollHeight; }
function ctrlNextCounter() {
  const last = parseInt(localStorage.getItem('agn-ctrl-counter') || '0', 10) || 0;
  const c = Math.max(last + 1, Math.floor(Date.now() / 1000));
  localStorage.setItem('agn-ctrl-counter', String(c));
  return c;
}
function remTarget() {
  const t = $('rem_target').value.trim().toUpperCase();
  if (!/^[0-9A-F]{32}$/.test(t)) { rlog('✗ target: enter the node id, 32 hex characters'); return null; }
  if (!provConnected) { rlog('✗ connect a node over USB first'); return null; }
  if (!ctrlKeys) { rlog('✗ this browser has no controller key'); return null; }
  return t;
}
async function ctrlSigned(body) {          // body: everything before the counter
  const counter = ctrlNextCounter(), u = new Uint8Array(body.length + 4);
  u.set(body); new DataView(u.buffer).setUint32(body.length, counter, true);
  const m = new Uint8Array(CTRL_DOMAIN.length + u.length); m.set(CTRL_DOMAIN); m.set(u, CTRL_DOMAIN.length);
  const sig = new Uint8Array(await crypto.subtle.sign({name:'Ed25519'}, ctrlKeys.priv, m));
  await prov.send('ctrlsend ' + hexOf(u) + hexOf(sig));
  return counter;
}
function ctrlHead(cmd, target, extra) {
  const b = new Uint8Array(18 + extra); b[0] = 2; b[1] = cmd;
  for (let i = 0; i < 16; i++) b[2 + i] = parseInt(target.substr(i * 2, 2), 16);
  return b;
}
async function ctrlCmd(target, cmd, arg) {              // POWER 1, CONFIRM 2
  const b = ctrlHead(cmd, target, 1); b[18] = arg & 0xFF;
  return ctrlSigned(b);
}
async function ctrlSet(target, key, val) {              // SET: key + 32-byte value
  const b = ctrlHead(7, target, 33); b[18] = key; b.set(val.subarray(0, 32), 19);
  return ctrlSigned(b);
}
const valU16 = (a, b) => { const v = new Uint8Array(32); new DataView(v.buffer).setUint16(0, a, true); new DataView(v.buffer).setUint16(2, b || 0, true); return v; };

// ---- lines from the node: acknowledgements, transfer status, known nodes ----
const remWaiters = [];
function remWait(re, ms) {
  return new Promise(res => { const w = { re, res }; remWaiters.push(w);
    setTimeout(() => { const i = remWaiters.indexOf(w); if (i >= 0) { remWaiters.splice(i, 1); res(null); } }, ms); });
}
const remPending = new Map();      // target -> power asked for, awaiting its provisional ack
const remNodes = new Map();        // id -> { hops, rssi, and from a status reply: fw, up, sf, pwr, batt, role, ble, read }
// Names are kept in this browser, so a node is recognised before it has been asked again.
let remNames = {}; try { remNames = JSON.parse(localStorage.getItem('agn-node-names') || '{}') || {}; } catch (e) {}
const remNaming = new Map();       // target -> name sent, awaiting its ack
function remNameSet(id, name) { if (name) remNames[id] = name; else delete remNames[id]; localStorage.setItem('agn-node-names', JSON.stringify(remNames)); }
const remLabel = id => remNames[id] ? remNames[id] + ' (' + id.slice(0, 8) + '…)' : id.slice(0, 8) + '…';
function remoteLine(t) {
  for (let i = 0; i < remWaiters.length; i++) { const m = t.match(remWaiters[i].re);
    if (m) { remWaiters.splice(i, 1)[0].res(m); break; } }
  let m;
  if ((m = t.match(/^\[ctrl\] ack ([0-9A-F]{32}) cmd=(\d+) applied=(-?\d+) provisional=(\d)/i))) {
    const id = m[1].toUpperCase(), cmd = +m[2], applied = +m[3];
    if (cmd === 7) { rlog('✓ ' + remLabel(id) + ' applied: ' + (SET_NAMES[applied] || 'setting ' + applied));
      if (applied === 2 && remNaming.has(id)) { remNameSet(id, remNaming.get(id)); remNaming.delete(id); remDraw(); } }
    else { rlog('✓ ' + remLabel(id) + ' power ' + applied + ' dBm' + (m[4] === '1' ? ' (confirming…)' : ''));
      if (m[4] === '1' && remPending.get(id) === applied) { remPending.delete(id); ctrlCmd(id, 2, applied); } }
  } else if (/^\[ctrl\] (REJECTED|command flooded)/.test(t)) rlog(t);
  // Known nodes: neighbours and routes from `info`, neighbours from `nbrdump`, and what each
  // node says about itself in a `status` reply. The `nbr` lines after a status reply are what
  // THAT node hears; only those of `info` (with myAlias=) are heard by the connected node.
  let n;
  if ((m = t.match(/^\s+nbr ([0-9A-F]{32}) .*myAlias=.*rssi=(-?\d+)/)) || (m = t.match(/^\[nbrs\] ([0-9A-F]{32}) .*rssi=(-?\d+)/))) {
    n = remNode(m[1]); n.hops = 1; n.rssi = +m[2]; remDraw();
  } else if ((m = t.match(/^\s+route dst=([0-9A-F]{32}) .*hops=(\d+)/))) {
    if (+m[2] > 0) { n = remNode(m[1]); n.hops = +m[2]; remDraw(); }
  } else if ((m = t.match(/^\[loc\] ([0-9A-F]{32}) cell=(none|[0-9A-HJKMNP-TV-Z]{6})$/))) {
    remNode(m[1]).cell = m[2] === 'none' ? '' : m[2]; remDraw();
  } else if ((m = t.match(/^\[set\] ([0-9A-F]{32}) lowbatt=(off|\d+\/\d+) beacon=(auto|\d+) sleep=([01])(?: board=(\S+))?/))) {
    // since firmware 0.19.0-6: the settings a status reply does not otherwise show
    n = remNode(m[1]); const lb = m[2] === 'off' ? null : m[2].split('/').map(Number);
    n.set = { lb, beacon: m[3] === 'auto' ? 0 : +m[3], sleep: m[4] === '1' };
    if (m[5]) { n.board = m[5]; if (m[1] === $('rem_target').value.trim().toUpperCase()) remBoard(n); }
    if (m[1] === $('rem_target').value.trim().toUpperCase() && lb) lbFill($('rem_cut'), $('rem_res'), lb[0], lb[1]);
  } else if ((m = t.match(/^\[status\] ([0-9A-F]{32}) (.*)$/))) {
    n = remNode(m[1]); const s = m[2], g = re => (s.match(re) || [])[1];
    n.fw = g(/\bfw=(\S+)/); n.up = +g(/\bup=(\d+)min/); n.sf = g(/\bsf=(\d+)/); n.pwr = g(/\bpwr=(-?\d+)/);
    const b = s.match(/\bbatt=(\d+)mV\/(\d+)%/); n.batt = b && +b[1] ? b[1] + ' mV (' + b[2] + '%)' : '';
    n.ble = g(/\bble=(\d)/) === '1';
    n.role = n.ble || g(/\brole=(\w+)/) === 'companion' ? 'companion' : 'repeater'; n.read = Date.now();
    remNameSet(m[1], (g(/\bname=(.*)$/) || '').trim());
    remDraw();
  }
}
// The node says which board it is: choose its image. One that is not in the list takes no image by radio.
function remBoard(n) { const s = $('rem_fw_board'), v = n.board; if (!fwRun && [...s.options].some(o => o.value === v)) s.value = v; }
const remBoardName = b => { const o = [...$('rem_fw_board').options].find(o => o.value === b); return o ? o.textContent : b; };
function remNode(id) { if (!remNodes.has(id)) remNodes.set(id, { hops: 0 }); return remNodes.get(id); }
function remDraw() {
  const box = $('rem_nodes'), sel = $('rem_target').value.trim().toUpperCase();
  const list = [...remNodes].filter(([id]) => id !== provNodeId);
  box.replaceChildren(...list.map(([id, n]) => {
    const b = document.createElement('button'), add = (tag, s) => { const e = document.createElement(tag); e.textContent = s; b.append(e); };
    b.className = 'rnode' + (id === sel ? ' on' : ''); b.type = 'button'; b.title = id;
    add('b', remNames[id] || (n.read ? 'no name set' : 'name not read yet'));
    add('span', id.slice(0, 8) + '…');
    add('span', n.hops > 1 ? n.hops + ' hops away' : !n.hops ? 'distance unknown' : 'direct' + (n.rssi !== undefined ? ', ' + n.rssi + ' dBm' : ''));
    if (n.batt) add('span', n.batt);
    if (n.fw) add('span', 'fw ' + n.fw);
    b.onclick = () => { if ($('rem_target').value !== id) { $('rem_read_txt').textContent = ''; $('rem_name').value = ''; } $('rem_target').value = id; if (n.board) remBoard(n); remDraw(); };
    return b; }));
  remInfo();
  if (provConnected) $('rem_list_txt').textContent = list.length ? list.length + (list.length === 1 ? ' node' : ' nodes') + '. Pick one:' : 'No other node heard yet.';
}
// The selected node: its name above every group of commands, and what it last said of itself.
function remInfo() {
  const id = $('rem_target').value.trim().toUpperCase(), ok = /^[0-9A-F]{32}$/.test(id), n = ok && remNodes.get(id), box = $('rem_info');
  for (const e of document.querySelectorAll('.rem_who')) e.textContent = !ok ? 'no node selected'
    : remNames[id] ? remLabel(id) : id.slice(0, 8) + (n && n.read ? '… (no name set)' : '… (name not read yet: press “Read from node”)');
  box.classList.toggle('hide', !(n && n.read)); if (!n || !n.read) return;
  const up = n.up < 60 ? n.up + ' min' : n.up < 2880 ? Math.floor(n.up / 60) + ' h ' + n.up % 60 + ' min' : Math.floor(n.up / 1440) + ' days';
  const rows = [['Name', remNames[id] || '(none set)'], ['Node id', id], ['Firmware', n.fw], ['Battery', n.batt || 'not measured'], ['Running for', up],
    ['TX power', n.pwr + ' dBm'], ['Spreading factor', 'SF' + n.sf], ['Bluetooth', n.ble ? 'on' : 'off'], ['Role', n.role], ['Location', n.cell],
    ...(n.board ? [['Board', remBoardName(n.board)]] : []),
    ...(n.set ? [['Low-battery cut-off', n.set.lb ? n.set.lb[0] + ' mV, resume ' + n.set.lb[1] + ' mV' : 'off'],
                 ['Beacon interval', n.set.beacon ? n.set.beacon + ' s' : 'automatic'], ['Sleep', n.set.sleep ? 'on' : 'off']]
              : [['Other settings', 'not reported (firmware before v0.20.0)']]),
    ['Distance', n.hops > 1 ? n.hops + ' hops' : !n.hops ? 'unknown' : 'direct' + (n.rssi !== undefined ? ', heard at ' + n.rssi + ' dBm' : '')],
    ['Read at', new Date(n.read).toLocaleTimeString()]];
  box.replaceChildren(...rows.flatMap(([k, v], i) => { const a = document.createElement('span'), b = document.createElement('div');
    a.textContent = k; if (k === 'Location') locShow(b, v); else b.textContent = v; if (!i) b.className = 'big'; return [a, b]; }));
}
// A node answers `status` at most once in 30 s, whoever asks, so keep asking for longer than that.
let remReading = false;
async function remRead() {
  const id = $('rem_target').value.trim().toUpperCase(), txt = $('rem_read_txt');
  if (!provConnected) { txt.textContent = 'Connect a node first.'; return; }
  if (!/^[0-9A-F]{32}$/.test(id)) { txt.textContent = 'Pick a node in the list first.'; return; }
  if (fwRun) { txt.textContent = 'Not during a firmware transfer.'; return; }
  if (id === provNodeId) { txt.textContent = 'That is the connected node itself: see “Flash & set up”.'; return; }
  if (remReading) return;
  remReading = true; $('rem_read').disabled = true;
  const t0 = Date.now(); let got = null;
  txt.textContent = 'Asking ' + remLabel(id) + '… this can take up to 40 seconds.';
  try {
    while (!got && provConnected && !fwRun && Date.now() - t0 < 42000) {
      const w = remWait(new RegExp('^\\[status\\] ' + id + ' '), 7000);
      await prov.send('status ' + id); got = await w; }
  } catch (e) {}
  remReading = false; $('rem_read').disabled = false;
  if (!got) { txt.textContent = '✗ ' + remLabel(id) + ' did not answer. It may be out of range or off.'; return; }
  txt.textContent = '';
  if ($('rem_target').value.trim().toUpperCase() === id) {           // start the forms from what the node has
    const n = remNodes.get(id); $('rem_name').value = remNames[id] || '';
    if (n.pwr !== undefined) { $('rem_pwr').value = n.pwr; $('rem_pwr_val').textContent = n.pwr; } }
}
$('rem_read').onclick = remRead;
function remConn(state, text) {
  const e = $('rem_conn'); e.textContent = text; e.className = 'pill' + (state ? ' ' + state : '');
  if (state === 'bad') rlog('✗ ' + text);
  if (state !== 'ok') { remRun++; remNodes.clear(); remDraw(); $('rem_list_txt').textContent = 'Connect a node to see the nodes it knows of.'; }
}
// Ask the connected node whom it knows, then each of them for its name, battery and version.
// Answers cross the radio, so the questions are spaced, and none are sent during a transfer.
let remRun = 0;
async function remList() {
  const run = ++remRun, pause = ms => new Promise(r => setTimeout(r, ms)), live = () => run === remRun && provConnected;
  $('rem_list_txt').textContent = 'Asking the connected node…';
  for (let i = 0; i < 3 && live(); i++) {
    await prov.send('info'); await pause(1500); if (!live()) return;
    if (provNodeId) break;
  }
  if (!live()) return;
  if (!provNodeId) { $('rem_list_txt').textContent = 'No answer.';
    $('rem_conn').textContent = 'port open, but no node answers'; $('rem_conn').className = 'pill warn';
    rlog('✗ the port opened but nothing on it answers like a node. Is it the right COM port?'); return; }
  $('rem_conn').textContent = 'connected: ' + $('provName').textContent + ' (' + provNodeId.slice(0, 8) + '…)'; $('rem_conn').className = 'pill ok';
  await prov.send('nbrdump'); await pause(1000); remDraw();
  for (const id of [...remNodes.keys()]) {
    if (!live() || fwRun) return;
    if (id === provNodeId) continue;
    const w = remWait(new RegExp('^\\[status\\] ' + id), 5000);
    await prov.send('status ' + id); await w;
  }
}

// ---- controller key: backup, restore ----
function remKeyShow() { if (ctrlKeys) { $('rem_pub').textContent = ctrlKeys.pubHex; } else setTimeout(remKeyShow, 300); }
remKeyShow();
$('rem_key_copy').onclick = () => { if (ctrlKeys) navigator.clipboard.writeText(ctrlKeys.pubHex).then(() => rlog('public key copied')); };
$('rem_key_export').onclick = () => {
  const bundle = { _warning: 'CONTAINS THE CONTROLLER PRIVATE KEY. Whoever has this file can command your nodes.',
    exported: new Date().toISOString(),
    controllerKey: JSON.parse(localStorage.getItem('agn-ctrl-key') || 'null'),
    controllerCounter: localStorage.getItem('agn-ctrl-counter') || '0' };
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([JSON.stringify(bundle, null, 2)], { type: 'application/json' }));
  a.download = 'rlm-controller-backup.json'; a.click();
};
$('rem_key_import').onclick = () => $('rem_key_file').click();
$('rem_key_file').onchange = async e => {
  const f = e.target.files[0]; if (!f) return;
  let d; try { d = JSON.parse(await f.text()); } catch (x) { rlog('✗ not a backup file'); return; }
  if (!d.controllerKey || !d.controllerKey.priv || !d.controllerKey.pub) { rlog('✗ the file holds no controller key'); return; }
  if (!confirm('Replace this browser\'s controller key with the one in the file?\n\nNodes set up with the current key will stop obeying this browser.')) return;
  localStorage.setItem('agn-ctrl-key', JSON.stringify(d.controllerKey));
  const c = Math.max(+d.controllerCounter || 0, +localStorage.getItem('agn-ctrl-counter') || 0);
  localStorage.setItem('agn-ctrl-counter', String(c));
  location.reload();
};

// ---- settings ----
$('rem_connect').onclick = async () => {
  if (provConnected && prov.usb) { remList(); return; }          // already connected under "Set up"
  if (await provConnect('usb')) { remConn('ok', 'connecting…'); remList(); } };
$('rem_target').oninput = remDraw;
$('rem_list').onclick = () => { if (provConnected) remList(); else remConn('bad', 'not connected: press “Connect a node” first'); };
$('rem_name_set').onclick = () => { const t = remTarget(); if (!t) return;
  const b = new TextEncoder().encode($('rem_name').value.trim());
  if (b.length > 20 || /[\x00-\x1f\x7f]/.test($('rem_name').value)) { rlog('✗ name: at most 20 bytes'); return; }
  const v = new Uint8Array(32); v.set(b); remNaming.set(t, $('rem_name').value.trim()); ctrlSet(t, 2, v); };
$('rem_beacon_set').onclick = () => { const t = remTarget(); if (!t) return;
  const s = Math.round(+$('rem_beacon').value || 0);
  if (s !== 0 && (s < 5 || s > 600)) { rlog('✗ beacon interval: 0 (automatic) or 5 to 600 seconds'); return; }
  ctrlSet(t, 3, valU16(s)); };
$('rem_sleep_on').onclick  = () => { const t = remTarget(); if (t) ctrlSet(t, 5, valU16(1)); };
$('rem_sleep_off').onclick = () => { const t = remTarget(); if (t) ctrlSet(t, 5, valU16(0)); };
$('rem_lb_set').onclick = () => { const t = remTarget(); if (!t) return;
  const cut = Math.round(+$('rem_cut').value || 0), res = Math.round(+$('rem_res').value || 0);
  if (cut < 2800 || cut > 4000 || (res !== 0 && res < cut + 150)) { rlog('✗ cut-off: 2800 to 4000 mV; resume empty or at least cut-off + 150 mV'); return; }
  ctrlSet(t, 6, valU16(cut, res)); };
lbPair($('rem_cut'), $('rem_res'));
$('rem_lb_off').onclick = () => { const t = remTarget(); if (t) ctrlSet(t, 6, valU16(0, 0)); };
$('rem_loc_set').onclick = () => { const t = remTarget(); if (!t) return; const c = locCell($('rem_loc').value);
  if (!c) { rlog('✗ location: ' + LOC_BAD); return; }
  const v = new Uint8Array(32); v.set(SixCell.toBytes(SixCell.fromText(c).id).bytes); ctrlSet(t, 10, v); };
$('rem_loc_off').onclick = () => { const t = remTarget(); if (t) ctrlSet(t, 10, new Uint8Array(32)); };
$('rem_pwr').oninput = () => { $('rem_pwr_val').textContent = $('rem_pwr').value; };
$('rem_pwr_set').onclick = () => { const t = remTarget(); if (!t) return;
  const p = +$('rem_pwr').value; remPending.set(t, p); ctrlCmd(t, 1, p); };
$('rem_reboot').onclick = () => { const t = remTarget(); if (!t) return;
  if (confirm('Restart ' + remLabel(t) + '? It is off the air for a few seconds.')) ctrlSet(t, 1, new Uint8Array(32)); };

// ---- BLAKE2b (RFC 7693), for the image hash in the firmware manifest ----
function blake2b(data, outlen) {
  const M = (1n << 64n) - 1n, rot = (x, n) => ((x >> n) | (x << (64n - n))) & M;
  const IV = [0x6a09e667f3bcc908n, 0xbb67ae8584caa73bn, 0x3c6ef372fe94f82bn, 0xa54ff53a5f1d36f1n,
              0x510e527fade682d1n, 0x9b05688c2b3e6c1fn, 0x1f83d9abfb41bd6bn, 0x5be0cd19137e2179n];
  const S = [[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15],[14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3],
    [11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4],[7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8],
    [9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13],[2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9],
    [12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11],[13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10],
    [6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5],[10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0]];
  const h = IV.slice(); h[0] ^= 0x01010000n ^ BigInt(outlen);
  const blk = new Uint8Array(128), dv = new DataView(blk.buffer), m = new Array(16), v = new Array(16);
  const G = (a, b, c, d, x, y) => {
    v[a] = (v[a] + v[b] + x) & M; v[d] = rot(v[d] ^ v[a], 32n);
    v[c] = (v[c] + v[d]) & M;     v[b] = rot(v[b] ^ v[c], 24n);
    v[a] = (v[a] + v[b] + y) & M; v[d] = rot(v[d] ^ v[a], 16n);
    v[c] = (v[c] + v[d]) & M;     v[b] = rot(v[b] ^ v[c], 63n); };
  const n = data.length, blocks = Math.max(1, Math.ceil(n / 128));
  for (let i = 0; i < blocks; i++) {
    const last = i === blocks - 1, part = data.subarray(i * 128, Math.min(n, (i + 1) * 128));
    blk.fill(0); blk.set(part);
    for (let j = 0; j < 16; j++) m[j] = dv.getBigUint64(j * 8, true);
    for (let j = 0; j < 8; j++) { v[j] = h[j]; v[j + 8] = IV[j]; }
    v[12] ^= BigInt(last ? n : (i + 1) * 128);
    if (last) v[14] ^= M;
    for (let r = 0; r < 12; r++) { const s = S[r % 10];
      G(0,4,8,12,m[s[0]],m[s[1]]); G(1,5,9,13,m[s[2]],m[s[3]]); G(2,6,10,14,m[s[4]],m[s[5]]); G(3,7,11,15,m[s[6]],m[s[7]]);
      G(0,5,10,15,m[s[8]],m[s[9]]); G(1,6,11,12,m[s[10]],m[s[11]]); G(2,7,8,13,m[s[12]],m[s[13]]); G(3,4,9,14,m[s[14]],m[s[15]]); }
    for (let j = 0; j < 8; j++) h[j] ^= v[j] ^ v[j + 8];
  }
  const out = new Uint8Array(64), ov = new DataView(out.buffer);
  for (let j = 0; j < 8; j++) ov.setBigUint64(j * 8, h[j], true);
  return out.slice(0, outlen);
}

// ---- firmware update ----
let fwImg = null, fwHash = null, fwRun = false, fwStop = false, fwStaged = null, fwLock = null;
// While a transfer runs: ask before the page is closed, and keep the computer awake. The
// wake lock is dropped by the browser when the tab is hidden, so it is taken again when
// the tab comes back. Neither can be forced: a closed lid still stops the transfer.
window.addEventListener('beforeunload', e => { if (fwRun) { e.preventDefault(); e.returnValue = ''; } });
async function fwAwake(on) {
  try {
    if (on && 'wakeLock' in navigator && !fwLock) { fwLock = await navigator.wakeLock.request('screen'); fwLock.addEventListener('release', () => { fwLock = null; }); }
    if (!on && fwLock) { await fwLock.release(); fwLock = null; }
  } catch (e) { fwLock = null; }
  $('rem_fw_awake').textContent = !on ? '' : fwLock ? 'Keeping this computer awake while the transfer runs. Leave this tab in front.'
    : 'This browser cannot keep the computer awake: turn sleep off yourself until the transfer is done.';
}
document.addEventListener('visibilitychange', () => { if (fwRun && document.visibilityState === 'visible') fwAwake(true); });
async function fwLoad() {
  const t = remNodes.get($('rem_target').value.trim().toUpperCase());
  if (t && t.board && !$('rem_fw_file').files[0] && $('rem_fw_board').value !== t.board)
    throw new Error('the node reports its board as ' + remBoardName(t.board) + ', which this image is not for');
  if (!$('rem_fw_file').files[0] && !$('rem_fw_board').value) throw new Error('choose the node\'s board first');
  let buf;
  if ($('rem_fw_file').files[0]) buf = await $('rem_fw_file').files[0].arrayBuffer();
  else { const url = fwBaseUrl() + $('rem_fw_board').value + '.app.bin';
    const r = await fetch(url, { cache: 'no-store' }); if (!r.ok) throw new Error('no image at ' + url);
    buf = await r.arrayBuffer(); }
  fwImg = new Uint8Array(buf);
  if (fwImg.length < 1024 || fwImg.length > 393216) throw new Error('not an application image (' + fwImg.length + ' bytes)');
  const sp = new DataView(buf).getUint32(0, true), pc = new DataView(buf).getUint32(4, true);
  if ((sp >>> 24) !== 0x20 || pc < 0x29000 || pc >= 0x89000) throw new Error('not an image for the update loader layout');
  fwHash = blake2b(fwImg, 28);
}
function fwProgress(have, total, text) { $('rem_fw_bar').style.width = (total ? 100 * have / total : 0) + '%'; $('rem_fw_txt').textContent = text; }
async function fwQuery(t) {
  for (let i = 0; i < 8 && !fwStop; i++) {
    const w = remWait(new RegExp('^\\[fwx\\] ' + t + ' state=(\\d+) have=(\\d+)/(\\d+) missing=(\\S*)', 'i'), 12000);
    await prov.send('fwquery ' + t);
    const m = await w;
    if (m) return { state: +m[1], have: +m[2], total: +m[3],
      missing: m[4] ? m[4].split(',').map(x => x.split('+').map(Number)) : [] };
  }
  return null;
}
async function fwSendChunk(t, idx) {
  const line = 'fwsend ' + t + ' ' + idx + ' ' + hexOf(fwImg.subarray(idx * FWX_CHUNK, (idx + 1) * FWX_CHUNK));
  let cut = false;
  for (const t0 = Date.now(); !fwStop; ) {
    if (Date.now() - t0 > 60000) throw new Error('the connected node did not confirm sending for a minute. Unplug it, plug it in, and start again: only the missing part is sent');
    const w = remWait(new RegExp('^(ok ' + idx + '|busy)$'), 3000);
    await prov.send((cut ? '\n' : '') + line);
    const m = await w; cut = !m;      // no answer: end whatever is left of a line that arrived cut
    if (m && m[1] !== 'busy') return;
    await new Promise(r => setTimeout(r, 60));
  }
}
async function fwStart() {
  const t = remTarget(); if (!t || fwRun) return;
  fwRun = true; fwStop = false; fwStaged = null; $('rem_fw_install').disabled = true;
  await fwAwake(true);
  try {
    fwProgress(0, 0, 'reading the image…'); await fwLoad();
    const total = Math.ceil(fwImg.length / FWX_CHUNK);
    rlog('image ' + fwImg.length + ' bytes, ' + total + ' chunks, hash ' + hexOf(fwHash).slice(0, 16) + '…');
    const man = new Uint8Array(32); new DataView(man.buffer).setUint32(0, fwImg.length, true); man.set(fwHash, 4);
    await ctrlSet(t, 8, man);
    const t0 = Date.now(); let sent = 0, had = -1, sentThen = 0, lost = 0;
    while (!fwStop) {
      const q = await fwQuery(t);
      if (!q) throw new Error('the target does not answer. Does it hold this controller key, and is it a build with the update loader?');
      if (q.state === 3) { fwStaged = { t, hash: fwHash };
        fwProgress(1, 1, 'complete and verified on the node (' + Math.round((Date.now() - t0) / 1000) + ' s). Ready to install.');
        rlog('✓ image staged on ' + remLabel(t)); $('rem_fw_install').disabled = false; break; }
      if (q.state === 4) throw new Error('the node has a complete image with the wrong hash; start again');
      if (q.state < 2) { fwProgress(0, total, 'waiting for the node to erase its slot…'); await new Promise(r => setTimeout(r, 3000)); continue; }
      if (q.total !== total) throw new Error('the node is receiving a different image');
      if (had >= 0 && sent > sentThen) lost = q.have > had ? 0 : lost + 1;
      had = q.have; sentThen = sent;
      if (lost >= 3) throw new Error('the connected node sends, but the target receives nothing usable. If it is connected over Bluetooth, use USB or update its firmware');
      let have = q.have;
      for (const [start, count] of q.missing) for (let i = start; i < start + count && !fwStop; i++) {
        await fwSendChunk(t, i); sent++; have++;
        const el = (Date.now() - t0) / 1000, rate = sent * FWX_CHUNK / el;
        fwProgress(Math.min(have, total), total, Math.min(have, total) + ' / ' + total + ' chunks, ' + Math.round(rate) + ' bytes/s, about '
          + Math.max(1, Math.round((total - have) * FWX_CHUNK / rate / 60)) + ' min left');
      }
    }
    if (fwStop) { fwProgress(0, 0, 'stopped. Start again to continue where it left off.'); rlog('transfer stopped'); }
  } catch (e) { rlog('✗ ' + e.message); fwProgress(0, 0, 'failed: ' + e.message); }
  fwRun = false; fwAwake(false);
}
$('rem_fw_start').onclick = fwStart;
$('rem_fw_stop').onclick = () => { fwStop = true; };
$('rem_fw_install').onclick = async () => {
  if (!fwStaged || !provConnected) return;
  if (!confirm('Install the new firmware on ' + remLabel(fwStaged.t) + '?\n\nIt restarts into the new image. If that image does not hear a neighbour within the trial time, the node puts the old one back.')) return;
  const v = new Uint8Array(32); v.set(fwStaged.hash);
  await ctrlSet(fwStaged.t, 9, v); $('rem_fw_install').disabled = true;
  fwProgress(1, 1, 'install command sent. The node restarts and swaps images (about a minute).');
};
