//! Firmware update by radio: sends an application image to one node through the gateway, as
//! the web page does (`web/remote.js`) and the firmware expects (`lib/mesh/fwxfer.h`).
//!
//! The signed manifest (SET key 8: size and blake2b-224) and the signed install (SET key 9)
//! go out as ordinary commands. In between, this drives the gateway's console:
//! - `fwquery <id>`: the target answers `[fwx] <id> state=S have=H/T missing=a+n,b+m`;
//! - `fwsend <id> <chunk> <hex>`: one 192-byte chunk; the gateway prints `ok <chunk>`, or
//!   `busy` while it still sends the previous one.
//!
//! Plain logic with no I/O, so it can be tested: the gateway loop feeds it lines and the time,
//! and sends what `next_line` returns.

use crate::install::{self, Install};
use serde::Serialize;
use std::time::{Duration, Instant};

pub const CHUNK: usize = 192;
pub const MAX_IMAGE: usize = 393216;
pub const HASH_BYTES: usize = 28;
/// A query not answered within this is asked again, at most `QUERY_TRIES` times
const QUERY_WAIT: Duration = Duration::from_secs(12);
const QUERY_TRIES: u32 = 8;
/// While the node erases its slot, ask again this often
const ERASE_POLL: Duration = Duration::from_secs(3);
/// A node still idle this long after the manifest went out did not take it
const MANIFEST_WITHIN: Duration = Duration::from_secs(120);
/// A chunk not confirmed by the gateway within this is sent again
const CHUNK_WAIT: Duration = Duration::from_secs(3);
/// After `busy`, wait this long before sending the chunk again
const BUSY_WAIT: Duration = Duration::from_millis(60);
/// No chunk confirmed by the gateway for this long: give up
const SEND_WITHIN: Duration = Duration::from_secs(60);
/// Rounds in a row in which chunks went out but the node received none before giving up
const LOST_ROUNDS: u32 = 3;
/// Queries in a row that report chunks missing but none listed before giving up
const EMPTY_LIMIT: u32 = 5;

/// Checks an image is an application for the update loader's layout; the error says why not
pub fn check_image(img: &[u8]) -> Result<(), String> {
    if img.len() < 1024 || img.len() > MAX_IMAGE {
        return Err(format!("Not an application image ({} bytes)", img.len()));
    }
    let sp = u32::from_le_bytes(img[0..4].try_into().unwrap());
    let pc = u32::from_le_bytes(img[4..8].try_into().unwrap());
    if sp >> 24 != 0x20 || !(0x29000..0x89000).contains(&pc) {
        return Err("Not an image for the update loader layout (an nRF52 .app.bin)".into());
    }
    Ok(())
}

/// blake2b-224 of the image, as the node checks it (monocypher `crypto_blake2b`, 28 bytes)
pub fn image_hash(img: &[u8]) -> [u8; HASH_BYTES] {
    use blake2::digest::{Update, VariableOutput};
    let mut out = [0u8; HASH_BYTES];
    let mut h = blake2::Blake2bVar::new(HASH_BYTES).expect("28 is a valid length");
    h.update(img);
    h.finalize_variable(&mut out).expect("the buffer is 28 bytes");
    out
}

/// The value of the signed manifest: u32 size | blake2b-224
pub fn manifest_value(size: usize, hash: &[u8; HASH_BYTES]) -> [u8; 32] {
    let mut v = [0u8; 32];
    v[..4].copy_from_slice(&(size as u32).to_le_bytes());
    v[4..].copy_from_slice(hash);
    v
}

/// The value of the signed install: the hash of the staged image
pub fn install_value(hash: &[u8; HASH_BYTES]) -> [u8; 32] {
    let mut v = [0u8; 32];
    v[..HASH_BYTES].copy_from_slice(hash);
    v
}

/// One `[fwx]` answer
#[derive(Debug, PartialEq)]
pub struct Query {
    pub id: String,
    pub state: u8,
    pub have: u32,
    pub total: u32,
    pub missing: Vec<(u32, u32)>,
}

pub fn parse_query(line: &str) -> Option<Query> {
    let rest = line.trim().strip_prefix("[fwx] ")?;
    let mut it = rest.split_whitespace();
    let id = it.next()?.to_ascii_uppercase();
    if id.len() != 32 || !id.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None; // "[fwx] manifest accepted, …" and the like
    }
    let state = it.next()?.strip_prefix("state=")?.parse().ok()?;
    let (have, total) = it.next()?.strip_prefix("have=")?.split_once('/')?;
    let missing = it.next().and_then(|m| m.strip_prefix("missing=")).unwrap_or("");
    let missing = missing
        .split(',')
        .filter(|r| !r.is_empty())
        .map(|r| {
            let (a, n) = r.split_once('+')?;
            Some((a.parse().ok()?, n.parse().ok()?))
        })
        .collect::<Option<Vec<_>>>()?;
    Some(Query { id, state, have: have.parse().ok()?, total: total.parse().ok()?, missing })
}

/// What the screen shows
#[derive(Serialize, Clone, Debug, PartialEq)]
pub struct View {
    pub target: String,
    /// The image as chosen: "Pro Micro nRF52840 (0.20.0)" or a file name
    pub image: String,
    pub size: usize,
    pub hash: String,
    pub total: u32,
    pub have: u32,
    /// "starting", "erasing", "sending", "staged", "installing", "stopped", "failed"
    pub phase: String,
    pub text: String,
    pub started_ts: u64,
    /// Bytes a second over this run, once some chunks went out
    pub rate: Option<u32>,
    pub eta_s: Option<u64>,
    /// From the install command on: how far the node got
    pub install: Option<install::View>,
}

enum Step {
    /// Waiting before the next query (the node erases, or a pause before asking)
    Pause(Instant),
    /// A query is out
    Asked { at: Instant, tries: u32 },
    /// Chunks to send; `out` = the chunk sent and when, waiting for `ok`
    Send { queue: Vec<u32>, out: Option<(u32, Instant)>, retry_at: Option<Instant> },
    Done,
}

pub struct Transfer {
    pub view: View,
    img: Vec<u8>,
    pub hash: [u8; HASH_BYTES],
    step: Step,
    started: Instant,
    sent: u32,
    empty: u32,
    /// When the gateway last confirmed a chunk, or sending began
    confirmed: Instant,
    /// `sent` and the node's count at its last answer, and the rounds since that brought nothing
    round: Option<(u32, u32)>,
    lost: u32,
    /// The version in the image, when known
    version: Option<String>,
    install: Option<Install>,
}

impl Transfer {
    /// After the signed manifest has been handed to the gateway
    pub fn new(target: &str, image: String, version: Option<String>, img: Vec<u8>, hash: [u8; HASH_BYTES], now: Instant, ts: u64) -> Transfer {
        let total = img.len().div_ceil(CHUNK) as u32;
        Transfer {
            view: View {
                target: target.to_ascii_uppercase(),
                image,
                size: img.len(),
                hash: hex(&hash),
                total,
                have: 0,
                phase: "starting".into(),
                text: "Manifest sent; waiting for the node.".into(),
                started_ts: ts,
                rate: None,
                eta_s: None,
                install: None,
            },
            img,
            hash,
            // let the manifest go out and the node start erasing
            step: Step::Pause(now + ERASE_POLL),
            started: now,
            sent: 0,
            empty: 0,
            confirmed: now,
            round: None,
            lost: 0,
            version,
            install: None,
        }
    }

    /// Still sending or asking: the gateway keeps its own questions off the air meanwhile
    pub fn active(&self) -> bool {
        !matches!(self.step, Step::Done)
    }

    pub fn stop(&mut self) {
        if self.active() {
            self.step = Step::Done;
            self.set("stopped", "Stopped. Send again to continue where it left off: only the missing part is sent.");
        }
    }

    /// The gateway is gone: `why` is the connection error, None when it was stopped here
    pub fn gateway_gone(&mut self, why: Option<&str>) {
        if !self.active() {
            return;
        }
        match why {
            Some(e) => self.fail(&format!(
                "The gateway connection was lost: {e}. Connect it and send again: only the missing part is sent."
            )),
            None => self.stop(),
        }
    }

    /// The install command is about to go out; `before` is the firmware the node runs now
    pub fn installing(&mut self, before: Option<String>, ts: u64) {
        self.install = Some(Install::new(&self.view.target, self.version.clone(), before, ts));
        self.set("installing", "The node holds the whole image.");
        self.watched();
    }

    /// Feed the install watch, if one runs; true when the view changed
    pub fn watch(&mut self, f: impl FnOnce(&mut Install)) -> bool {
        let Some(i) = self.install.as_mut().filter(|i| !i.view.over) else { return false };
        f(i);
        self.watched()
    }

    fn watched(&mut self) -> bool {
        let Some(i) = self.install.as_ref() else { return false };
        if self.view.install.as_ref() == Some(&i.view) {
            return false;
        }
        self.view.install = Some(i.view.clone());
        if i.again {
            self.set("staged", "The node still holds the whole image. Ready to install.");
        }
        true
    }

    /// Sending, or installing without a sign of the new firmware yet
    pub fn busy(&self) -> bool {
        self.active() || self.install.as_ref().is_some_and(|i| i.busy())
    }

    fn set(&mut self, phase: &str, text: &str) {
        self.view.phase = phase.into();
        self.view.text = text.into();
    }

    fn fail(&mut self, text: &str) {
        self.step = Step::Done;
        self.view.rate = None;
        self.view.eta_s = None;
        self.set("failed", text);
    }

    /// A console line from the gateway; true when the view changed
    pub fn line(&mut self, line: &str, now: Instant) -> bool {
        let line = line.trim();
        if let Some(q) = parse_query(line) {
            if q.id != self.view.target || !matches!(self.step, Step::Asked { .. }) {
                return false;
            }
            self.answer(q, now);
            return true;
        }
        if let Step::Send { out, retry_at, .. } = &mut self.step {
            let Some((idx, _)) = *out else { return false };
            if line == "busy" {
                *out = None;
                *retry_at = Some(now + BUSY_WAIT);
                // put it back at the front
                if let Step::Send { queue, .. } = &mut self.step {
                    queue.insert(0, idx);
                }
                return false;
            }
            if line.strip_prefix("ok ").and_then(|n| n.parse::<u32>().ok()) == Some(idx) {
                *out = None;
                self.confirmed = now;
                self.sent += 1;
                self.view.have = (self.view.have + 1).min(self.view.total);
                let el = now.duration_since(self.started).as_secs_f64().max(1.0);
                let rate = self.sent as f64 * CHUNK as f64 / el;
                self.view.rate = Some(rate as u32);
                let left = self.view.total.saturating_sub(self.view.have) as f64 * CHUNK as f64;
                self.view.eta_s = Some((left / rate.max(1.0)) as u64);
                self.view.text = format!("{} of {} chunks", self.view.have, self.view.total);
                return true;
            }
        }
        false
    }

    fn answer(&mut self, q: Query, now: Instant) {
        match q.state {
            3 => {
                self.step = Step::Done;
                self.view.have = self.view.total;
                self.view.eta_s = None;
                let s = now.duration_since(self.started).as_secs();
                let t = format!("Complete, and the node checked it against the signed hash ({} min). Ready to install.", s.div_ceil(60));
                self.set("staged", &t);
            }
            4 => self.fail("The node has a complete image with the wrong hash. Send again to start over."),
            0 if now.duration_since(self.started) > MANIFEST_WITHIN => {
                self.fail("The node did not take the manifest. Does it hold this controller key, and is it an nRF52 build with the update loader?")
            }
            0 | 1 => {
                self.set("erasing", "The node is making room for the image…");
                self.step = Step::Pause(now + ERASE_POLL);
            }
            _ if q.total != self.view.total => self.fail("The node is receiving a different image. Send again to start over."),
            _ => {
                if let Some((sent, have)) = self.round {
                    if self.sent > sent {
                        self.lost = if q.have > have { 0 } else { self.lost + 1 };
                    }
                }
                self.round = Some((self.sent, q.have));
                if self.lost >= LOST_ROUNDS {
                    return self.fail("The gateway sends, but the node receives nothing usable. If the gateway is connected over Bluetooth, use USB or update its firmware.");
                }
                self.view.have = q.have;
                let queue: Vec<u32> = q.missing.iter().flat_map(|&(a, n)| a..a + n).filter(|&i| i < self.view.total).collect();
                if queue.is_empty() {
                    self.empty += 1;
                    if self.empty >= EMPTY_LIMIT {
                        return self.fail("The node reports chunks missing but does not say which. Send again.");
                    }
                    self.step = Step::Pause(now + ERASE_POLL);
                    return;
                }
                self.empty = 0;
                self.set("sending", &format!("{} of {} chunks", q.have, q.total));
                self.confirmed = now;
                self.step = Step::Send { queue, out: None, retry_at: None };
            }
        }
    }

    /// The next console line to send, if one is due now
    pub fn next_line(&mut self, now: Instant) -> Option<String> {
        let target = self.view.target.clone();
        if matches!(self.step, Step::Send { .. }) && now.duration_since(self.confirmed) > SEND_WITHIN {
            self.fail("The gateway did not confirm sending for a minute. Unplug it, plug it in, and send again: only the missing part is sent.");
            return None;
        }
        match &mut self.step {
            Step::Done => None,
            Step::Pause(until) => {
                if now < *until {
                    return None;
                }
                self.step = Step::Asked { at: now, tries: 1 };
                Some(format!("fwquery {target}"))
            }
            Step::Asked { at, tries } => {
                if now.duration_since(*at) < QUERY_WAIT {
                    return None;
                }
                if *tries >= QUERY_TRIES {
                    self.fail("The node does not answer. Does it hold this controller key, and is it an nRF52 build with the update loader?");
                    return None;
                }
                *at = now;
                *tries += 1;
                Some(format!("fwquery {target}"))
            }
            Step::Send { queue, out, retry_at } => {
                if let Some((idx, at)) = *out {
                    if now.duration_since(at) < CHUNK_WAIT {
                        return None;
                    }
                    *out = Some((idx, now)); // the gateway did not confirm it: send it again
                    // the empty line ends whatever is left of a line that arrived cut
                    return Some(format!("\n{}", self.chunk_line(idx)));
                }
                if retry_at.is_some_and(|t| now < t) {
                    return None;
                }
                *retry_at = None;
                if queue.is_empty() {
                    // all asked for are out: ask what is still missing
                    self.step = Step::Asked { at: now, tries: 1 };
                    return Some(format!("fwquery {target}"));
                }
                let idx = queue.remove(0);
                *out = Some((idx, now));
                Some(self.chunk_line(idx))
            }
        }
    }

    fn chunk_line(&self, idx: u32) -> String {
        let a = idx as usize * CHUNK;
        let b = (a + CHUNK).min(self.img.len());
        format!("fwsend {} {} {}", self.view.target, idx, hex(&self.img[a..b]))
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const ID: &str = "182EE6980123456789ABCDEF01234567";

    fn image(n: usize) -> Vec<u8> {
        let mut v: Vec<u8> = (0..n).map(|i| i as u8).collect();
        v[0..4].copy_from_slice(&0x2003_fff0u32.to_le_bytes());
        v[4..8].copy_from_slice(&0x0002_9101u32.to_le_bytes());
        v
    }

    #[test]
    fn checks_images() {
        assert!(check_image(&image(4000)).is_ok());
        assert!(check_image(&image(500)).is_err());
        let mut bad = image(4000);
        bad[4..8].copy_from_slice(&0x0001_0000u32.to_le_bytes());
        assert!(check_image(&bad).is_err());
    }

    #[test]
    fn parses_answers() {
        let q = parse_query("[fwx] 182ee6980123456789abcdef01234567 state=2 have=3/10 missing=3+2,7+3\r\n").unwrap();
        assert_eq!(q, Query { id: ID.into(), state: 2, have: 3, total: 10, missing: vec![(3, 2), (7, 3)] });
        let q = parse_query(&format!("[fwx] {ID} state=3 have=10/10 missing=")).unwrap();
        assert!(q.missing.is_empty());
        assert!(parse_query("[fwx] manifest accepted, erasing the slot").is_none());
        assert!(parse_query("[fwx] image complete, hash ok: staged").is_none());
    }

    #[test]
    fn hash_is_blake2b_224() {
        assert_eq!(hex(&image_hash(b"abc")), "9bd237b02a29e43bdd6738afa5b53ff0eee178d6210b618e4511aec8");
    }

    #[test]
    fn values() {
        let h = [7u8; HASH_BYTES];
        let m = manifest_value(1000, &h);
        assert_eq!(&m[..4], &1000u32.to_le_bytes());
        assert_eq!(&m[4..], &h);
        assert_eq!(&install_value(&h)[..HASH_BYTES], &h);
    }

    #[test]
    fn a_whole_transfer() {
        let t0 = Instant::now();
        let img = image(CHUNK * 3 + 10); // 4 chunks
        let mut x = Transfer::new(ID, "test".into(), None, img.clone(), [1; HASH_BYTES], t0, 0);
        assert_eq!(x.view.total, 4);
        assert_eq!(x.next_line(t0), None);
        let t = t0 + Duration::from_secs(3);
        assert_eq!(x.next_line(t).unwrap(), format!("fwquery {ID}"));
        // still erasing
        assert!(x.line(&format!("[fwx] {ID} state=1 have=0/4 missing="), t));
        assert_eq!(x.view.phase, "erasing");
        assert_eq!(x.next_line(t + Duration::from_secs(1)), None);
        let t = t + Duration::from_secs(3);
        assert!(x.next_line(t).is_some());
        assert!(x.line(&format!("[fwx] {ID} state=2 have=1/4 missing=1+3"), t));
        assert_eq!(x.view.phase, "sending");
        // chunk 1, with the gateway busy once
        let l = x.next_line(t).unwrap();
        assert!(l.starts_with(&format!("fwsend {ID} 1 ")));
        assert_eq!(l.split(' ').nth(3).unwrap().len(), CHUNK * 2);
        assert_eq!(x.next_line(t), None);
        x.line("busy", t);
        assert_eq!(x.next_line(t), None);
        let t = t + Duration::from_millis(100);
        assert!(x.next_line(t).unwrap().starts_with(&format!("fwsend {ID} 1 ")));
        assert!(x.line("ok 1", t));
        assert!(x.next_line(t).unwrap().starts_with(&format!("fwsend {ID} 2 ")));
        // not confirmed: sent again after a while
        assert_eq!(x.next_line(t + Duration::from_secs(1)), None);
        let t = t + Duration::from_secs(4);
        assert!(x.next_line(t).unwrap().starts_with(&format!("\nfwsend {ID} 2 ")));
        assert!(x.line("ok 2", t));
        // the last chunk is short
        let l = x.next_line(t).unwrap();
        assert_eq!(l.split(' ').nth(3).unwrap().len(), 10 * 2);
        assert!(x.line("ok 3", t));
        assert_eq!(x.view.have, 4);
        // then it asks again, and the node says staged
        assert_eq!(x.next_line(t).unwrap(), format!("fwquery {ID}"));
        assert!(x.line(&format!("[fwx] {ID} state=3 have=4/4 missing="), t));
        assert_eq!(x.view.phase, "staged");
        assert!(!x.active());
        assert_eq!(x.next_line(t), None);
    }

    #[test]
    fn gives_up_when_nobody_answers() {
        let t0 = Instant::now();
        let mut x = Transfer::new(ID, "test".into(), None, image(2000), [1; HASH_BYTES], t0, 0);
        let mut t = t0 + Duration::from_secs(3);
        let mut asked = 0;
        for _ in 0..20 {
            if x.next_line(t).is_some() {
                asked += 1;
            }
            t += QUERY_WAIT;
        }
        assert_eq!(asked, QUERY_TRIES);
        assert_eq!(x.view.phase, "failed");
    }

    #[test]
    fn other_nodes_and_wrong_images() {
        let t0 = Instant::now();
        let mut x = Transfer::new(ID, "test".into(), None, image(2000), [1; HASH_BYTES], t0, 0);
        let t = t0 + Duration::from_secs(3);
        x.next_line(t);
        assert!(!x.line("[fwx] 00000000000000000000000000000001 state=3 have=1/1 missing=", t));
        assert!(x.line(&format!("[fwx] {ID} state=2 have=0/99 missing=0+99"), t));
        assert_eq!(x.view.phase, "failed");
    }

    /// Up to the first chunk line, with the node having received nothing
    fn sending(t0: Instant) -> (Transfer, Instant) {
        let mut x = Transfer::new(ID, "test".into(), None, image(2000), [1; HASH_BYTES], t0, 0);
        let t = t0 + Duration::from_secs(3);
        assert!(x.next_line(t).unwrap().starts_with("fwquery"));
        assert!(x.line(&format!("[fwx] {ID} state=2 have=0/11 missing=0+2"), t));
        (x, t)
    }

    #[test]
    fn a_silent_or_busy_gateway_ends_it() {
        for answer in [None, Some("busy")] {
            let (mut x, mut t) = sending(Instant::now());
            for _ in 0..70 {
                x.next_line(t);
                if let Some(a) = answer {
                    x.line(a, t);
                }
                t += Duration::from_secs(1);
            }
            assert_eq!(x.view.phase, "failed", "{answer:?}");
            assert!(x.view.text.contains("did not confirm"));
        }
    }

    #[test]
    fn a_repeat_starts_on_a_fresh_line() {
        let (mut x, t) = sending(Instant::now());
        let first = x.next_line(t).unwrap();
        assert_eq!(x.next_line(t + CHUNK_WAIT), Some(format!("\n{first}")));
    }

    #[test]
    fn chunks_that_never_arrive_end_it() {
        let (mut x, mut t) = sending(Instant::now());
        for _ in 0..LOST_ROUNDS {
            assert_eq!(x.view.phase, "sending");
            for i in 0..2 {
                assert!(x.next_line(t).unwrap().starts_with("fwsend"));
                assert!(x.line(&format!("ok {i}"), t));
            }
            assert!(x.next_line(t).unwrap().starts_with("fwquery"));
            t += Duration::from_secs(1);
            x.line(&format!("[fwx] {ID} state=2 have=0/11 missing=0+2"), t);
        }
        assert_eq!(x.view.phase, "failed");
        assert!(x.view.text.contains("receives nothing"));
    }

    #[test]
    fn ends_with_its_gateway() {
        let t0 = Instant::now();
        let new = || Transfer::new(ID, "test".into(), None, image(2000), [1; HASH_BYTES], t0, 0);
        let mut x = new();
        x.gateway_gone(Some("unplugged"));
        assert_eq!(x.view.phase, "failed");
        assert!(x.view.text.contains("unplugged"));
        x.gateway_gone(None); // already ended: the reason stays
        assert_eq!(x.view.phase, "failed");
        let mut y = new();
        y.gateway_gone(None);
        assert_eq!(y.view.phase, "stopped");
    }

    #[test]
    fn stops() {
        let t0 = Instant::now();
        let mut x = Transfer::new(ID, "test".into(), None, image(2000), [1; HASH_BYTES], t0, 0);
        x.stop();
        assert_eq!(x.view.phase, "stopped");
        assert_eq!(x.next_line(t0 + Duration::from_secs(10)), None);
    }
}
