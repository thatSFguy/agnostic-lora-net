/**
 * SixCell in JavaScript: a line-for-line port of src/SixCell.cpp for the
 * viewer. IDs are BigInt. Each function returns {err, ...}; err is one of
 * SixCell.ERR, matching sixcell_err_t. Keep it in step with the C library:
 * extras/viewer/check.sh compares the two.
 */
(function (root) {
  'use strict';
  const MAX_LEVEL = 30, CELLS_MAX = 2 ** 30, PI = Math.PI, EARTH_RADIUS_M = 6371000.0;
  const BASE32 = '0123456789ABCDEFGHJKMNPQRSTVWXYZ';
  const ERR = { OK: 'OK', LAT_RANGE: 'ERR_LAT_RANGE', LON_RANGE: 'ERR_LON_RANGE',
    LEVEL_RANGE: 'ERR_LEVEL_RANGE', INVALID_ID: 'ERR_INVALID_ID', BUFFER_OVERFLOW: 'ERR_BUFFER_OVERFLOW' };
  const MASK64 = (1n << 64n) - 1n;

  /* Where a face's u and v axes point, as +/-(1 + index into x, y, z) */
  const FACE_UV = [[2, 3], [-1, 3], [-1, -2], [-3, -2], [-3, 1], [2, 1]];
  /* S2's Hilbert curve tables */
  const IJ_TO_POS = [[0, 1, 3, 2], [0, 3, 1, 2], [2, 3, 1, 0], [2, 1, 3, 0]];
  const POS_TO_IJ = [[0, 1, 3, 2], [0, 2, 3, 1], [3, 2, 0, 1], [3, 1, 0, 2]];
  const POS_TO_ORIENTATION = [1, 0, 0, 3];
  const marker = level => 1n << BigInt(2 * (MAX_LEVEL - level));
  const bit = (v, k) => Math.floor(v / 2 ** k) % 2;

  function makeId(face, i, j, level) {
    let id = BigInt(face), orientation = face & 1;
    for (let k = level - 1; k >= 0; k--) {
      const pos = IJ_TO_POS[orientation][(bit(i, k) << 1) | bit(j, k)];
      id = (id << 2n) | BigInt(pos);
      orientation ^= POS_TO_ORIENTATION[pos];
    }
    return ((id << 1n) | 1n) << BigInt(2 * (MAX_LEVEL - level));
  }
  function splitId(id, level) {
    const face = Number(id >> 61n);
    let orientation = face & 1, i = 0, j = 0;
    for (let k = 0; k < level; k++) {
      const pos = Number((id >> BigInt(59 - 2 * k)) & 3n), ij = POS_TO_IJ[orientation][pos];
      i = i * 2 + (ij >> 1);
      j = j * 2 + (ij & 1);
      orientation ^= POS_TO_ORIENTATION[pos];
    }
    return { face, i, j };
  }

  const axisGet = (p, code) => code < 0 ? -p[-code - 1] : p[code - 1];
  function axisPut(p, code, v) { if (code < 0) p[-code - 1] = -v; else p[code - 1] = v; }

  function fromXyz(p, level) {
    const ax = Math.abs(p[0]), ay = Math.abs(p[1]), az = Math.abs(p[2]);
    const a = ax > ay ? (ax > az ? 0 : 2) : (ay > az ? 1 : 2);
    const face = a + (p[a] < 0 ? 3 : 0), ij = [0, 0];
    for (let k = 0; k < 2; k++) {
      const u = axisGet(p, FACE_UV[face][k]) / Math.abs(p[a]);
      const s = u >= 0 ? 0.5 * Math.sqrt(1.0 + 3.0 * u) : 1.0 - 0.5 * Math.sqrt(1.0 - 3.0 * u);
      const c = Math.floor(s * CELLS_MAX);
      ij[k] = c <= 0 ? 0 : c >= CELLS_MAX - 1 ? CELLS_MAX - 1 : c;
    }
    const scale = 2 ** (MAX_LEVEL - level);
    return makeId(face, Math.floor(ij[0] / scale), Math.floor(ij[1] / scale), level);
  }
  const stToUv = s => s >= 0.5 ? (4.0 * s * s - 1.0) / 3.0 : (1.0 - 4.0 * (1.0 - s) * (1.0 - s)) / 3.0;
  function cellPoint(id, level, fi, fj) {
    const { face, i, j } = splitId(id, level), n = 2 ** level, p = [0, 0, 0];
    p[face % 3] = face < 3 ? 1.0 : -1.0;
    axisPut(p, FACE_UV[face][0], stToUv((i + fi) / n));
    axisPut(p, FACE_UV[face][1], stToUv((j + fj) / n));
    return {
      lat: Math.atan2(p[2], Math.sqrt(p[0] * p[0] + p[1] * p[1])) * (180.0 / PI),
      lon: Math.atan2(p[1], p[0]) * (180.0 / PI),
    };
  }

  function level(id) {
    if (typeof id !== 'bigint' || id <= 0n || id > MASK64 || (id >> 61n) > 5n) return -1;
    let tz = 0;
    while (!((id >> BigInt(tz)) & 1n)) tz++;
    if ((tz & 1) || tz > 2 * MAX_LEVEL) return -1;
    return MAX_LEVEL - tz / 2;
  }

  function encode(lat, lon, lvl) {
    if (!(lat >= -90.0 && lat <= 90.0)) return { err: ERR.LAT_RANGE };
    if (!(lon >= -180.0 && lon <= 180.0)) return { err: ERR.LON_RANGE };
    if (!Number.isInteger(lvl) || lvl < 0 || lvl > MAX_LEVEL) return { err: ERR.LEVEL_RANGE };
    const la = lat * (PI / 180.0), lo = lon * (PI / 180.0);
    return { err: ERR.OK, id: fromXyz([Math.cos(lo) * Math.cos(la), Math.sin(lo) * Math.cos(la), Math.sin(la)], lvl) };
  }
  function center(id) {
    const l = level(id);
    return l < 0 ? { err: ERR.INVALID_ID } : { err: ERR.OK, point: cellPoint(id, l, 0.5, 0.5) };
  }
  function corners(id) {
    const l = level(id);
    if (l < 0) return { err: ERR.INVALID_ID };
    return { err: ERR.OK, points: [[0, 0], [1, 0], [1, 1], [0, 1]].map(([a, b]) => cellPoint(id, l, a, b)) };
  }
  /* Points along the cell's outline, `steps` per edge: edges are curves on the map */
  function outline(id, steps) {
    const l = level(id);
    if (l < 0) return { err: ERR.INVALID_ID };
    const pts = [];
    const edges = [[0, 0, 1, 0], [1, 0, 1, 1], [1, 1, 0, 1], [0, 1, 0, 0]];
    for (const [a, b, c, d] of edges)
      for (let k = 0; k < steps; k++) pts.push(cellPoint(id, l, a + (c - a) * k / steps, b + (d - b) * k / steps));
    return { err: ERR.OK, points: pts };
  }
  function parent(id, lvl) {
    const own = level(id);
    if (own < 0) return { err: ERR.INVALID_ID };
    if (!Number.isInteger(lvl) || lvl < 0 || lvl > own) return { err: ERR.LEVEL_RANGE };
    const m = marker(lvl);
    return { err: ERR.OK, id: (id & ~(2n * m - 1n) & MASK64) | m };
  }
  /* Cell (ni, nj) of a face, folded across an edge when outside: see grid_cell() */
  function gridCell(face, ni, nj, n, lvl) {
    if (ni >= 0 && ni < n && nj >= 0 && nj < n) return makeId(face, ni, nj, lvl);
    const c = [2 * ni + 1 - n, 2 * nj + 1 - n];
    const k = (c[0] < -n || c[0] > n) ? 0 : 1;
    const past = Math.abs(c[k]) - n, p = [0, 0, 0];
    p[face % 3] = face < 3 ? n - past : past - n;
    c[k] = c[k] < 0 ? -n : n;
    for (let t = 0; t < 2; t++) axisPut(p, FACE_UV[face][t], c[t]);
    const a = Math.abs(FACE_UV[face][k]) - 1, next = a + (p[a] < 0 ? 3 : 0);
    const u = axisGet(p, FACE_UV[next][0]), v = axisGet(p, FACE_UV[next][1]);
    return makeId(next, (u + n - 1) / 2, (v + n - 1) / 2, lvl);
  }
  function neighbors(id, offset) {
    const l = level(id);
    if (l < 0 || !Number.isInteger(offset) || offset < 0 || offset >= 2 ** l) return { err: ERR.INVALID_ID };
    const { face, i, j } = splitId(id, l), n = 2 ** l, ids = [];
    for (let nj = j - offset; nj <= j + offset; nj++)
      for (let ni = i - offset; ni <= i + offset; ni++) {
        if ((ni < 0 || ni >= n) && (nj < 0 || nj >= n)) continue;
        ids.push(gridCell(face, ni, nj, n, l));
      }
    return { err: ERR.OK, ids };
  }
  const cellSizeM = lvl => (lvl < 0 || lvl > MAX_LEVEL) ? 0 : EARTH_RADIUS_M * Math.sqrt(2.0 * PI / 3.0) * 2 ** -lvl;
  const formBits = lvl => 2 * lvl + 4;

  function toBytes(id) {
    const l = level(id);
    if (l < 0) return { err: ERR.INVALID_ID };
    const n = Math.floor((formBits(l) + 7) / 8), bytes = [];
    for (let k = 0; k < n; k++) bytes.push(Number((id >> BigInt(56 - 8 * k)) & 0xFFn));
    return { err: ERR.OK, bytes };
  }
  function fromBytes(bytes) {
    if (!Array.isArray(bytes) || bytes.length < 1 || bytes.length > 8) return { err: ERR.INVALID_ID };
    let v = 0n;
    bytes.forEach((b, k) => { v |= BigInt(b & 0xFF) << BigInt(56 - 8 * k); });
    const l = level(v);
    if (l < 0 || Math.floor((formBits(l) + 7) / 8) !== bytes.length) return { err: ERR.INVALID_ID };
    return { err: ERR.OK, id: v };
  }
  function toText(id) {
    const l = level(id);
    if (l < 0) return { err: ERR.INVALID_ID };
    const n = Math.floor((formBits(l) + 4) / 5);
    let s = '';
    for (let k = 0; k < n; k++) {
      const shift = 59 - 5 * k;
      const v = shift >= 0 ? id >> BigInt(shift) : id << BigInt(-shift);
      s += BASE32[Number(v & 31n)];
    }
    return { err: ERR.OK, text: s };
  }
  function fromText(text) {
    if (typeof text !== 'string' || text.length < 1 || text.length > 13) return { err: ERR.INVALID_ID };
    let v = 0n;
    for (let k = 0; k < text.length; k++) {
      const d = BASE32.indexOf(text[k].toUpperCase());
      if (d < 0 || text[k] === '') return { err: ERR.INVALID_ID };
      const shift = 59 - 5 * k;
      if (shift >= 0) v |= BigInt(d) << BigInt(shift);
      else {
        if (d & ((1 << -shift) - 1)) return { err: ERR.INVALID_ID };
        v |= BigInt(d >> -shift);
      }
    }
    const l = level(v);
    if (l < 0 || Math.floor((formBits(l) + 4) / 5) !== text.length) return { err: ERR.INVALID_ID };
    return { err: ERR.OK, id: v };
  }

  /* For display: S2's token (hex without trailing zeros) and the signed
     64-bit number that BigQuery and other INT64 columns show */
  const token = id => id === 0n ? 'X' : id.toString(16).padStart(16, '0').replace(/0+$/, '');
  const signed = id => BigInt.asIntN(64, id);

  root.SixCell = { MAX_LEVEL, ERR, encode, level, center, corners, outline, parent, neighbors,
    cellSizeM, toBytes, fromBytes, toText, fromText, token, signed, face: id => Number(id >> 61n) };
})(typeof window !== 'undefined' ? window : globalThis);
