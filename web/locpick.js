// locpick.js: "Pick on map" next to a location input. A click on the map writes the position into
// the input as "latitude, longitude" and outlines the 1 km cell the node will report (SixCell
// level 13, as locCell() in hub.js). Leaflet and the OpenStreetMap tiles load only when a map is
// first opened, so the page asks nothing of either until then. Needs sixcell.js.
(function () {
  const BASE = 'https://unpkg.com/leaflet@1.9.4/dist/';
  const SRI = { js: 'sha256-20nQCchB9co0qIjJZRGuk2/Z9VM+kNiyxNV1lvTlZBo=',
                css: 'sha256-p4NxAoJBhIIN+hmNHrzRCf9tD/miZyoHS5obTRR9BMY=' };
  const LEVEL = 13;
  let loading = null;

  function loadLeaflet() {
    if (window.L) return Promise.resolve();
    if (loading) return loading;
    loading = new Promise((ok, bad) => {
      const c = document.createElement('link');
      c.rel = 'stylesheet'; c.href = BASE + 'leaflet.css'; c.integrity = SRI.css; c.crossOrigin = 'anonymous';
      document.head.append(c);
      const s = document.createElement('script');
      s.src = BASE + 'leaflet.js'; s.integrity = SRI.js; s.crossOrigin = 'anonymous';
      s.onload = ok;
      s.onerror = () => { loading = null; s.remove(); bad(new Error('The map could not be loaded: is this computer online?')); };
      document.head.append(s);
    });
    return loading;
  }

  function parse(t) {
    const m = String(t || '').trim().match(/^(-?\d+(?:\.\d+)?)\s*[,;\s]\s*(-?\d+(?:\.\d+)?)$/);
    if (!m) return null;
    const lat = +m[1], lon = +m[2];
    return lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180 ? { lat, lon } : null;
  }
  function cellOf(lat, lon) { const r = SixCell.encode(lat, lon, LEVEL); return r.err === 'OK' ? r.id : null; }
  function cellFromText(t) { const r = t && SixCell.fromText(String(t).trim().toUpperCase()); return r && r.err === 'OK' ? r.id : null; }
  function ring(id) { const o = SixCell.outline(id, 4); return o.err === 'OK' ? o.points.map((p) => [p.lat, p.lon]) : null; }

  // input: the text field; button: opens and closes the map; cell(): the node's current cell
  // as text, or '' (used to centre the map when the field is empty).
  function attach(input, button, cell) {
    let panel = null, map = null, dot = null, box = null;
    const say = (t) => { if (panel) panel.querySelector('.lp-msg').textContent = t; };

    function show(lat, lon, id, fromClick) {
      if (!map) return;
      const r = id != null && ring(id);
      if (box) { box.remove(); box = null; }
      if (dot) { dot.remove(); dot = null; }
      if (r) box = L.polygon(r, { color: '#4fb3ff', weight: 2, fillOpacity: 0.12 }).addTo(map);
      if (lat != null) dot = L.circleMarker([lat, lon], { radius: 6, color: '#fff', weight: 2, fillColor: '#4fb3ff', fillOpacity: 1 }).addTo(map);
      const t = id != null ? SixCell.toText(id).text : '';
      if (t) say(`Cell ${t} (outlined), about 1 km across: this is all the node will report.${fromClick ? ' Press Set to send it.' : ''}`);
    }
    function pick(lat, lon) {
      input.value = `${lat.toFixed(5)}, ${lon.toFixed(5)}`;
      input.dispatchEvent(new Event('input', { bubbles: true }));
      show(lat, lon, cellOf(lat, lon), true);
    }
    function centre() {
      const p = parse(input.value);
      if (p) { map.setView([p.lat, p.lon], 14); show(p.lat, p.lon, cellOf(p.lat, p.lon)); return; }
      const id = cellFromText(cell && cell());
      if (id != null) { const c = SixCell.center(id).point; map.setView([c.lat, c.lon], 14); show(null, null, id); return; }
      map.setView([25, 0], 2);
      say('Zoom in and click where the node is, or use "My position".');
    }

    async function open() {
      if (!panel) {
        panel = document.createElement('div');
        panel.className = 'lp-panel';
        panel.innerHTML = `<div class="lp-map" style="height:320px;border-radius:8px;border:1px solid var(--line,#2b3645)"></div>
          <div class="row" style="margin:6px 0 0">
            <button class="act lp-me" type="button">My position</button>
            <span class="hint lp-msg" style="margin:0;flex:1">Loading the map…</span>
            <button class="act lp-close" type="button">Close map</button>
          </div>
          <p class="hint" style="margin:4px 0 0">Map © <a href="https://www.openstreetmap.org/copyright" target="_blank" rel="noopener">OpenStreetMap</a> contributors. The map is loaded from unpkg.com and openstreetmap.org only while you use it.</p>`;
        (input.closest('.row') || input.parentElement).after(panel);
        panel.querySelector('.lp-close').onclick = close;
        panel.querySelector('.lp-me').onclick = () => {
          if (!navigator.geolocation) { say('This browser cannot give its position.'); return; }
          say('Asking the browser for its position…');
          navigator.geolocation.getCurrentPosition(
            (g) => { map && map.setView([g.coords.latitude, g.coords.longitude], 15); pick(g.coords.latitude, g.coords.longitude); },
            (e) => say('No position from the browser: ' + (e.code === 1 ? 'permission refused.' : 'not available.')),
            { enableHighAccuracy: true, timeout: 15000 });
        };
        input.addEventListener('input', () => {
          const p = parse(input.value);
          if (map && p) show(p.lat, p.lon, cellOf(p.lat, p.lon));
        });
      }
      panel.hidden = false;
      button.textContent = 'Hide map';
      try { await loadLeaflet(); } catch (e) { say(e.message); return; }
      if (!map) {
        map = L.map(panel.querySelector('.lp-map'), { worldCopyJump: true });
        L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png',
          { maxZoom: 19, attribution: '© OpenStreetMap contributors' }).addTo(map);
        map.on('click', (e) => pick(e.latlng.lat, ((e.latlng.lng + 540) % 360) - 180));
        say('Click where the node is.');
      }
      map.invalidateSize();
      centre();
    }
    function close() { if (panel) panel.hidden = true; button.textContent = 'Pick on map'; }
    button.onclick = () => (panel && !panel.hidden ? close() : open());
  }

  window.LocPick = { attach };
})();
