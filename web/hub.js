// hub.js: logic for the web page (index.html).
// Two halves: (1) the in-browser nRF52 serial-DFU flashing steps, and (2) node set-up over
// one console connection (USB or BLE): role, name, Bluetooth PIN, Reticulum (RNode) mode,
// radio, battery, sleep and low-battery cut-off, controller key, and a raw console.
'use strict';
const $ = id => document.getElementById(id);
// Firmware is served same-origin from ./fw/ (the Pages deploy + refresh_web_fw.sh stage it
// there; the rlmctl dashboard serves /fw/ itself).
// A board's files are called after its value in the list (the PlatformIO env).
const boardFile = board => board;
// ESP32 boards don't use the nRF52 serial-DFU path: they flash via ESP Web Tools (Web Serial),
// from the manifest under ./fw/.
const isEsp32 = board => /-esp32(s3|c6)?$/.test(board);
const NUS='6e400001-b5a3-f393-e0a9-e50e24dcca9e', NUS_RX='6e400002-b5a3-f393-e0a9-e50e24dcca9e', NUS_TX='6e400003-b5a3-f393-e0a9-e50e24dcca9e';

function log(m) { const el=$('log'); el.textContent=(el.textContent+m+'\n').split('\n').slice(-200).join('\n'); el.scrollTop=el.scrollHeight; }
// Save a UF2 under a name that says which release it is:
// rak-4631-nrf52840-v0.18.0-74-gabc1234.uf2. The file on the server keeps its fixed name.
// From another site neither the version nor the name
// can be had; the browser then saves it as it is called there.
async function saveUf2(base, file) {
  let v = '';
  try { const r = await fetch(base+'version.txt', {cache:'no-store'}); if (r.ok) v = (await r.text()).trim(); } catch(e) {}
  const a = document.createElement('a');
  a.href = base+file+'.uf2'; a.download = file+(/^[\w.+-]{1,60}$/.test(v) ? '-v'+v : '')+'.uf2';
  document.body.append(a); a.click(); a.remove();
}
function fwBaseUrl() { return ($('fwBase').value.trim() || './fw/'); }

// ---------- this browser's controller key (kept in localStorage) ----------
let ctrlKeys = null;
(async function ctrlInit() {
  try {
    const saved = JSON.parse(localStorage.getItem('agn-ctrl-key') || 'null');
    if (saved) {
      const priv = await crypto.subtle.importKey('pkcs8',
        Uint8Array.from(atob(saved.priv), c=>c.charCodeAt(0)), {name:'Ed25519'}, true, ['sign']);
      ctrlKeys = { priv, pubHex: saved.pub };
    } else {
      const kp = await crypto.subtle.generateKey({name:'Ed25519'}, true, ['sign','verify']);
      const priv = btoa(String.fromCharCode(...new Uint8Array(await crypto.subtle.exportKey('pkcs8', kp.privateKey))));
      const pub = [...new Uint8Array(await crypto.subtle.exportKey('raw', kp.publicKey))]
                  .map(b=>b.toString(16).padStart(2,'0')).join('').toUpperCase();
      localStorage.setItem('agn-ctrl-key', JSON.stringify({priv, pub}));
      ctrlKeys = { priv: kp.privateKey, pubHex: pub };
    }
    $('pubShort').textContent = ctrlKeys.pubHex.slice(0,8)+'…'+ctrlKeys.pubHex.slice(-8);
  } catch (e) { $('pubShort').textContent = '(controller crypto unavailable)'; }
})();

// ---------- step flow ----------
function setStep(n) {
  for (let i=1;i<=4;i++) {
    $('st-'+i).classList.toggle('on', i===n);
    $('st-'+i).classList.toggle('done', i<n);
    $('step'+i).classList.toggle('hide', i!==n);
  }
  window.scrollTo(0,0);
}

// ---------- flashing ----------
async function doFlash() {
  const board = $('board').value;
  $('boardMsg').classList.toggle('hide', !!board);
  if (!board) { $('board').focus(); return; }
  $('flashBoard').textContent = $('board').selectedOptions[0].text;

  // ESP32-S3 boards: hand off to ESP Web Tools (point its install button at the manifest).
  if (isEsp32(board)) {
    setStep(2);
    $('nrfFlash').classList.add('hide');
    $('espFlash').classList.remove('hide');
    $('deckHint').classList.toggle('hide', board !== 'lilygo-tdeck-esp32s3');
    $('espBtn').setAttribute('manifest', fwBaseUrl() + boardFile(board) + '.manifest.json');
    return;
  }

  // nRF52 boards: in-browser serial DFU.
  $('espFlash').classList.add('hide');
  $('nrfFlash').classList.remove('hide');
  setStep(2); $('uf2Fallback').classList.add('hide'); $('bootPick').classList.add('hide');
  $('prog').style.width='0';
  $('dlUf2').onclick = () => saveUf2(fwBaseUrl(), boardFile(board));

  if (!('serial' in navigator)) { flashFail('Web Serial not supported — use Chrome/Edge, or the UF2 fallback.'); return; }
  let dfu;
  try {
    $('flashState').textContent='fetching firmware…';
    const r = await fetch(fwBaseUrl()+boardFile(board)+'.dfu.json');
    if (!r.ok) throw new Error('HTTP '+r.status);
    dfu = await r.json();
    log('firmware: '+dfu.app_size+' B');
  } catch (e) { flashFail('Could not fetch firmware ('+e+').'); return; }

  let port;
  try {
    port = await navigator.serial.requestPort();
  } catch (e) { setStep(1); return; }   // user cancelled the picker

  try {
    if (!$('isBoot').checked) {
      // The 1200-baud touch reboots the app into its UF2/serial bootloader, which
      // re-enumerates as a DIFFERENT USB device — the SerialPort picked above goes
      // stale and must NOT be reused (reusing it was the "flasher doesn't realize
      // it's in bootloader mode" bug). Arm the 'connect' listener BEFORE touching:
      // a bootloader port this browser has flashed before is still granted and pops
      // in with zero extra clicks; a first-time board needs one more picker (a
      // requestPort needs a fresh user gesture, hence the button).
      $('flashState').textContent='rebooting to bootloader…'; log('1200-baud touch');
      const armed = waitForBootPort(5000);
      await DFU.touch(port);
      $('flashState').textContent='waiting for bootloader port…';
      let boot = await armed;
      if (boot) {
        log('bootloader port appeared — continuing');
        await new Promise(r => setTimeout(r, 300));      // let the OS finish enumerating
      } else {
        $('flashState').textContent='in bootloader — select its port';
        log('first flash of this board: grant its bootloader port in the picker');
        boot = await askBootPort();
        if (!boot) { setStep(1); return; }
      }
      port = boot;
    }
    $('flashState').textContent='flashing…';
    await DFU.flash(port, dfu, { log, prog: p => { $('prog').style.width=p+'%'; $('flashState').textContent='flashing… '+p+'%'; } });
    $('flashState').textContent='flashed ✓'; $('flashState').className='pill ok';
    log('done — node rebooting');
    setTimeout(afterFlash, 1500);
  } catch (e) {
    log('DFU error: '+e);
    flashFail('Auto-flash failed — use the UF2 fallback below.');
  }
}
// Resolve with the bootloader's SerialPort when it re-enumerates, or null on timeout.
// 'connect' only fires for ports this origin was already granted — i.e. boards flashed
// from this browser before. First-time boards time out here and go through askBootPort.
function waitForBootPort(timeoutMs) {
  return new Promise(resolve => {
    let done = false;
    const finish = p => { if (!done) { done = true;
      navigator.serial.removeEventListener('connect', onConn); resolve(p); } };
    const onConn = e => finish(e.port || e.target);      // SerialConnectionEvent vs spec
    navigator.serial.addEventListener('connect', onConn);
    setTimeout(() => finish(null), timeoutMs);
  });
}
// Second port picker for a first-time board. requestPort needs a user gesture, so it
// runs from the button click; cancelling the picker leaves the button up for another
// try. Resolves null on "start over".
function askBootPort() {
  return new Promise(resolve => {
    $('bootPick').classList.remove('hide');
    $('bootPickBtn').onclick = async () => {
      try {
        const p = await navigator.serial.requestPort();
        $('bootPick').classList.add('hide');
        resolve(p);
      } catch (e) { /* picker cancelled — button stays for another go */ }
    };
    $('bootPickCancel').onclick = () => { $('bootPick').classList.add('hide'); resolve(null); };
  });
}
function flashFail(msg) {
  $('flashState').textContent = msg; $('flashState').className='pill bad';
  $('uf2Fallback').classList.remove('hide');
}
function afterFlash() { setStep(3); }
function markReady() {
  $('readyNode').textContent = $('name_in').value || provNodeId || 'node';
  // This page paused RNode mode: start it again, or no Reticulum app can use the node.
  if (provConnected && kissSaved) $('rebootNode').onclick(); else provDisconnect();
  setStep(4);
}
function setMode(m) {
  $('tab-flash').classList.toggle('hide', m!=='flash'); $('tab-remote').classList.toggle('hide', m!=='remote');
  $('mode-flash').classList.toggle('on', m==='flash');   $('mode-remote').classList.toggle('on', m==='remote');
}
function resetWizard() { provDisconnect(); setStep(1); }

// ---------- a reusable node connection (USB serial or BLE NUS), text console ----------
function makeConn() {
  let port=null, dev=null, writer=null, reader=null, onText=()=>{}, onLost=()=>{}, buf='', inFrame=false, sending=Promise.resolve();
  function feed(bytes) {
    for (const b of bytes) {
      if (b===0x7E) { inFrame=!inFrame; continue; }     // HDLC tunnel frame — not console text
      if (inFrame) continue;
      if (b===0x0D) continue;
      if (b===0x0A) { onText(buf); buf=''; } else if (buf.length<400) buf+=String.fromCharCode(b);
    }
  }
  return {
    set onLine(fn){ onText=fn; },
    set onGone(fn){ onLost=fn; },       // the port went away by itself (unplugged, restarted)
    get usb(){ return !!port; },
    // A node in RNode (KISS) mode ignores text on USB. KISS command 0xFF hands the console
    // back until the node restarts; the saved setting stays. A node in console mode sees
    // three stray bytes, and the newline discards them.
    async wake() { if (port && writer) await writer.write(new Uint8Array([0xC0,0xFF,0xC0,0x0A])); },
    async serial() {
      const p = await navigator.serial.requestPort(); await p.open({baudRate:115200});
      port = p; buf=''; inFrame=false;
      writer = port.writable.getWriter();
      await this.wake();
      const rd = reader = p.readable.getReader();
      (async()=>{ try{for(;;){const{value,done}=await rd.read(); if(done)break; feed(value);}}catch(e){}
        if (reader===rd) onLost(); })();
      return 'USB';
    },
    async ble() {
      dev = await navigator.bluetooth.requestDevice({filters:[{namePrefix:'RLM-'},{namePrefix:'ALN-'},{namePrefix:'RNode'}], optionalServices:[NUS]});
      const srv = await (await dev.gatt.connect()).getPrimaryService(NUS);
      const rx = await srv.getCharacteristic(NUS_RX), tx = await srv.getCharacteristic(NUS_TX);
      await tx.startNotifications();
      tx.addEventListener('characteristicvaluechanged', e=>feed(new Uint8Array(e.target.value.buffer)));
      writer = { write: async s => { const d=new TextEncoder().encode(s); for(let i=0;i<d.length;i+=20) await rx.writeValueWithoutResponse(d.slice(i,i+20)); } };
      return 'BLE '+dev.name;
    },
    // one line at a time: the pieces of a long one must not mix with the next
    send(line) { const r=sending.then(()=>this.sendNow(line)); sending=r.catch(()=>{}); return r; },
    async sendNow(line) { if(!writer) return; const s=line+'\n';
      if (writer.write.length===1 && dev) await writer.write(s);
      else { // ESP32 native USB keeps 256 bytes and drops the rest of a longer line: send it in pieces
        const d=new TextEncoder().encode(s), w=writer;
        for(let i=0;i<d.length;i+=128) { if(i) await new Promise(r=>setTimeout(r,25)); await w.write(d.slice(i,i+128)); } } },
    // The port only closes once both its streams are released; without that it stays open and
    // the next connect fails.
    async close() {
      const p=port, rd=reader, wr=writer, d=dev; port=reader=writer=dev=null; sending=Promise.resolve();
      if (p) { try{ await rd.cancel(); }catch(e){} try{ rd.releaseLock(); }catch(e){} try{ wr.releaseLock(); }catch(e){} try{ await p.close(); }catch(e){} }
      try{ d&&d.gatt.disconnect(); }catch(e){}
    }
  };
}

// ---------- provision & configure (one connection) ----------
let prov = makeConn(), provNodeId = null, provConnected = false, loadedRf = null, bleEnableTried = false, kissPaused = false;
let kissSaved = null, roleBusy = false;       // RNode mode as saved in the node (null: not read yet)
const pausedNodes = new Set();                // nodes whose RNode mode this page paused; they report "off" until restarted
// ---- one action at a time: send a command, wait for the node's answer, show the result ----
let asks = [], actQueue = Promise.resolve();
const wait = ms => new Promise(r => setTimeout(r, ms));
function say(state, text){ const e=$('provMsg'); e.textContent=text; e.className=state; }
function ask(line, re, ms=2500){             // the answering line, or null
  return new Promise(done => {
    const a = { re, done: t => { asks = asks.filter(x => x!==a); clearTimeout(timer); done(t); } };
    const timer = setTimeout(() => a.done(null), ms);
    asks.push(a); Promise.resolve(prov.send(line)).catch(() => a.done(null)); }); }
async function askSure(line, re){            // once more after waking the console, in case RNode mode has the port
  const t = await ask(line, re); if (t!==null || !provConnected) return t;
  try { await prov.wake(); } catch(e){} await wait(300); return ask(line, re); }
const NO_ANSWER = 'The node did not answer, so nothing is confirmed. Connect again; if that does not help, press its reset button first.';
// Runs `line`; `re` matches any answer to it. Shows the node's answer, or that there was none.
function act(what, line, re, after){
  return actQueue = actQueue.then(async () => {
    if (!provConnected) return null;
    say('', what+'…'); const t = await askSure(line, re);
    if (t===null) { if (provConnected) say('bad', '✗ '+what+': '+NO_ANSWER); }
    else if (/^usage/.test(t)) say('bad', '✗ '+what+': the node refused the value ('+t+')');
    else say('ok', '✓ '+(after ? after(t) : what+': '+t));
    return t; }); }
// Which role the node really has, from what it reported.
function roleShow(){ const sl=$('sleep_val').textContent, known = kissSaved!==null && sl!=='—';
  const r = !known ? '' : kissSaved && sl==='off' ? 'companion' : !kissSaved && sl==='on' ? 'repeater' : 'none';
  $('card_companion').classList.toggle('on', r==='companion'); $('card_repeater').classList.toggle('on', r==='repeater');
  $('role_txt').textContent = r==='' ? '' : r==='none' ? 'This node is not set up as either one yet.' : 'This node is set up as a '+r+'.'; }
function pwrPill(){ const sl=$('sleep_val').textContent, lb=$('lb_val').textContent;
  mark('ck-pwr', sl==='on' ? 'ok' : '', 'sleep '+sl+(lb==='—' ? '' : lb==='off' ? ', no cut-off' : ', cut-off set')); }
// Bluetooth card: usable only on a board that has Bluetooth.
let hasBle = true;
const BLE_RE = /^BLE name=|^unknown cmd: ble\b/;
function bleShow(has){ hasBle = has; for (const i of ['enable','disable','newpin','setbtn']) $(i).disabled = !has;
  if (!has) { $('advstate').textContent = 'No Bluetooth in this firmware: update it, or use USB'; mark('ck-pin','','not available'); } }
// The connected node's friendly name: in the field, and next to the connect buttons.
function nameShow(n){ if (document.activeElement !== $('name_in')) $('name_in').value = n; $('provName').textContent = n || 'no name set'; }
function plog(m){ const el=$('provLog'); el.textContent=(el.textContent+m+'\n').split('\n').slice(-200).join('\n'); el.scrollTop=el.scrollHeight; }
function mark(id, state, text){ const e=$(id); e.textContent=text; e.className='pill'+(state?' '+state:''); }

function fillRf(r){
  $('rf_freq').value = (r.freq_hz/1e6).toFixed(3).replace(/\.?0+$/,'');
  for(const o of $('rf_bw').options){ if(Math.round(parseFloat(o.value)*1000)===r.bw_hz){ $('rf_bw').value=o.value; break; } }
  $('rf_sf').value  = String(r.sf);
  $('rf_cr').value  = String(r.cr);
  $('rf_sync').value= r.sync.toString(16).toUpperCase().padStart(2,'0');
  $('rf_pre').value = String(r.preamble);
  $('rf_pwr').value = String(r.power_dbm); $('rf_pwr_val').textContent = r.power_dbm;
}
function formRf(){
  return {
    freq_hz: Math.round(parseFloat($('rf_freq').value)*1e6),
    bw_hz:   Math.round(parseFloat($('rf_bw').value)*1000),
    sf:+$('rf_sf').value, cr:+$('rf_cr').value, power_dbm:+$('rf_pwr').value,
    sync: parseInt($('rf_sync').value||'0',16), preamble:+$('rf_pre').value,
  };
}

prov.onLine = t => {
  plog(t);
  for (const a of [...asks]) if (a.re.test(t)) a.done(t);
  if (typeof remoteLine === 'function') remoteLine(t);
  let m;
  // Node id = the full 32-hex from id=/node=/registered…at; fall back to the RLM- adv name.
  if ((m=t.match(/(?:\bid=|node[= ]|registered.* at )([0-9A-F]{8,64})/i)) || (m=t.match(/(?:RLM|ALN)-([0-9A-F]{8,64})/i))) {
    provNodeId = m[1].toUpperCase(); $('provNode').textContent = provNodeId; $('provNode').className='pill ok';
  }
  if ((m=t.match(/^fw[= ](\S+)/))) $('provFw').textContent='fw '+m[1];
  if ((m=t.match(/PIN=(\d{6})/))) $('pin').textContent=m[1].split('').join(' ');
  // friendly name: `name: <v>` / `name set: <v>`; `(none …)`/cleared => blank
  if ((m=t.match(/^name(?: set)?: (.+)$/))) nameShow(m[1].startsWith('(none') ? '' : m[1]);
  if (/^name cleared/.test(t)) nameShow('');
  if ((m=t.match(/^node [0-9A-F]{32} .*\bname=(.*)$/))) nameShow(m[1].trim());      // `info`
  // RNode mode: `kiss on|off dst=…`, the on/off replies, and the line printed when this page paused it
  if (/^KISS: returned to console/.test(t)) { kissPaused = kissSaved = true; if (provNodeId) pausedNodes.add(provNodeId); mark('ck-kiss','ok','✓ on (paused for this page; reboot to resume)'); }
  else if ((m=t.match(/^kiss (on|off) dst=(\S+)/))) { if (m[1]==='off' && pausedNodes.has(provNodeId)) { kissPaused = kissSaved = true; mark('ck-kiss','ok','✓ on (paused for this page; reboot to resume)'); }
    if (!kissPaused) kissSaved = m[1]==='on'; if (!(kissPaused && m[1]==='off'))
    mark('ck-kiss', m[1]==='on'?'ok':'', m[1]==='on' ? '✓ on'+(m[2]==='auto'?'':' (fixed peer)') : 'off'); }
  else if (/^KISS ON \(persisted\)/.test(t)) { kissSaved = true; mark('ck-kiss','ok','✓ on (saved; reboot to start)');
    // From this line on the node takes USB for RNode data and ignores text: take the console back.
    if (prov.usb) prov.wake().catch(()=>{}); }
  else if (/^KISS off \(persisted\)/.test(t)) { kissPaused = kissSaved = false; pausedNodes.delete(provNodeId); mark('ck-kiss','','off'); }
  // repeater power: `sleep on …|sleep off`, `lowbatt off …|lowbatt cut=…mV resume=…mV (…)`
  if ((m=t.match(/^sleep (on|off)/))) { $('sleep_val').textContent = m[1]; pwrPill(); }
  if ((m=t.match(/^lowbatt cut=(\d+)mV resume=(\d+)mV/))) { lbFill($('lb_cut'), $('lb_res'), m[1], m[2]); $('lb_val').textContent = m[1]+' mV, resume '+m[2]+' mV'
      + (/NOT calibrated/.test(t) ? ' (inactive: calibrate the battery first)' : ''); pwrPill(); }
  else if (/^lowbatt off/.test(t)) { $('lb_val').textContent = 'off'; pwrPill(); }
  roleShow();
  if ((m=t.match(/^loc (off|[0-9A-HJKMNP-TV-Z]{6})$/))) locShow($('loc_val'), m[1]==='off' ? '' : m[1]);
  else if (/^unknown cmd: loc\b/.test(t)) $('loc_val').textContent = 'this firmware has no location: update it';
  // battery
  if ((m=t.match(/^batt raw=(\d+) mv=(\d+) pct=(\d+)/))) $('batt_val').textContent=m[2]+' mV — '+m[3]+'%  (raw '+m[1]+')';
  else if ((m=t.match(/^batt raw=(\d+) UNCALIBRATED/))) $('batt_val').textContent='raw '+m[1]+' — UNCALIBRATED';
  else if ((m=t.match(/^batt mv=(\d+) pct=(\d+)/))) $('batt_val').textContent=m[1]+' mV — '+m[2]+'%';
  if ((m=t.match(/batt=(\d+)mV\/(\d+)%/))) $('batt_val').textContent=m[1]+' mV — '+m[2]+'%';
  // BLE advertising state. ESP32-S3 firmware before 0.18.0-69 has no Bluetooth and does not know the command.
  if (/^unknown cmd: ble\b/.test(t)) bleShow(false);
  if ((m=t.match(/adv(?:ertising)?=([01])/))){ const on=m[1]==='1';
    $('advstate').textContent='BLE: '+(on?'ON, advertising':'off');
    if(on){ mark('ck-pin','ok','✓ BLE on'); bleEnableTried=false; }
    else if(bleEnableTried){ mark('ck-pin','warn','saved — RESET the node to advertise');
      plog('runtime BLE-enable didn’t take (known on these boards). The setting is SAVED —'
         +' press the node’s RESET button / power-cycle it, and it boots advertising as RLM-…'); } }
  // radio config:  [rf] freq_hz=… bw_hz=… sf=… cr=… power_dbm=… sync=0x4D preamble=… (active)
  if (t.startsWith('[rf]') && t.includes('(active)')) {
    const g=k=>{ const mm=t.match(new RegExp(k+'=(-?(?:0x)?[0-9A-Fa-f]+)')); return mm?mm[1]:null; };
    const r={ freq_hz:+g('freq_hz'), bw_hz:+g('bw_hz'), sf:+g('sf'), cr:+g('cr'),
              power_dbm:+g('power_dbm'), sync:parseInt(g('sync'),16), preamble:+g('preamble') };
    if(!isNaN(r.freq_hz)){ loadedRf=r; fillRf(r); }
  }
  // controller key
  if (/ctrlkey set/i.test(t)) mark('ck-key','ok','✓ provisioned');
  if (/none \(control/i.test(t)) mark('ck-key','bad','no key on node');
  if ((m=t.match(/^ctrlkey ([0-9A-F]{2})([0-9A-F]{2})\.\.([0-9A-F]{2})([0-9A-F]{2}) counter=(\d+)/i))) {
    // the node shows the first and last two bytes: compare with the key in the box, else this browser's
    const typed = $('key_in').value.trim().toUpperCase();
    const pk = /^[0-9A-F]{64}$/.test(typed) ? typed : (ctrlKeys ? ctrlKeys.pubHex : '');
    const shown = (m[1]+m[2]+'…'+m[3]+m[4]).toUpperCase();
    const match = pk && (m[1]+m[2]).toUpperCase()===pk.slice(0,4) && (m[3]+m[4]).toUpperCase()===pk.slice(-4);
    mark('ck-key', match?'ok':'warn', match ? '✓ '+shown+' set' : 'node has '+shown);
  }
};

// Connection state for the Remote nodes tab, which has no console of its own.
function connShow(state, text){ if (typeof remConn === 'function') remConn(state, text); }
prov.onGone = () => { plog('the USB port closed (unplugged or restarted)'); provDisconnect(); connShow('bad','USB port closed: connect again');
  say('warn','The USB port closed (unplugged or restarted). Connect again.'); };
async function provConnect(kind) {          // true when the port is open
  $('provLog').textContent=''; say('','');
  try {
    if (provConnected) await provDisconnect();
    const label = await (kind==='usb'?prov.serial():prov.ble()); $('provNode').textContent=label;
    provConnected = true; kissPaused = false; kissSaved = null; bleShow(true); plog('connected — reading node…');
    setTimeout(()=>act('Reading the node','info',/^node [0-9A-F]{32} /,                // fw + node id + mesh state
      ()=>'Connected to '+($('name_in').value || 'a node without a name')), 400);
    setTimeout(()=>prov.send('rf show'), 800);    // radio PHY -> fills the form
    setTimeout(()=>prov.send('ble'), 1200);       // BLE state + PIN
    setTimeout(()=>prov.send('ctrlkey'), 1600);   // is a controller key already present
    setTimeout(()=>prov.send('name'), 2000);      // friendly name
    setTimeout(()=>prov.send('batt'), 2800);      // battery reading
    setTimeout(()=>prov.send('kiss'), 3200);      // RNode mode
    setTimeout(()=>prov.send('sleep'), 3600);     // repeater power
    setTimeout(()=>prov.send('lowbatt'), 4000);
    setTimeout(()=>prov.send('loc'), 4400);       // location
    return true;
  } catch(e){
    const why = e.name==='NotFoundError' ? 'no port chosen'
      : e.name==='NetworkError' || e.name==='InvalidStateError' ? 'the port is in use by another program or tab, or the board was just unplugged' : String(e);
    plog('connect failed: '+why); say('bad','✗ Not connected: '+why); connShow('bad','not connected: '+why); return false; }
}
async function provDisconnect(){ const closing=prov.close(); provNodeId=null; provConnected=false; connShow('','not connected');
  $('provName').textContent=''; $('name_in').value='';
  $('provNode').textContent='not connected'; $('provNode').className='pill'; $('provFw').textContent='fw —';
  for (const id of ['ck-pin','ck-key','ck-kiss','ck-pwr']) mark(id,'','pending');
  $('sleep_val').textContent='—'; $('lb_val').textContent='—'; kissSaved=null; roleShow(); await closing; }
function needConn(){ if(!provConnected){ plog('⚠ connect to the node first (USB or BLE)'); say('bad','✗ Connect to the node first.'); return false; } return true; }

async function applyRf(){
  if(!needConn()) return;
  const r=formRf();
  if(isNaN(r.freq_hz)||isNaN(r.sync)){ say('bad','✗ Radio: bad frequency or sync word'); return; }
  const crit = !loadedRf || r.freq_hz!==loadedRf.freq_hz || r.bw_hz!==loadedRf.bw_hz || r.sf!==loadedRf.sf;
  if(crit && !confirm(
      'This changes a network-wide PHY parameter (frequency/bandwidth/SF).\n\n'+
      'This node will RETUNE and stop hearing any node still on the old settings.\n'+
      'Only proceed if every node will be moved to these settings.\n\nApply anyway?')) return;
  const hex=r.sync.toString(16).toUpperCase().padStart(2,'0');
  await prov.send('rf freq '+r.freq_hz);
  await prov.send('rf bw '+$('rf_bw').value);
  await prov.send('rf sf '+r.sf);
  await prov.send('rf cr '+r.cr);
  await prov.send('rf power '+r.power_dbm);
  await prov.send('rf sync 0x'+hex);
  await prov.send('rf preamble '+r.preamble);
  await prov.send('rf apply');
  await wait(400);
  const t = await act('Applying the radio settings','rf show',/^\[rf\].*\(active\)/, ()=>'Radio settings read back'), n = loadedRf;
  if (t!==null) { const same = Math.abs(n.freq_hz-r.freq_hz)<200 && Math.abs(n.bw_hz-r.bw_hz)<100 && n.sf===r.sf && n.cr===r.cr && n.power_dbm===r.power_dbm && n.sync===r.sync && n.preamble===r.preamble;
    say(same?'ok':'bad', same ? '✓ Radio settings applied' : '✗ The node did not take all radio settings. The form shows what it uses now.'); }
}

// connection
$('provConnectUsb').onclick=()=>provConnect('usb');
$('provConnectBle').onclick=()=>provConnect('ble');
// controller key
$('key_browser').onclick=()=>{ if(ctrlKeys) $('key_in').value=ctrlKeys.pubHex; else say('bad','✗ This browser has no controller key'); };
$('provKey').onclick=async()=>{ if(!needConn())return;
  const k=$('key_in').value.trim().toUpperCase();
  if(!/^[0-9A-F]{64}$/.test(k)){ say('bad','✗ Controller key: paste 64 hex characters, or click "Use this browser\'s key"'); return; }
  mark('ck-key','warn','setting…'); 
  if (await act('Setting the controller key','ctrlkey '+k,/^ctrlkey set|^usage: ctrlkey/,()=>'Controller key set')===null) mark('ck-key','bad','not confirmed'); else prov.send('ctrlkey'); };
// node name
$('name_set').onclick=()=>{ if(!needConn())return; const v=$('name_in').value.trim();
  if(!v){ say('bad','✗ Type a name first.'); return; } act('Setting the name','name '+v,/^name set: /,t=>'Name saved: '+t.slice(10)); };
$('name_in').addEventListener('keydown',e=>{ if(e.key==='Enter') $('name_set').onclick(); });
$('name_clear').onclick=()=>{ if(!needConn())return; act('Clearing the name','name clear',/^name cleared/,()=>'Name cleared'); };
// BLE pairing
$('enable').onclick=()=>{ if(!needConn())return; bleEnableTried=true; mark('ck-pin','warn','enabling…');
  plog('→ ble on (the setting is saved either way). If BLE stays off below, the runtime enable'
     +' didn’t take on this board — RESET / power-cycle the node and it boots advertising.');
  act('Turning Bluetooth on','ble on',/^BLE name=/,t=>'Bluetooth setting saved: on'+(/advertising=1/.test(t)?'':'. It starts after "Reboot node"')); };
$('disable').onclick=()=>{ if(needConn()) act('Turning Bluetooth off','ble off',/^BLE name=/,()=>'Bluetooth off'); };
$('newpin').onclick=()=>{ if(needConn()) act('Setting a new PIN','blepin random',/^BLE PIN=/,t=>'New PIN saved: '+t.slice(8,14)); };
$('setbtn').onclick=()=>{ if(!needConn())return; const p=$('setpin').value; if(/^\d{6}$/.test(p)) act('Setting the PIN','blepin '+p,/^BLE PIN=/,t=>'PIN saved: '+t.slice(8,14)); else say('bad','✗ The PIN must be 6 digits'); };
// radio
$('rf_pwr').oninput=()=>$('rf_pwr_val').textContent=$('rf_pwr').value;
$('rf_apply').onclick=applyRf;
$('rf_reload').onclick=()=>{ if(needConn()) act('Reading the radio settings','rf show',/^\[rf\].*\(active\)/,()=>'Radio settings read'); };
// battery
$('batt_read').onclick=()=>{ if(needConn()) act('Battery','batt',/^batt[ :]/); };
$('batt_cal').onclick=()=>{ if(!needConn())return; let v=+$('batt_mv').value;
  if(v>0&&v<10) v=Math.round(v*1000);                       // volts entered (4.02) -> mV
  if(v>=1000&&v<=6000) act('Battery calibration','batt cal '+v,/^batt[ :]|^usage: batt/); else say('bad','✗ Enter the measured battery voltage (4.02 V or 4020 mV)'); };
// role presets: the same commands as the cards below, in one go
// RNode mode takes the USB port at once; it counts as done when this page has the console back.
const kissRe = () => prov.usb ? /^KISS: returned to console/ : /^KISS ON \(persisted\)/;
const kissOn = () => act('Turning Reticulum mode on','kiss auto',kissRe(),()=>'Reticulum mode saved: on. It starts after "Reboot node".');
async function role(steps, what){ if(!needConn() || roleBusy) return;
  roleBusy = true; $('role_companion').disabled = $('role_repeater').disabled = true;
  await (actQueue = actQueue.then(async () => {
    bleEnableTried = steps.some(s => s[0]==='ble on');
    for (const [i,[line,re]] of steps.entries()) {
      if (!provConnected) return;
      say('', 'Setting up as a '+what+': '+(i+1)+' of '+steps.length+'…');
      if (await askSure(line, re)===null) { if (provConnected) say('bad','✗ Setting up as a '+what+' stopped at "'+line+'". '+NO_ANSWER); return; }
    }
    say('ok','✓ Set up as a '+what+'. Set the name and the other items, then press "Reboot node" at the bottom to start with these settings.'
      +(!hasBle && what==='companion' ? ' This firmware has no Bluetooth for this board: update it, or connect your app over USB.' : ''));
    prov.send('lowbatt');
  }));
  roleBusy = false; $('role_companion').disabled = $('role_repeater').disabled = false; }
$('role_companion').onclick=()=>role([['sleep off',/^sleep off/],['ble on',BLE_RE],['kiss auto',kissRe()]],'companion');
$('role_repeater').onclick=()=>role([['kiss off',/^KISS off/],['ble off',BLE_RE],['sleep on',/^sleep on/]],'repeater');
// Reticulum (RNode mode) and repeater power
$('kiss_on').onclick=()=>{ if(needConn()) kissOn(); };
$('kiss_off').onclick=()=>{ if(needConn()) act('Turning Reticulum mode off','kiss off',/^KISS off/,()=>'Reticulum mode off'); };
$('sleep_on').onclick=()=>{ if(needConn()) act('Turning sleep on','sleep on',/^sleep on/,()=>'Sleep on'); };
$('sleep_off').onclick=()=>{ if(needConn()) act('Turning sleep off','sleep off',/^sleep off/,()=>'Sleep off'); };
// Low-battery cut-off fields: 3300 mV and resume at cut + 300 until the node reports its own, so
// turning it on is one click. The resume level follows the cut level until it is typed in.
function lbPair(cut, res){ res.addEventListener('input',()=>{ res.dataset.own='1'; });
  cut.addEventListener('input',()=>{ const c=+cut.value; if(!res.dataset.own && c>=2800 && c<=4000) res.value=c+300; }); }
function lbFill(cut, res, c, r){ cut.value=c; res.value=r; delete res.dataset.own; }
lbPair($('lb_cut'), $('lb_res'));
$('lb_set').onclick=()=>{ if(!needConn())return; const c=+$('lb_cut').value, r=+$('lb_res').value;
  if(!(c>=2800&&c<=4000)){ say('bad','✗ The cut level must be 2800 to 4000 mV'); return; }
  act('Low-battery cut-off','lowbatt '+c+(r>0?' '+r:''),/^lowbatt |^usage: lowbatt/); };
$('lb_off').onclick=()=>{ if(needConn()) act('Turning the cut-off off','lowbatt off',/^lowbatt off/,()=>'Low-battery cut-off off'); };
// A location is one map cell of about 1 km (S2 level 13, sixcell.js): the node gets only the
// cell, never the position typed here. Returns the cell's text, or null.
function locCell(s){ const m=s.trim().match(/^(-?\d+(?:\.\d+)?)\s*[,;\s]\s*(-?\d+(?:\.\d+)?)$/); if(!m) return null;
  const r=SixCell.encode(+m[1],+m[2],13); return r.err==='OK'?SixCell.toText(r.id).text:null; }
function locUrl(cell){ const r=SixCell.fromText(cell); if(r.err!=='OK') return null; const p=SixCell.center(r.id).point, a=p.lat.toFixed(3), o=p.lon.toFixed(3);
  return `https://www.openstreetmap.org/?mlat=${a}&mlon=${o}#map=14/${a}/${o}`; }
function locShow(el, cell){ el.textContent = cell ? '' : 'none set'; const u = cell && locUrl(cell); if (!u) return;
  const a = document.createElement('a'); a.href = u; a.target = '_blank'; a.rel = 'noopener'; a.textContent = cell; a.title = 'centre of the cell, about 1 km wide'; el.append(a); }
const LOC_BAD = 'Enter latitude and longitude, as in 37.82, -122.48';
$('loc_set').onclick=()=>{ if(!needConn())return; const c=locCell($('loc_in').value); if(!c){ say('bad','✗ '+LOC_BAD); return; }
  act('Saving the location','loc '+c,/^loc [0-9A-Z]{6}$|^unknown cmd: loc/,t=>/^unknown/.test(t)?'This firmware has no location yet: update it':'Location saved: cell '+t.slice(4)); };
$('loc_off').onclick=()=>{ if(needConn()) act('Removing the location','loc off',/^loc off|^unknown cmd: loc/,()=>'No location set'); };
$('rebootNode').onclick=()=>{ if(!needConn())return; prov.send('reboot'); pausedNodes.delete(provNodeId); plog('node is restarting; reconnect in a few seconds');
  setTimeout(async()=>{ await provDisconnect(); say('warn','The node is restarting. Connect again in a few seconds.'); }, 800); };
// console
$('cmdsend').onclick=()=>{ if(!needConn())return; const c=$('cmd').value.trim(); if(c){ prov.send(c); $('cmd').value=''; } };
$('cmd').addEventListener('keydown',e=>{ if(e.key==='Enter') $('cmdsend').onclick(); });
// verify: re-read everything that should have stuck
$('verifyProv').onclick=async()=>{ if(!needConn())return; plog('— verifying —');
  await prov.send('ctrlkey'); await prov.send('ble'); await prov.send('rf show');
  await prov.send('name');
  await prov.send('kiss'); await prov.send('sleep'); await prov.send('lowbatt'); await prov.send('loc'); };
