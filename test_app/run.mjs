// Tests of the desktop app's page (app/ui) in a real browser, with a fake native side.
//
//   node test_app/run.mjs [part of a test's name]     needs Node 22+ and Chrome or Chromium (or CHROME=/path)
//   PART=1/4 node test_app/run.mjs                    one of four equal parts, to run them side by side
//
// Clicks are real mouse clicks at the button's place on screen, so a hidden, covered or dead
// button fails. Every call the page makes is checked against the commands in app/src-tauri/src.
import { spawn } from 'node:child_process';
import fs from 'node:fs'; import http from 'node:http'; import path from 'node:path'; import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { commands } from './contract.mjs';
import * as F from './fake.mjs';
const { GW, NEAR, FAR, NEW, OLD } = F;

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url))), UI = path.join(ROOT, 'app', 'ui');
const CONF = JSON.parse(fs.readFileSync(path.join(ROOT, 'app/src-tauri/tauri.conf.json'), 'utf8')).app, WIN = CONF.windows[0];
// The page's security rules as the packaged app applies them: Tauri adds a nonce to script-src and
// style-src unless told not to, and with a nonce the browser ignores 'unsafe-inline'.
const NONCED = ['script', 'style'].filter(k => !(CONF.security.dangerousDisableAssetCspModification || []).includes(k + '-src'));
const CSP = NONCED.reduce((c, k) => c.replace(k + '-src', k + "-src 'nonce-test'"), CONF.security.csp);
const COMMANDS = commands();
const sleep = ms => new Promise(r => setTimeout(r, ms));

// ---- web server, browser ----
const types = { '.html': 'text/html', '.js': 'text/javascript' };
const server = http.createServer((q, s) => { const p = q.url.split('?')[0], f = path.join(UI, p === '/' ? 'index.html' : path.normalize(p));
  fs.readFile(f, (e, d) => { s.writeHead(e ? 404 : 200, { 'content-type': types[path.extname(f)] || 'application/octet-stream', 'content-security-policy': CSP });
    s.end(e ? '' : f.endsWith('.html') ? NONCED.reduce((t, k) => t.replaceAll('<' + k, `<${k} nonce="test"`), d.toString()) : d); }); });
await new Promise(r => server.listen(0, '127.0.0.1', r));
const URL_ = `http://127.0.0.1:${server.address().port}/`;
const exe = process.env.CHROME || ['/usr/bin/google-chrome', '/usr/bin/chromium', '/snap/bin/chromium'].find(f => fs.existsSync(f));
if (!exe) { console.error('no Chrome or Chromium found: set CHROME'); process.exit(2); }
const profile = path.join(ROOT, '.pio', 'apptest-' + process.pid); fs.rmSync(profile, { recursive: true, force: true }); fs.mkdirSync(profile, { recursive: true });
const chrome = spawn(exe, ['--headless', '--no-sandbox', '--disable-gpu', '--remote-debugging-port=0', '--user-data-dir=' + profile, 'about:blank'], { stdio: 'ignore' });
let dport; for (let i = 0; i < 120 && !dport; i++) { await sleep(250); try { dport = fs.readFileSync(path.join(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0]; } catch {} }
if (!dport) { console.error('the browser did not start'); chrome.kill(); process.exit(2); }
const target = (await (await fetch(`http://127.0.0.1:${dport}/json`)).json()).find(t => t.type === 'page');
const ws = new WebSocket(target.webSocketDebuggerUrl); await new Promise(r => ws.onopen = r);
let seq = 0; const waiting = new Map(), errors = [];
const cdp = (method, params = {}) => new Promise((ok, no) => { waiting.set(++seq, { ok, no }); ws.send(JSON.stringify({ id: seq, method, params })); });
ws.onmessage = e => { const m = JSON.parse(e.data);
  if (m.id) { const w = waiting.get(m.id); waiting.delete(m.id); m.error ? w.no(new Error(m.error.message)) : w.ok(m.result); }
  else if (m.method === 'Runtime.exceptionThrown') errors.push(m.params.exceptionDetails.exception?.description || m.params.exceptionDetails.text);
  else if (m.method === 'Page.javascriptDialogOpening') { errors.push('a browser message box: ' + m.params.message); cdp('Page.handleJavaScriptDialog', { accept: true }); } };
const ev = async x => { const r = await cdp('Runtime.evaluate', { expression: x, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(`${x}: ${r.exceptionDetails.exception?.description}`); return r.result.value; };
const until = async (x, ms = 5000) => { for (const t = Date.now(); Date.now() - t < ms; await sleep(20)) if (await ev(x)) return; throw new Error(`timed out waiting for: ${x}`); };
await cdp('Runtime.enable'); await cdp('Page.enable');
const size = (width, height) => cdp('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });

// ---- driving the page ----
let startScript;
/// A fresh page with empty storage; `start` sets the fake's snap, ports, ble, read, placed, fail.
async function fresh(start = {}, storage = {}) {
  if (startScript) await cdp('Page.removeScriptToEvaluateOnNewDocument', { identifier: startScript });
  const src = `if (location.href.startsWith('http')) { localStorage.clear(); Object.assign(localStorage, ${JSON.stringify(storage)}); window.__START = ${JSON.stringify({ snap: F.mesh(), ...start })}; ${F.BACKEND} }`;
  startScript = (await cdp('Page.addScriptToEvaluateOnNewDocument', { source: src })).identifier;
  await cdp('Page.navigate', { url: 'about:blank' }); await cdp('Page.navigate', { url: URL_ });
  await until(`document.readyState === 'complete' && window.fake && fake.calls.some(c => c[0] === 'placed_list') && typeof gw !== 'undefined' && !!gw`); await sleep(30);
}
const emit = snap => ev(`fake.emit(${JSON.stringify(snap)})`);
const calls = async name => (await ev('fake.calls')).filter(c => !name || c[0] === name).map(c => c[1]);
const seen = sel => ev(`(() => { const e = document.querySelector(${JSON.stringify(sel)}); return !!e && e.checkVisibility(); })()`);
const text = sel => ev(`document.querySelector(${JSON.stringify(sel)})?.innerText.replace(/\\s+/g, ' ') ?? null`);
const mouse = async (x, y, button = 'left') => { for (const type of ['mouseMoved', 'mousePressed', 'mouseReleased']) await cdp('Input.dispatchMouseEvent', { type, x, y, button: type === 'mouseMoved' ? 'none' : button, clickCount: 1 }); };
/// Scrolls to an element and clicks its middle, as a person would; fails if it is not there to click.
async function clickEl(expr, name) {
  const p = await ev(`(() => { const e = ${expr}; if (!e) return 'is not on the page'; if (!e.checkVisibility()) return 'is not visible'; if (e.disabled) return 'is disabled';
    e.scrollIntoView({ block: 'center' }); const r = e.getClientRects()[0], x = r.x + r.width / 2, y = r.y + r.height / 2, h = document.elementFromPoint(x, y);
    return h && (e.contains(h) || h.contains(e) && h.tagName === 'LABEL') ? [x, y] : 'is covered by ' + (h ? h.outerHTML.slice(0, 80) : 'the edge of the window'); })()`);
  if (!Array.isArray(p)) throw new Error(`${name} ${p}`);
  await mouse(...p); await sleep(40);
}
const click = sel => clickEl(`document.querySelector(${JSON.stringify(sel)})`, sel);
const press = (label, within = 'body') => clickEl(`[...document.querySelectorAll('${within} button')].find(b => b.checkVisibility() && b.textContent.trim() === ${JSON.stringify(label)})`, `the button "${label}"`);
const type = async (sel, t) => { await click(sel); await ev(`document.querySelector(${JSON.stringify(sel)}).select?.()`); await cdp('Input.insertText', { text: t }); };
const pickNode = id => click(`#leftbd tr[data-id="${id}"]`);
const enabled = sel => ev(`!document.querySelector(${JSON.stringify(sel)}).disabled`);
async function setFile(sel, name, bytes) {
  await ev(`(() => { const d = new DataTransfer(); d.items.add(new File([new Uint8Array(${JSON.stringify([...bytes])})], ${JSON.stringify(name)})); const e = document.querySelector('${sel}'); e.files = d.files; e.dispatchEvent(new Event('change')); })()`);
}

const sending = (o = {}) => F.mesh({ fw: F.fw(o) });
const staged = o => sending({ phase: 'staged', have: 1834, text: 'Complete. Ready to install.', eta_s: null, ...o });
const installing = (at, o, state) => sending({ phase: 'installing', have: 1834, text: 'The node holds the whole image.', eta_s: null, install: F.install(at, o, state) });
const withNode = (id, o, snap = F.mesh()) => { Object.assign(snap.nodes[id], o); return snap; };

// Every situation a person can be in, for the tests that go through all of them.
const STATES = {
  'no gateway': () => fresh({ snap: F.nothing(), ports: [F.port()], ble: [F.ble(), F.ble({ address: '11:22:33:44:55:66', name: 'RLM-New', paired: false })] }).then(() => click('#scan')),
  'firmware tab, no gateway': () => fresh({ snap: F.nothing() }).then(() => click('#tab-fw')),
  'network': () => fresh(),
  'nearby nodes open': () => fresh({ ports: [F.port()] }).then(() => click('#sidebtn')),
  'gateway chosen': () => fresh().then(() => pickNode(GW)),
  'approved node': () => fresh().then(() => pickNode(NEAR)),
  'approved by id': () => fresh({ snap: withNode(FAR, { acl: 'allowed_id' }) }).then(() => pickNode(FAR)),
  'unverified node': () => fresh().then(() => pickNode(FAR)),
  'unapproved node': () => fresh().then(() => pickNode(NEW)),
  'power on trial': () => fresh({ snap: withNode(NEAR, { last: F.outcome({ what: 'Transmit power', result: 'provisional', dbm: 5, confirm_until: Math.floor(Date.now() / 1000) + 50 }) }) }).then(() => pickNode(NEAR)),
  'map': () => fresh({ placed: { [NEAR]: { lat: 37.8, lon: -122.4, ts: 1 } } }).then(() => press('Map')).then(() => ev(`selected = '${NEAR}'; setKey = null; render()`)),
  'placing a node': () => fresh().then(() => press('Map')).then(() => press('Place', '#tray')),
  'firmware tab': () => fresh().then(() => click('#tab-fw')),
  'firmware tab, node chosen': () => fresh().then(() => click('#tab-fw')).then(() => pickNode(NEAR)),
  'firmware tab, coming from the map': () => fresh().then(() => press('Map')).then(() => click('#tab-fw')),
  'firmware being sent': () => fresh({ snap: sending() }).then(() => click('#tab-fw')),
  'firmware ready to install': () => fresh({ snap: staged() }).then(() => click('#tab-fw')),
  'install question': () => fresh({ snap: staged() }).then(() => click('#tab-fw')).then(() => click('#fwgo')),
  'installing': () => fresh({ snap: installing(1) }).then(() => click('#tab-fw')),
  'new firmware on trial': () => fresh({ snap: installing(4, { mood: 'good', title: 'The node runs 0.20.0', trial_until: Math.floor(Date.now() / 1000) + 400 }) }).then(() => click('#tab-fw')),
  'install went back': () => fresh({ snap: installing(3, { mood: 'warn', title: 'The node went back to its old firmware', over: true }, 'bad') }).then(() => click('#tab-fw')),
  'key dialog': () => fresh().then(() => click('#keybtn')),
  'about dialog': () => fresh().then(() => click('#aboutbtn')),
  'node read over USB': () => fresh({ snap: F.nothing(), ports: [F.port()], read: F.nodeRead({ node: F.info() }) }).then(() => press('Read')),
};

const tests = {
  // ---- in every situation ----
  async 'what is marked hidden cannot be seen'() {
    const bad = [];
    for (const [name, enter] of Object.entries(STATES)) { await enter();
      for (const id of await ev(`[...document.querySelectorAll('[hidden]')].filter(e => e.checkVisibility()).map(e => '#' + e.id)`)) bad.push(`${name}: ${id}`); }
    assert.deepEqual(bad, []);
  },
  async 'nothing is cut off at the smallest window'() {
    const bad = []; await size(WIN.minWidth || 900, WIN.minHeight || 600);
    try { for (const [name, enter] of Object.entries(STATES)) { try { await enter(); } catch (e) { bad.push(`${name}: ${e.message}`); continue; }
      for (const x of await ev(`[...document.querySelectorAll('button, input, select')].filter(e => e.checkVisibility() && (d => !d || d.contains(e))(document.querySelector('dialog[open]'))).filter(e => { e.scrollIntoView({ block: 'center' }); const r = e.getBoundingClientRect(); return r.right > innerWidth + 1 || r.left < -1 || r.bottom > innerHeight + 1 || r.top < -1; }).map(e => e.id || e.textContent.trim())`)) bad.push(`${name}: ${x}`); } }
    finally { await size(WIN.width, WIN.height); }
    assert.deepEqual(bad, []);
  },
  async 'no undefined, null or NaN is shown'() {
    const bad = [];
    for (const [name, enter] of Object.entries(STATES)) { await enter(); const m = /.{0,30}\b(undefined|null|NaN|\[object)\b.{0,20}/.exec(await text('body')); if (m) bad.push(`${name}: ${m[0]}`); }
    // a node only known from its beacon: every optional field is missing
    const snap = F.mesh(); snap.nodes[NEAR] = F.node({ id: NEAR }); snap.nodes[FAR] = F.node({ id: FAR, hops: null, status: F.status({ id: FAR, fw: null, up_min: null, sf: null, power_dbm: null, batt_mv: null, batt_pct: null, role: null, ble: null }) });
    await fresh({ snap }); for (const id of [NEAR, FAR]) { await pickNode(id); assert.doesNotMatch(await text('body'), /undefined|null|NaN/); }
    await click('#tab-fw'); await pickNode(NEAR); assert.doesNotMatch(await text('body'), /undefined|null|NaN/);
    assert.deepEqual(bad, []);
  },

  // ---- tabs and views ----
  async 'List and Map belong to the Network tab only'() {
    await fresh(); assert.ok(await seen('#netmode')); await press('Map'); assert.ok(await seen('#map')); assert.ok(!await seen('#leftbd'));
    await click('#tab-fw'); assert.ok(!await seen('#netmode'), 'List/Map show on Firmware update'); assert.ok(!await seen('#map')); assert.ok(await seen('#leftbd'));
    await click('#tab-net'); assert.ok(await seen('#netmode')); assert.ok(await seen('#map'), 'back on the map');
    await press('List'); assert.ok(await seen('#leftbd table')); assert.ok(!await seen('#map'));
  },
  async 'without a gateway the app says what to do, and shows what it last knew'() {
    await fresh({ snap: { ...F.mesh(), running: false, gateway: null } }); assert.match(await text('#gwbar'), /No gateway.*showing what this computer heard last/); assert.match(await text('#leftbd'), /Ridge/);
    assert.ok(!await seen('#gwstop')); await click('#tab-fw'); assert.match(await text('#leftbd'), /Connect a gateway first/);
  },

  // ---- near this computer ----
  async 'a USB node can be read, or used as the gateway'() {
    await fresh({ snap: F.nothing(), ports: [F.port()], read: F.nodeRead({ node: F.info() }) });
    await press('Read'); assert.match(await text('#readdlg'), /Attic.*Low-battery cut-off 3300 mV, resume 3600 mV.*Neighbours it hears/i); await click('#readclose'); assert.ok(!await seen('#readdlg'));
    await press('Use as gateway'); assert.deepEqual(await calls('gateway_start_usb'), [{ port: 'COM7' }]);
  },
  async 'a node that does not answer over USB gives the reason'() {
    await fresh({ snap: F.nothing(), ports: [F.port()], fail: { read_node: 'COM7 is in use by another program' } });
    await press('Read'); assert.match(await text('#readdlg'), /COM7 is in use/); await click('#readclose'); assert.ok(await enabled('#scan'), 'the buttons work again');
  },
  async 'a new Bluetooth node needs its PIN'() {
    await fresh({ snap: F.nothing(), ble: [F.ble({ paired: false })], read: F.nodeRead({ node: F.info() }) });
    await click('#scan'); await press('Pair and read'); assert.deepEqual(await calls('ble_read_node'), []);
    await type('input[data-pin]', '123456'); await press('Pair and read'); assert.equal((await calls('ble_read_node'))[0].pin, '123456');
  },
  async 'a node just plugged in is read, unless a gateway runs'() {
    await fresh({ snap: F.nothing(), read: F.nodeRead({ node: F.info() }) }); await ev(`fake.plug([${JSON.stringify(F.port())}])`); await until(`fake.calls.some(c => c[0] === 'read_node')`);
    await fresh(); await ev(`fake.plug([${JSON.stringify(F.port())}])`); await sleep(60); assert.deepEqual(await calls('read_node'), []);
  },

  // ---- settings ----
  async 'settings show what the node reports, and are sent as typed'() {
    await fresh(); await pickNode(NEAR);
    assert.deepEqual(await ev(`['s-cut', 's-res', 's-beacon', 's-sleep'].map(i => document.getElementById(i).value)`), ['3400', '3750', '30', '1']);
    await type('#s-name', 'Hilltop'); await click('[data-send=name]'); await type('#s-power', '10'); await click('[data-send=power]');
    await type('#s-cut', '3200'); await click('[data-send=lowbatt][data-val="1"]'); await click('[data-send=lowbatt][data-val="0"]');
    const sent = (await calls('node_command')).map(c => [c.id, c.what, c.value]);
    assert.deepEqual(sent, [[NEAR, 'name', 'Hilltop'], [NEAR, 'power', '10'], [NEAR, 'lowbatt', { cutoff: 3200, resume: 3500 }], [NEAR, 'lowbatt', { cutoff: 0, resume: 0 }]]);
  },
  async 'a node without a cut-off starts at 3300 / 3600'() {
    await fresh({ snap: withNode(NEAR, { status: F.status({ id: NEAR, name: 'Ridge', settings: F.settings() }) }) }); await pickNode(NEAR);
    assert.deepEqual(await ev(`['s-cut', 's-res'].map(i => document.getElementById(i).value)`), ['3300', '3600']); assert.match(await text('#settings'), /Now: off/);
  },
  async 'bad values are refused before anything is sent'() {
    await fresh(); await pickNode(NEAR); await type('#s-cut', '2000'); await click('[data-send=lowbatt][data-val="1"]'); assert.match(await text('#setmsg'), /2800 to 4000/);
    await type('#s-loc', 'nowhere'); await click('[data-send=loc]'); assert.match(await text('#setmsg'), /not a map cell/); assert.deepEqual(await calls('node_command'), []);
  },
  async 'typing is not lost when news arrives'() {
    await fresh(); await pickNode(NEAR); await type('#s-name', 'Half typ'); const snap = F.mesh(); snap.nodes[NEAR].status.batt_mv = 3700; await emit(snap);
    assert.equal(await ev(`document.getElementById('s-name').value`), 'Half typ'); assert.match(await text('#dinfo'), /3.70 V/);
  },
  async 'a restart takes two clicks'() {
    await fresh(); await pickNode(NEAR); await click('[data-send=reboot]'); assert.deepEqual(await calls('node_command'), []);
    await click('[data-send=reboot]'); assert.equal((await calls('node_command'))[0].what, 'reboot');
  },
  async 'a refused command says why'() {
    await fresh({ fail: { node_command: 'Wait for the node to answer the last command' } }); await pickNode(NEAR); await click('[data-send=sleep]'); assert.match(await text('#setmsg'), /Wait for the node/);
  },
  async 'approving: by key when verified, by id when not'() {
    await fresh(); await pickNode(NEW); await press('Approve this node'); await pickNode(FAR); assert.match(await text('#settings'), /2 hops away/); await press('Approve it by its id');
    assert.deepEqual(await calls('node_approve'), [{ id: NEW, allow: true }, { id: FAR, allow: true }]);
    await emit(withNode(FAR, { acl: 'allowed_id' })); assert.match(await text('#leftbd'), /approved by id/); await press('Stop approving this node'); assert.equal((await calls('node_approve'))[2].allow, false);
  },
  async 'without a key nothing can be sent'() {
    const snap = F.mesh({ key_pub: null }); for (const v of Object.values(snap.nodes)) v.acl = '';
    await fresh({ snap }); await pickNode(NEAR); assert.match(await text('#settings'), /load the controller key/); await click('#tab-fw'); await pickNode(NEAR); assert.ok(!await enabled('#fwsend')); assert.match(await text('#fwprog'), /Load the controller key/);
  },

  // ---- the map ----
  async 'a node is placed by a click on the map, and taken off again'() {
    await fresh(); await press('Map'); await clickEl(`document.querySelector('#tray button[data-place="${NEAR}"]')`, 'Place');
    const [x, y] = await ev(`(r => [r.x + r.width / 2, r.y + r.height * 0.7])(document.querySelector('#map').getBoundingClientRect())`); await mouse(x, y); await sleep(80);
    const p = await calls('place_node'); assert.equal(p.length, 1); assert.equal(p[0].id, NEAR); assert.ok(!await seen('#placing')); assert.ok(await seen('#ctx'));
    await press('Remove from the map'); assert.equal((await calls('place_node'))[1].lat, null);
  },
  async 'a location is picked on the map and only then sent'() {
    await fresh({ placed: { [GW]: { lat: 37.8, lon: -122.4, ts: 1 } } }); await pickNode(NEAR); await click('#locpick'); assert.ok(await seen('#placing'));
    const [x, y] = await ev(`(r => [r.x + r.width / 2, r.y + r.height * 0.7])(document.querySelector('#map').getBoundingClientRect())`); await mouse(x, y); await sleep(60);
    const c = await ev(`document.getElementById('s-loc').value`); assert.match(c, /^[0-9A-Z]{6}$/); assert.deepEqual(await calls('node_command'), []);
    await click('[data-send=loc]'); assert.deepEqual((await calls('node_command'))[0], { id: NEAR, what: 'loc', value: c });
  },

  // ---- firmware update ----
  async 'firmware: the board has to be chosen, and is remembered for the node'() {
    await fresh(); await click('#tab-fw'); await pickNode(NEAR); assert.ok(!await enabled('#fwsend'), 'no board is assumed');
    await ev(`(e => { e.value = 'rak-4631-nrf52840'; e.dispatchEvent(new Event('change')); })(document.getElementById('fwboard'))`); await click('#fwsend');
    assert.deepEqual(await calls('fw_start'), [{ id: NEAR, board: 'rak-4631-nrf52840', file: null, label: 'RAK WisBlock 4631' }]);
    await pickNode(OLD); assert.equal(await ev(`document.getElementById('fwboard').value`), ''); await pickNode(NEAR); assert.equal(await ev(`document.getElementById('fwboard').value`), 'rak-4631-nrf52840');
  },
  async 'firmware: a node that reports its board needs no choice'() {
    const says = board => withNode(NEAR, { status: F.status({ id: NEAR, name: 'Ridge', board }) });
    await fresh({ snap: says('rak-4631-nrf52840') }); await pickNode(NEAR); assert.match(await text('#dinfo'), /Board RAK WisBlock 4631/);
    await click('#tab-fw'); await pickNode(NEAR); assert.ok(!await enabled('#fwboard')); assert.match(await text('#fwform'), /reports its board: RAK WisBlock 4631/); await click('#fwsend');
    assert.equal((await calls('fw_start'))[0].board, 'rak-4631-nrf52840');
    await emit(says(null)); assert.equal(await ev(`document.getElementById('fwboard').value`), 'rak-4631-nrf52840', 'remembered'); assert.ok(await enabled('#fwboard'));
    await emit(says('heltec-v3-esp32s3')); assert.match(await text('#fwform'), /Heltec V3.*no image for it/); assert.ok(!await enabled('#fwsend'));
    await emit(says('#99')); assert.match(await text('#fwform'), /#99.*no image for it/); assert.ok(!await enabled('#fwsend'));
  },
  async 'a node shows the noise it hears'() {
    const hears = async (...n) => { await fresh({ snap: withNode(NEAR, { status: F.status({ id: NEAR, name: 'Ridge', nbrs: n.map(([rssi, snr]) => F.nbr({ id: OLD, rssi, snr })) }) }) }); await pickNode(NEAR); return text('#dinfo'); };
    assert.match(await hears([-68, -4], [-60, 2], [-30, 12]), /about -69 dBm · very high/);
    assert.match(await hears([-101, 3]), /about -106 dBm · normal/); assert.match(await hears([-97, 0]), /about -100 dBm · high/);
    assert.match(await hears([-60, 11]), /-71 dBm or lower · only strong neighbours/); assert.match(await hears([-105, 9]), /-115 dBm or lower · normal/);
    assert.doesNotMatch(await hears(), /Noise/); assert.doesNotMatch(await hears([null, null]), /Noise/);
  },
  async 'every board has one name everywhere'() {
    const file = f => fs.readFileSync(path.join(ROOT, f), 'utf8'), sorted = m => [...m].map(x => x[1]).sort();
    const names = sorted(file('lib/mesh/board_id.h').matchAll(/^ +"([a-z0-9-]+)",$/gm)), ini = file('platformio.ini').split(/^(?=\[env:)/m).filter(e => /-DAGN_BOARD_/.test(e) && !/^\[env:lilygo-tdeck-nodeonly\]/.test(e));   // a second build for the same board, for development
    assert.deepEqual(ini.map(e => e.match(/^\[env:(.+)\]/)[1]).sort(), names, 'platformio.ini');
    await fresh(); assert.deepEqual((await ev(`FW_BOARDS.concat(OTHER_BOARDS).map(b => b[0])`)).sort(), names, 'the app');
    const radio = ini.filter(e => /-DAGN_FW_LOADER/.test(e)).map(e => e.match(/^\[env:(.+)\]/)[1]).sort();
    assert.deepEqual((await ev(`FW_BOARDS.map(b => b[0])`)).sort(), radio, 'the app: boards updated by radio');
    assert.deepEqual(sorted(file('web/index.html').match(/<select id="rem_fw_board">[\s\S]*?<\/select>/)[0].matchAll(/value="([^"]+)"/g)), radio, 'the web page');
    // what people see starts with the manufacturer, as the name does
    const seen = [...await ev(`FW_BOARDS.concat(OTHER_BOARDS)`), ...['web/index.html', 'controller/internal/httpd/index.html'].flatMap(f => [...file(f).matchAll(/<option value="([a-z0-9]+-[a-z0-9]+-[a-z0-9]+)">([^<]+)/g)].map(m => [m[1], m[2]]))];
    assert.ok(seen.length > 30); assert.deepEqual(seen.filter(([k, label]) => label !== 'WHY2025 badge' && !label.startsWith('WHY2025 badge ') && label.toLowerCase().split(' ')[0] !== k.split('-')[0]), [], 'names people see');
    // sorted, and none preselected
    const lists = [await ev(`FW_BOARDS.map(b => b[1])`), await ev(`OTHER_BOARDS.map(b => b[1])`)];
    for (const [f, id] of [['web/index.html', 'board'], ['web/index.html', 'rem_fw_board'], ['controller/internal/httpd/index.html', 'fl_board']]) {
      const o = [...file(f).match(new RegExp(`<select id="${id}">[\\s\\S]*?</select>`))[0].matchAll(/<option value="([^"]*)"[^>]*>([^<]+)/g)];
      assert.equal(o[0][1], '', id + ': nothing preselected'); lists.push(o.slice(1).map(m => m[2]));
    }
    for (const l of lists) assert.deepEqual(l, [...l].sort((a, b) => a.toLowerCase() < b.toLowerCase() ? -1 : 1), 'sorted');
  },
  async 'firmware: a file is sent as it is'() {
    await fresh(); await click('#tab-fw'); await pickNode(NEAR); await setFile('#fwfile', 'my.app.bin', [0, 1, 254, 255]); await click('#fwsend');
    assert.deepEqual(await calls('fw_start'), [{ id: NEAR, board: null, file: Buffer.from([0, 1, 254, 255]).toString('base64'), label: 'my.app.bin' }]);
  },
  async 'firmware: a failure to start is shown and can be tried again'() {
    await fresh({ fail: { fw_start: 'Could not download it' } }); await click('#tab-fw'); await pickNode(NEAR); await setFile('#fwfile', 'a.bin', [1]); await click('#fwsend'); await sleep(40);
    assert.match(await text('#fwprog'), /Could not download it/); assert.ok(await enabled('#fwsend'));
  },
  async 'firmware: progress, then stop'() {
    await fresh({ snap: sending() }); await click('#tab-fw'); assert.match(await text('#rightbd'), /Ridge.*612 of 1834 chunks.*about 23 min left/); assert.match(await text('#gwbar'), /Sending firmware to Ridge/);
    const filled = () => ev(`(b => b.firstElementChild.getBoundingClientRect().width / b.clientWidth)(document.querySelector('.bar'))`);
    assert.ok(Math.abs(await filled() - 612 / 1834) < 0.02, 'the bar shows a third: ' + await filled());
    assert.ok(!await enabled('#fwsend')); assert.ok(!await enabled('#fwgo')); await emit(sending({ have: 700, text: '700 of 1834 chunks' })); assert.match(await text('#fwprog'), /700 of 1834/);
    await click('#fwstop'); assert.equal((await calls('fw_stop')).length, 1); await emit(sending({ phase: 'stopped', text: 'Stopped.' })); assert.ok(!await enabled('#fwstop')); assert.ok(!/min left/.test(await text('#fwprog')));
  },
  async 'firmware: installing is asked about first'() {
    await fresh({ snap: staged() }); await click('#tab-fw'); await click('#fwgo'); assert.match(await text('#fwgodlg'), /Ridge.*RAK4631/); await click('#fwgono'); assert.deepEqual(await calls('fw_install'), []);
    await click('#fwgo'); await click('#fwgoyes'); assert.equal((await calls('fw_install')).length, 1); assert.ok(!await seen('#fwgodlg'));
  },
  async 'firmware: the question says what happens and that it cannot be stopped'() {
    await fresh({ snap: staged() }); await click('#tab-fw'); await click('#fwgo'); assert.match(await text('#fwgodlg'), /cannot be stopped.*one to two minutes.*puts the old one back by itself/); assert.equal(await text('#fwgowarn'), '');
    const low = staged(); low.nodes[NEAR].status.batt_pct = 14; low.nodes[NEAR].status.batt_mv = 3700;
    await fresh({ snap: low }); await click('#tab-fw'); await click('#fwgo'); assert.match(await text('#fwgowarn'), /14% \(3\.70 V\).*charge the node first/);
  },
  async 'firmware: an install is told step by step'() {
    const steps = () => ev(`[...document.querySelectorAll('.steps li')].map(e => e.className).join()`), soon = Math.floor(Date.now() / 1000) + 400;
    await fresh({ snap: staged() }); await click('#tab-fw'); await click('#fwgo'); await click('#fwgoyes'); await emit(installing(0, { title: 'Sending the install command' }));
    assert.match(await text('#inst'), /Sending the install command/); assert.equal(await steps(), 'now,todo,todo,todo,todo');
    await emit(installing(1)); assert.equal(await steps(), 'done,now,todo,todo,todo'); assert.match(await text('#gwbar'), /Installing on Ridge.*restarting/); assert.ok(!await enabled('#fwgo')); assert.ok(!await enabled('#fwsend'));
    const a = await text('#instclock'); assert.match(a, /1:\d\d since/); await until(`document.querySelector('#instclock').textContent.replace(/\\s+/g, ' ').trim() !== ${JSON.stringify(a)}`);   // the clock runs
    await emit(installing(4, { mood: 'good', title: 'The node runs 0.20.0', trial_until: soon })); assert.match(await text('#inst'), /runs 0\.20\.0.*about 7 min left/); assert.match(await text('#leftbd'), /on trial/); assert.doesNotMatch(await text('#gwbar'), /Installing/);
    await emit(installing(5, { mood: 'good', title: 'Update finished', over: true })); assert.equal(await steps(), 'done,done,done,done,done'); assert.ok(!await seen('#instclock')); assert.match(await text('#leftbd'), /updated/);
  },
  async 'firmware: an install that did not start can be pressed again'() {
    const s = installing(0, { mood: 'warn', title: 'The install did not start', over: true }, 'bad'); s.fw.phase = 'staged';
    await fresh({ snap: s }); await click('#tab-fw'); assert.match(await text('#inst'), /did not start/); assert.ok(await enabled('#fwgo'));
  },
  async 'firmware: the accepted announcement is not called applied'() {
    const last = F.outcome({ what: 'Firmware image', value: 'Pro Micro nRF52840 (0.20.0), 330 KB' }), text1 = 'The gateway connection was lost: unplugged.';
    await fresh({ snap: withNode(NEAR, { last }, sending({ phase: 'failed', text: text1, eta_s: null })) }); await click('#tab-fw');
    assert.match(await text('#fwprog'), /agreed to receive it.*not installed.*connection was lost/); assert.doesNotMatch(await text('#fwprog'), /applied/); assert.ok(!await enabled('#fwgo')); assert.ok(!await enabled('#fwstop'));
    await click('#tab-net'); await pickNode(NEAR); assert.doesNotMatch(await text('#rightbd'), /applied/);
  },
  async 'firmware: only an approved node can be updated'() {
    await fresh(); await click('#tab-fw'); for (const id of [FAR, NEW]) { await pickNode(id); await setFile('#fwfile', 'a.bin', [1]); assert.ok(!await enabled('#fwsend')); assert.match(await text('#fwprog'), /Approve this node first/); }
    await emit(withNode(FAR, { acl: 'allowed_id' })); await pickNode(FAR); await setFile('#fwfile', 'a.bin', [1]); assert.ok(await enabled('#fwsend'));
  },

  // ---- the controller key ----
  async 'the key is loaded from a file and removed in two clicks'() {
    await fresh(); await click('#keybtn'); await setFile('#keyfile', 'controller.json', Buffer.from('{"x":1}')); await until(`fake.calls.some(c => c[0] === 'key_import')`); assert.deepEqual(await calls('key_import'), [{ text: '{"x":1}' }]);
    await click('#keyforget'); assert.deepEqual(await calls('key_forget'), []); await click('#keyforget'); assert.equal((await calls('key_forget')).length, 1);
  },
};

// Every button that can be clicked does something, in each situation.
for (const [name, enter] of Object.entries(STATES)) tests[`buttons: ${name}`] = async () => {
  const dead = [];
  await enter();
  // a button that is "on" (the open tab, the chosen view) has nothing to do; behind a dialog nothing can be clicked
  const list = `(() => { const d = document.querySelector('dialog[open]'); return [...(d || document).querySelectorAll('button')].filter(b => b.checkVisibility() && !b.disabled && !(b.classList.contains('on') && b.closest('.tabs, .seg'))); })()`;
  const state = `document.documentElement.outerHTML.replace(/\\d+ (s|min) ago|in \\d+ s/g, '') + fake.calls.length + (document.activeElement.id === 'placell')`;
  const n = await ev(`${list}.length`); assert.ok(n > 3 || name.includes('dialog') || name.includes('question') || name.includes('read over'), `only ${n} buttons`);
  for (let i = 0; i < n; i++) {
    if (i) await enter();
    const label = await ev(`(b => b.textContent.trim() + (b.id ? ' #' + b.id : ''))(${list}[${i}])`), before = await ev(state);
    try { await clickEl(`${list}[${i}]`, `"${label}"`); } catch (e) { dead.push(e.message); continue; }
    if (await ev(state) === before) dead.push(`"${label}" does nothing`);
  }
  assert.deepEqual(dead, []);
};

await size(WIN.width, WIN.height);
/// Every call made must be one the native side has, with its arguments.
function checkCalls(list) {
  for (const [name, args] of list) { const c = COMMANDS[name]; assert.ok(c, `the app has no command ${name}`);
    for (const a of Object.keys(args)) assert.ok(a in c, `${name} takes no ${a}`);
    for (const [a, needed] of Object.entries(c)) if (needed) assert.ok(args[a] !== undefined, `${name} needs ${a}`); }
}
let failed = 0, ran = 0; const only = process.argv[2], [part, parts] = (process.env.PART || '1/1').split('/').map(Number);
for (const [i, [name, fn]] of Object.entries(tests).entries()) {
  if (only && !name.includes(only) || i % parts !== part - 1) continue;
  ran++;
  errors.length = 0; const t = Date.now();
  try { await fn(); checkCalls(await ev('fake.calls')); assert.deepEqual([...new Set(errors)], [], 'the page threw an error'); console.log(`ok    ${name} (${((Date.now() - t) / 1000).toFixed(1)} s)`); }
  catch (e) { failed++; console.log(`FAIL  ${name}\n      ${String(e.stack || e).split('\n').slice(0, 24).join('\n      ')}`); }
}
ws.close(); const gone = new Promise(r => chrome.on('exit', r)); chrome.kill(); await Promise.race([gone, sleep(3000)]); server.close();
try { fs.rmSync(profile, { recursive: true, force: true }); } catch {}   // the browser may still be writing
console.log(failed ? `${failed} of ${ran} FAILED` : `all ${ran} passed`); process.exit(failed || !ran ? 1 : 0);
