//! OpenStreetMap tiles through a local cache, so maps you've looked at work offline.
//!
//! The page asks for tiles://localhost/<z>/<x>/<y>.png (http://tiles.localhost/... on Windows).
//! A cached tile is served from the app's cache folder; a missing one is fetched from
//! tile.openstreetmap.org (only when the street map is on, which the page controls) and kept for
//! 30 days, as OpenStreetMap's tile policy asks. Nothing is downloaded in bulk.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, SystemTime};
use tauri::http::{Request, Response, StatusCode};

/// When true, only cached tiles are served
pub static OFFLINE: AtomicBool = AtomicBool::new(false);
const MAX_AGE: Duration = Duration::from_secs(30 * 24 * 3600);
const USER_AGENT: &str = concat!("RLM-desktop/", env!("CARGO_PKG_VERSION"), " (desktop app; tile cache)");

fn parse(path: &str) -> Option<(u32, u32, u32)> {
    let p = path.trim_start_matches('/').strip_suffix(".png")?;
    let mut it = p.split('/');
    let z: u32 = it.next()?.parse().ok()?;
    let x: u32 = it.next()?.parse().ok()?;
    let y: u32 = it.next()?.parse().ok()?;
    if it.next().is_some() || z > 19 || x >= 1 << z || y >= 1 << z {
        return None;
    }
    Some((z, x, y))
}

fn reply(status: StatusCode, body: Vec<u8>) -> Response<Vec<u8>> {
    Response::builder()
        .status(status)
        .header("Content-Type", if status == StatusCode::OK { "image/png" } else { "text/plain" })
        .header("Access-Control-Allow-Origin", "*")
        .header("Cache-Control", "max-age=86400")
        .body(body)
        .unwrap()
}

fn fresh(path: &Path) -> bool {
    std::fs::metadata(path)
        .and_then(|m| m.modified())
        .map(|t| SystemTime::now().duration_since(t).unwrap_or_default() < MAX_AGE)
        .unwrap_or(false)
}

pub fn serve(cache: PathBuf, request: Request<Vec<u8>>) -> Response<Vec<u8>> {
    let Some((z, x, y)) = parse(request.uri().path()) else {
        return reply(StatusCode::BAD_REQUEST, b"bad tile".to_vec());
    };
    let file = cache.join(z.to_string()).join(x.to_string()).join(format!("{y}.png"));
    let offline = OFFLINE.load(Ordering::Relaxed);
    if fresh(&file) || (offline && file.exists()) {
        if let Ok(bytes) = std::fs::read(&file) {
            return reply(StatusCode::OK, bytes);
        }
    }
    if offline {
        return reply(StatusCode::NOT_FOUND, b"not cached".to_vec());
    }
    let url = format!("https://tile.openstreetmap.org/{z}/{x}/{y}.png");
    let fetched = ureq::get(&url)
        .header("User-Agent", USER_AGENT)
        .call()
        .and_then(|mut r| r.body_mut().with_config().limit(2 * 1024 * 1024).read_to_vec());
    match fetched {
        Ok(bytes) => {
            if let Some(dir) = file.parent() {
                let _ = std::fs::create_dir_all(dir);
                let tmp = file.with_extension("part");
                if std::fs::write(&tmp, &bytes).is_ok() {
                    let _ = std::fs::rename(&tmp, &file);
                }
            }
            reply(StatusCode::OK, bytes)
        }
        // Network down: an old copy is better than nothing
        Err(_) => match std::fs::read(&file) {
            Ok(bytes) => reply(StatusCode::OK, bytes),
            Err(_) => reply(StatusCode::BAD_GATEWAY, b"offline".to_vec()),
        },
    }
}

/// Number of cached tiles and their size in bytes
pub fn stats(cache: &Path) -> (u64, u64) {
    fn walk(p: &Path, acc: &mut (u64, u64)) {
        if let Ok(rd) = std::fs::read_dir(p) {
            for e in rd.flatten() {
                let path = e.path();
                if path.is_dir() {
                    walk(&path, acc);
                } else if let Ok(m) = e.metadata() {
                    acc.0 += 1;
                    acc.1 += m.len();
                }
            }
        }
    }
    let mut acc = (0, 0);
    walk(cache, &mut acc);
    acc
}

#[cfg(test)]
mod tests {
    use super::parse;

    #[test]
    fn paths() {
        assert_eq!(parse("/12/1100/1500.png"), Some((12, 1100, 1500)));
        assert_eq!(parse("12/0/0.png"), Some((12, 0, 0)));
        assert_eq!(parse("/2/4/0.png"), None);
        assert_eq!(parse("/20/0/0.png"), None);
        assert_eq!(parse("/../../etc/passwd"), None);
        assert_eq!(parse("/1/0/0.png/x"), None);
    }

    /// Fetches one real tile, then serves it from the cache offline. Run with --ignored.
    #[test]
    #[ignore]
    fn fetch_and_cache() {
        use super::*;
        let dir = std::env::temp_dir().join(format!("aln-tiles-{}", std::process::id()));
        let req = || Request::builder().uri("tiles://localhost/2/1/1.png").body(Vec::new()).unwrap();
        let r = serve(dir.clone(), req());
        assert_eq!(r.status(), StatusCode::OK);
        assert_eq!(&r.body()[1..4], b"PNG");
        OFFLINE.store(true, Ordering::Relaxed);
        assert_eq!(serve(dir.clone(), req()).status(), StatusCode::OK);
        let missing = Request::builder().uri("tiles://localhost/3/1/1.png").body(Vec::new()).unwrap();
        assert_eq!(serve(dir.clone(), missing).status(), StatusCode::NOT_FOUND);
        assert_eq!(stats(&dir).0, 1);
        std::fs::remove_dir_all(&dir).ok();
    }
}
