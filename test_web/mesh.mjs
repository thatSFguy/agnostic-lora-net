// A simulated mesh for the web page tests: the node on USB and the nodes it reaches by radio.
// It speaks the console text of src/main.cpp and is as strict as the firmware: a signed command
// is obeyed only with a valid Ed25519 signature by the right key and a counter above the last.
import crypto from 'node:crypto';

export const GW = '182EE698E679FC9A46DF08DF42DBC271';
export const SOLAR = '0558031D77264158D2CA4C64D8828AB4';
export const FAR = '7308974151B9520E48135B7AFA0623D4';
const DOMAIN = Buffer.from('AGN-CTRL-1');

function signedBy(pubHex, msg, sig) {
  const der = Buffer.concat([Buffer.from('302a300506032b6570032100', 'hex'), Buffer.from(pubHex, 'hex')]);
  return crypto.verify(null, msg, crypto.createPublicKey({ key: der, format: 'der', type: 'spki' }), sig);
}

export class Mesh {
  constructor(out) {
    this.out = out;                 // (text) => bytes from the node to the page
    this.kiss = this.kissSaved = true;   // RNode mode: console text is ignored until KISS command 0xFF
    this.sleep = false; this.ble = false; this.hasBle = true;   // ESP32-S3 boards have no `ble` commands
    this.silent = false;            // an open port with nothing answering
    this.name = 'Bench Node'; this.buf = Buffer.alloc(0); this.lines = [];
    const node = o => ({ name: '', key: null, counter: 0, applied: [], rejected: 0, dropStatus: 0, dropChunks: new Set(),
                         fw: { state: 0, size: 0, hash: '', got: new Map() }, installed: null, ...o });
    this.nodes = { [SOLAR]: node({ name: 'Solar Rept', hops: 1, rssi: -71 }), [FAR]: node({ hops: 2 }) };
  }
  say(...l) { this.out(l.map(x => x + '\r\n').join('')); }
  write(bytes) {
    if (this.silent) return;
    // ESP32 native USB: 256 bytes are kept until the node reads them, a longer burst loses the rest
    const t = Date.now(); if (t - (this.burstAt || 0) > 10) this.burst = 0;
    this.burstAt = t; bytes = bytes.subarray(0, Math.max(0, 256 - this.burst)); this.burst += bytes.length;
    this.buf = Buffer.concat([this.buf, bytes]);
    if (this.kiss) { const i = this.buf.indexOf(Buffer.from([0xC0, 0xFF, 0xC0])); if (i < 0) { this.buf = Buffer.alloc(0); return; }
      this.buf = this.buf.subarray(i + 3); this.kiss = false; this.say('KISS: returned to console'); }
    for (let i; !this.kiss && (i = this.buf.indexOf(10)) >= 0;) { const l = this.buf.subarray(0, i).toString('latin1').trim(); this.buf = this.buf.subarray(i + 1); if (l) this.command(l); }
  }
  command(l) {
    this.lines.push(l);
    const [c, a, b, d] = l.split(' '), n = this.nodes[a];
    if (c === 'info') this.say('fw 0.18.0-60-gtest  built today', 'board heltec-v3-esp32s3', `node ${GW}  neighbors=1 routes=3 blocked=0  role=companion  name=${this.name}`,
      `  nbr ${SOLAR}  q_rx=100 q_tx=100 (x100)  myAlias=245 theirAlias=220 rssi=-71 snr=12`,
      `  route dst=${GW} via=${GW} cost=0 hops=0`, `  route dst=${SOLAR} via=${SOLAR} cost=16 hops=1`, `  route dst=${FAR} via=${SOLAR} cost=32 hops=2`);
    else if (c === 'name') { if (a === 'clear') { this.name = ''; this.say('name cleared — advertising ALN-<id>'); }
      else if (a) { this.name = l.slice(5); this.say('name set: ' + this.name); } else this.say('name: ' + (this.name || '(none — ALN-<id>)')); }
    else if (c === 'rf') this.say('[rf] freq_hz=906625024 bw_hz=62500 sf=7 cr=5 power_dbm=22 sync=0x4D preamble=16 (active)');
    else if (/^ble/.test(c) && !this.hasBle) this.say('unknown cmd: ' + c);
    else if (c === 'ble') { if (a) this.ble = a === 'on'; this.say(`BLE name=ALN-${this.name} id=${GW} advertising=${+this.ble} connected=0 PIN=374097`); }
    else if (c === 'sleep') { if (a) this.sleep = a === 'on'; this.say(this.sleep ? 'sleep on (MCU sleeps between radio events)' : 'sleep off'); }
    else if (c === 'lowbatt') this.say(a && a !== 'off' && (+a < 2800 || +a > 4000) ? 'usage: lowbatt <2800..4000 mV> [<resume mV>] | lowbatt off' : 'lowbatt off  (battery now 0 mV)');
    else if (c === 'loc') { if (a) this.loc = a; this.say('loc ' + (this.loc || 'off')); }
    else if (c === 'kiss') { if (a === 'auto') { this.kiss = this.kissSaved = true;      // from here on USB text is ignored
        this.say('KISS ON (persisted): USB is now an RNode, RNS packets routed by destination.', 'Exit: KISS cmd 0xFF (runtime), or `kiss off` over BLE console.'); }
      else if (a === 'off') { this.kiss = this.kissSaved = false; this.say('KISS off (persisted)'); }
      else this.say(`kiss ${this.kiss ? 'on' : 'off'} dst=${this.kiss ? 'auto' : '0'.repeat(32)}`); }
    else if (c === 'reboot') { this.kiss = this.kissSaved; this.buf = Buffer.alloc(0); }
    else if (c === 'nbrdump') this.say(`[nbrs] ${SOLAR} age=6s rssi=-71 snr=11 batt=90%`, `  nbr ${GW} q_rx=100 alias=13`);
    else if (c === 'status') { this.say('status query sent'); if (!n) return; if (n.dropStatus > 0) { n.dropStatus--; return; }
      // the nbr line is what the far node hears: it must not be taken for our own measurement
      this.say(`[loc] ${a} cell=${n.cell || 'none'}`);
      this.say(`[set] ${a} lowbatt=3250/3550 beacon=auto sleep=1${n.board ? ' board=' + n.board : ''}`);
      this.say(`[status] ${a} fw=0.18.0-56-gabc up=450min sf=7 pwr=22 batt=4061mV/90% role=repeater ble=0 name=${n.name}`, `  nbr ${SOLAR} q_rx=100 q_tx=100 rssi=-13 snr=12`); }
    else if (c === 'ctrlsend') this.signed(Buffer.from(a, 'hex'));
    else if (c === 'fwquery') { if (!n) return; const f = n.fw, total = Math.ceil(f.size / 192), miss = [];
      if (f.state === 1) f.state = 2;                       // erased by the next question
      else if (f.state === 2) for (let i = 0; i < total && miss.length < 4; i++) if (!f.got.has(i)) { let k = 1; while (i + k < total && k < 8 && !f.got.has(i + k)) k++; miss.push(i + '+' + k); i += k; }
      this.say(`[fwx] ${a} state=${f.state} have=${f.got.size}/${total} missing=${miss.join(',')}`); }
    else if (c === 'fwsend') { if (!n) return; this.sends = (this.sends || 0) + 1; if (this.sends % 7 === 0) return this.say('busy');
      this.say('ok ' + b); if (n.dropChunks.delete(+b)) return;        // lost on the air
      const data = Buffer.from(d, 'hex'); if (data.length !== Math.min(192, n.fw.size - b * 192)) { this.cut = (this.cut || 0) + 1; return; }   // as fwxfer.h wants()
      n.fw.got.set(+b, data); const total = Math.ceil(n.fw.size / 192);
      if (n.fw.got.size === total) { n.fw.image = Buffer.concat([...Array(total).keys()].map(i => n.fw.got.get(i))); n.fw.state = this.hashOf(n.fw.image) === n.fw.hash ? 3 : 4; } }
  }
  signed(m) {
    const body = m.subarray(0, m.length - 64), id = body.subarray(2, 18).toString('hex').toUpperCase(), n = this.nodes[id];
    this.say('[ctrl] command flooded'); if (!n) return;
    const counter = body.readUInt32LE(body.length - 4);
    if (body[0] !== 2 || !n.key || !signedBy(n.key, Buffer.concat([DOMAIN, body]), m.subarray(-64)) || counter <= n.counter) { n.rejected++; return; }
    n.counter = counter; const cmd = body[1];
    const ack = (v, prov = 0) => this.say(`[ctrl] ack ${id} cmd=${cmd} applied=${v} provisional=${prov} counter=${counter}`);
    if (cmd === 1 || cmd === 2) { n.applied.push({ cmd, power: body.readInt8(18) }); return ack(body.readInt8(18), cmd === 1 ? 1 : 0); }
    if (cmd !== 7) return;
    const key = body[18], val = body.subarray(19, 51); n.applied.push({ cmd, key, val });
    if (key === 2) n.name = val.toString().replace(/\0+$/, '');
    if (key === 10) n.cell = val.readUInt32BE(0) === 0x80858694 ? 'G22RD5' : '';
    if (key === 8) { const size = val.readUInt32LE(0), hash = val.subarray(4).toString('hex'); if (n.fw.hash !== hash) n.fw = { state: 1, size, hash, got: new Map() }; }
    if (key === 9 && n.fw.state === 3 && val.subarray(0, 28).toString('hex') === n.fw.hash) n.installed = n.fw.image;
    ack(key);
  }
}
