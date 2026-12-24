// What the native side offers, read from the Rust source: the commands with their arguments and
// the fields of the structs it sends. The tests hold the page and the fake backend to it.
import fs from 'node:fs'; import path from 'node:path';
import { fileURLToPath } from 'node:url';
const SRC = path.join(path.dirname(path.dirname(fileURLToPath(import.meta.url))), 'app', 'src-tauri', 'src');
const read = f => fs.readFileSync(path.join(SRC, f), 'utf8');

/// command -> { argument: required }
export function commands() {
  const lib = read('lib.rs'), out = {};
  const listed = lib.match(/generate_handler!\[([\s\S]*?)\]/)[1].split(',').map(s => s.trim()).filter(Boolean);
  for (const m of lib.matchAll(/#\[tauri::command\]\s*(?:async )?fn (\w+)\(([\s\S]*?)\)\s*(?:->|\{)/g)) {
    if (!listed.includes(m[1])) continue;
    out[m[1]] = {};
    for (const a of m[2].split(/,\s*(?=\w+:)/).map(s => s.trim().replace(/,$/, '')).filter(Boolean)) {
      const [, name, type] = a.match(/^(\w+):\s*([\s\S]+)$/);
      if (/AppHandle|State</.test(type)) continue;
      out[m[1]][name] = !type.startsWith('Option<');
    }
  }
  const missing = listed.filter(c => !out[c]); if (missing.length) throw new Error('commands not found in lib.rs: ' + missing);
  return out;
}
export function fields(file, struct) {
  const m = read(file).match(new RegExp(`pub struct ${struct} \\{([\\s\\S]*?)\\n\\}`));
  if (!m) throw new Error(`no struct ${struct} in ${file}`);
  return [...m[1].matchAll(/^\s*pub (\w+):/gm)].map(x => x[1]);
}
