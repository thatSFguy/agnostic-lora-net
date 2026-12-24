//! The gateway: one node held open over USB or Bluetooth, through which the app sees the mesh
//! and, with the controller key, changes settings on nodes.
//!
//! What it sends on its own (none of it changes anything):
//! - `info` and `rf` every minute: the gateway's own state and its routes;
//! - `anndump` and `battdump` every 10 minutes: the node identities the gateway verified from
//!   their signed announces, and the battery each node last broadcast (every ~6 h);
//! - `status <id>`: asks one node over the air for its status reply. Airtime: a small query
//!   flooded through the mesh and a reply of up to ~160 bytes routed back. One question at a
//!   time, at least `GAP` apart, each node at most every `EVERY`. Nodes answer at most once per
//!   30 s whoever asks (firmware rule).
//!
//! Signed commands go out only when the operator sends one (`send_command`), with one exception:
//! transmit power set from here is runtime-only on the node, which returns to its saved power when
//! it has heard no command for 6 h. While the app runs it repeats such a power every `POWER_KEEP`.

use serde::Serialize;
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use crate::console::{self, Ack, BattReport, Event, Local, NodeInfo, RemoteStatus, Stream};
use crate::db;
use crate::fwup;
use crate::serial::Conn;

/// Each node is asked for its status at most this often
pub const EVERY: Duration = Duration::from_secs(300);
/// Between two questions, whoever they go to
pub const GAP: Duration = Duration::from_secs(20);
/// A question not answered within this counts as missed
pub const ANSWER_WITHIN: Duration = Duration::from_secs(30);
/// A command not acknowledged within this is reported as unacknowledged
pub const ACK_WITHIN: u64 = 60;
/// How long a lowered power stays provisional on the node
pub const PROVISIONAL_S: u64 = 60;
/// Repeat a power set from here this often, inside the node's 6 h fallback
pub const POWER_KEEP: u64 = 5 * 3600;
const INFO_EVERY: Duration = Duration::from_secs(60);
const DUMP_EVERY: Duration = Duration::from_secs(600);
/// Boards with a USB serial chip resume RNode mode 30 s after the host last sent anything
const KEEPALIVE: Duration = Duration::from_secs(10);

pub fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

/// A signed command waiting for the node's acknowledgement
#[derive(Serialize, Clone, Debug)]
pub struct Pending {
    /// For people: "Name", "Transmit power", …
    pub what: String,
    /// The value as shown: "SolarRidge", "10 dBm", …
    pub value: String,
    pub cmd: u8,
    pub counter: u32,
    pub sent_ts: u64,
    /// The gateway confirmed it flooded the command
    pub flooded: bool,
    /// For POWER and CONFIRM: the dBm sent
    pub dbm: Option<i32>,
    /// Sent by the app to keep a power, not by the operator
    pub keep: bool,
    pub db_row: i64,
}

#[derive(Serialize, Clone, Debug)]
pub struct Outcome {
    pub what: String,
    pub value: String,
    /// "applied", "provisional", "refused", "no answer"
    pub result: String,
    pub note: Option<String>,
    pub ts: u64,
    /// For a provisional power: until when it can be confirmed, and the dBm to confirm
    pub confirm_until: Option<u64>,
    pub dbm: Option<i32>,
}

#[derive(Serialize, Clone, Default, Debug)]
pub struct NodeView {
    pub id: String,
    /// Newest status reply (or, for the gateway, its own `info`)
    pub status: Option<RemoteStatus>,
    /// When that status was heard, unix seconds
    pub status_ts: Option<u64>,
    /// Newest battery broadcast, and when the gateway got it (its own age is inside)
    pub batt: Option<BattReport>,
    pub batt_ts: Option<u64>,
    /// Status questions asked and answered since the gateway started
    pub asked: u32,
    pub answered: u32,
    /// Answers missed in a row
    pub missed_in_row: u32,
    pub last_asked: Option<u64>,
    /// Radio hops from the gateway, from its routing table
    pub hops: Option<u32>,
    pub is_gateway: bool,
    /// Public key from the node's signed announce, and whether the gateway verified it
    pub pub_hex: Option<String>,
    pub verified: bool,
    /// "allowed", "allowed_id" (approved by id; the gateway cannot verify it), "pending",
    /// "unverified"; "" when no controller key is loaded
    pub acl: String,
    pub pending: Option<Pending>,
    pub last: Option<Outcome>,
    /// Power set from here (kept alive while the app runs) and when it was last sent
    pub power_kept: Option<i32>,
    pub power_sent_ts: Option<u64>,
}

#[derive(Serialize, Clone, Default, Debug)]
pub struct Snapshot {
    pub running: bool,
    pub via: Option<String>,
    pub gateway: Option<String>,
    pub error: Option<String>,
    pub nodes: BTreeMap<String, NodeView>,
    /// The node a status question is out to
    pub asking: Option<String>,
    pub now: u64,
    /// Public half of the loaded controller key, if any
    pub key_pub: Option<String>,
    /// A firmware update by radio, while one runs or has just ended
    pub fw: Option<fwup::View>,
}

enum Out {
    Ask(String),
    Line(String),
}

/// Labels a node "allowed" / "pending" / "unverified" (or "" with no key); set by the app
pub type Acl = Arc<dyn Fn(&NodeView) -> String + Send + Sync>;
/// Signs a POWER command to keep a node's power: (console line, pending), or None without a key
pub type Keeper = Arc<dyn Fn(&str, i32) -> Option<(String, Pending)> + Send + Sync>;

pub struct Gateway {
    stop: Arc<AtomicBool>,
    pub state: Arc<Mutex<Snapshot>>,
    out: Sender<Out>,
    acl: Acl,
    key_pub: Arc<Mutex<Option<String>>>,
    fw: Fw,
}

/// The firmware transfer, shared by the app and the gateway's loop
pub type Fw = Arc<Mutex<Option<fwup::Transfer>>>;

impl Gateway {
    /// Start sending an image; its signed manifest goes out first, as an ordinary command
    pub fn fw_begin(&self, t: fwup::Transfer, manifest: String, pending: Pending) -> Result<(), String> {
        if self.fw.lock().unwrap().as_ref().is_some_and(|x| x.active()) {
            return Err("An update is already running".into());
        }
        let id = t.view.target.clone();
        self.send_command(&id, manifest, pending)?;
        self.state.lock().unwrap().fw = Some(t.view.clone());
        *self.fw.lock().unwrap() = Some(t);
        Ok(())
    }
    pub fn fw_stop(&self) {
        if let Some(t) = self.fw.lock().unwrap().as_mut() {
            t.stop();
            self.state.lock().unwrap().fw = Some(t.view.clone());
        }
    }
    /// The target and hash of an image the node holds complete and checked
    pub fn fw_staged(&self) -> Option<(String, [u8; fwup::HASH_BYTES])> {
        let fw = self.fw.lock().unwrap();
        let t = fw.as_ref()?;
        (t.view.phase == "staged").then(|| (t.view.target.clone(), t.hash))
    }
    pub fn fw_installing(&self) {
        if let Some(t) = self.fw.lock().unwrap().as_mut() {
            t.installing();
            self.state.lock().unwrap().fw = Some(t.view.clone());
        }
    }
    pub fn stop(&self) {
        self.stop.store(true, Ordering::SeqCst);
    }
    /// Ask this node next, still within the airtime budget
    pub fn ask_now(&self, id: &str) {
        let _ = self.out.send(Out::Ask(id.to_ascii_uppercase()));
    }
    pub fn snapshot(&self) -> Snapshot {
        decorate(self.state.lock().unwrap().clone(), &self.acl, &self.key_pub)
    }
    /// Hand a signed command to the gateway node. `pending` describes it for the acknowledgement.
    pub fn send_command(&self, id: &str, line: String, pending: Pending) -> Result<(), String> {
        {
            let mut st = self.state.lock().unwrap();
            if !st.running {
                return Err("The gateway is not connected".into());
            }
            let v = st.nodes.entry(id.to_string()).or_insert_with(|| NodeView { id: id.to_string(), ..Default::default() });
            if v.pending.is_some() {
                return Err("Wait for the node to answer the last command".into());
            }
            v.pending = Some(pending);
        }
        self.out.send(Out::Line(line)).map_err(|_| "The gateway stopped".to_string())
    }
    /// Whether a node may receive a command now, and why not
    pub fn check(&self, id: &str) -> Result<NodeView, String> {
        let s = self.snapshot();
        if !s.running {
            return Err("The gateway is not connected".into());
        }
        let v = s.nodes.get(id).cloned().ok_or("The gateway does not know this node")?;
        if v.pending.is_some() {
            return Err("Wait for the node to answer the last command".into());
        }
        if v.acl != "allowed" && v.acl != "allowed_id" {
            return Err(match v.acl.as_str() {
                "pending" => "Approve this node first".into(),
                "unverified" => "The gateway has not verified this node's identity: approve it by its id first".into(),
                _ => "Load the controller key first".into(),
            });
        }
        Ok(v)
    }
}

impl Drop for Gateway {
    fn drop(&mut self) {
        self.stop();
    }
}

fn decorate(mut s: Snapshot, acl: &Acl, key_pub: &Arc<Mutex<Option<String>>>) -> Snapshot {
    s.now = now();
    s.key_pub = key_pub.lock().unwrap().clone();
    for v in s.nodes.values_mut() {
        v.acl = acl(v);
    }
    s
}

/// What the app last knew, from the history: shown until fresh answers arrive.
pub fn from_history(conn: &rusqlite::Connection) -> BTreeMap<String, NodeView> {
    let mut m = BTreeMap::new();
    for (ts, _via, s) in db::latest(conn).unwrap_or_default() {
        m.insert(s.id.clone(), NodeView { id: s.id.clone(), status_ts: Some(ts), status: Some(s), ..Default::default() });
    }
    m
}

fn local_status(n: &NodeInfo) -> RemoteStatus {
    RemoteStatus {
        id: n.id.clone(),
        fw: n.fw.clone(),
        up_min: None,
        sf: n.rf.as_ref().map(|r| r.sf),
        power_dbm: n.rf.as_ref().map(|r| r.power_dbm),
        batt_mv: n.batt_mv,
        batt_pct: n.batt_pct,
        role: n.role.clone(),
        ble: None,
        name: n.name.clone(),
        cell: n.cell.clone(),
        // `info` gives the cut-off and sleep, not the beacon interval
        settings: (n.lowbatt.is_some() || n.sleep.is_some())
            .then(|| console::Settings { lowbatt: n.lowbatt, beacon_s: None, sleep: n.sleep }),
        board: n.board.clone(),
        nbrs: n.nbrs.clone(),
    }
}

pub fn start(
    conn: Box<dyn Conn>,
    db: Arc<Mutex<rusqlite::Connection>>,
    known: BTreeMap<String, NodeView>,
    acl: Acl,
    key_pub: Arc<Mutex<Option<String>>>,
    keeper: Keeper,
    on_change: impl Fn(Snapshot) + Send + 'static,
) -> Gateway {
    let stop = Arc::new(AtomicBool::new(false));
    let state = Arc::new(Mutex::new(Snapshot { running: true, via: Some(conn.label()), nodes: known, ..Default::default() }));
    let (out_tx, out_rx) = channel();
    let fw: Fw = Arc::new(Mutex::new(None));
    let g = Gateway { stop: stop.clone(), state: state.clone(), out: out_tx, acl: acl.clone(), key_pub: key_pub.clone(), fw: fw.clone() };
    let notify = move |s: Snapshot| on_change(decorate(s, &acl, &key_pub));
    std::thread::spawn(move || {
        let mut logged = None;
        let r = run(conn, &db, &state, &stop, &out_rx, &keeper, &fw, &mut logged, &notify);
        // a transfer ends with its gateway; the node keeps what it has received
        let ended = fw.lock().unwrap().as_mut().map(|t| {
            t.gateway_gone(r.as_ref().err().map(String::as_str));
            t.view.clone()
        });
        if let Some(v) = &ended {
            log_transfer(&db, v, &mut logged);
        }
        let mut s = state.lock().unwrap();
        s.fw = ended;
        s.running = false;
        s.asking = None;
        if let Err(e) = r {
            s.error = Some(e);
        }
        notify(s.clone());
    });
    g
}

/// Keep in the history how a transfer ended and why, once for each end
fn log_transfer(db: &Arc<Mutex<rusqlite::Connection>>, v: &fwup::View, logged: &mut Option<(u64, String)>) {
    let end = (v.started_ts, v.phase.clone());
    if logged.as_ref() == Some(&end) {
        return;
    }
    let c = db.lock().unwrap();
    let what = format!("{} ({} of {} chunks)", v.image, v.have, v.total);
    if let Ok(row) = db::add_command(&c, now(), &v.target, "Firmware transfer", &what, 0) {
        let _ = db::finish_command(&c, row, now(), &format!("{}: {}", v.phase, v.text));
    }
    *logged = Some(end);
}

/// Collects the reply to `info` + `rf` until the node has been quiet for a moment
struct Capture {
    text: String,
    last: Instant,
    started: Instant,
}

fn run(
    mut conn: Box<dyn Conn>,
    db: &Arc<Mutex<rusqlite::Connection>>,
    state: &Arc<Mutex<Snapshot>>,
    stop: &AtomicBool,
    out_rx: &Receiver<Out>,
    keeper: &Keeper,
    fw: &Fw,
    logged: &mut Option<(u64, String)>,
    notify: &dyn Fn(Snapshot),
) -> Result<(), String> {
    let mut stream = Stream::default();
    let mut pending = Vec::<u8>::new();
    let mut cap: Option<Capture> = None;
    let mut last_write = Instant::now();
    let mut last_info: Option<Instant> = None;
    let mut last_dump: Option<Instant> = None;
    let mut last_ask: Option<Instant> = None;
    let mut last_keep_check = Instant::now();
    let mut asking: Option<(String, Instant)> = None;
    let mut asked_at: BTreeMap<String, Instant> = BTreeMap::new();
    let mut urgent: Vec<String> = Vec::new();
    let mut lines_out: Vec<String> = Vec::new();
    let started = Instant::now();

    let send = |conn: &mut Box<dyn Conn>, line: &str, last_write: &mut Instant| -> Result<(), String> {
        conn.write(format!("{line}\r\n").as_bytes())?;
        *last_write = Instant::now();
        Ok(())
    };

    while !stop.load(Ordering::SeqCst) {
        let mut changed = false;
        conn.read(&mut pending, Duration::from_millis(200))?;
        while let Some(i) = pending.iter().position(|&b| b == b'\n') {
            let line: Vec<u8> = pending.drain(..=i).collect();
            let line = String::from_utf8_lossy(&line).into_owned();
            if let Some(c) = cap.as_mut() {
                c.text.push_str(&line);
                c.last = Instant::now();
            }
            if let Some(t) = fw.lock().unwrap().as_mut() {
                if t.line(&line, Instant::now()) {
                    state.lock().unwrap().fw = Some(t.view.clone());
                    changed = true;
                }
            }
            for ev in stream.line(&line) {
                changed |= apply(ev, db, state, &mut asking, &mut urgent);
            }
        }
        if pending.is_empty() {
            for ev in stream.flush() {
                changed |= apply(ev, db, state, &mut asking, &mut urgent);
            }
        }
        // the gateway's own info is complete
        if cap.as_ref().is_some_and(|c| c.last.elapsed() > Duration::from_millis(1200) || c.started.elapsed() > Duration::from_secs(6)) {
            let c = cap.take().unwrap();
            if let Some(n) = console::parse(&c.text) {
                let ts = now();
                let s = local_status(&n);
                let _ = db::add_status(&db.lock().unwrap(), ts, "local", &s);
                let mut st = state.lock().unwrap();
                st.gateway = Some(n.id.clone());
                st.error = None;
                for r in &n.routes_to {
                    if r.dst != n.id {
                        let v = st.nodes.entry(r.dst.clone()).or_insert_with(|| NodeView { id: r.dst.clone(), ..Default::default() });
                        v.hops = Some(r.hops);
                    }
                }
                let v = st.nodes.entry(n.id.clone()).or_insert_with(|| NodeView { id: n.id.clone(), ..Default::default() });
                v.is_gateway = true;
                v.hops = Some(0);
                v.status = Some(s);
                v.status_ts = Some(ts);
                changed = true;
            }
        }
        while let Ok(o) = out_rx.try_recv() {
            match o {
                Out::Ask(id) => {
                    if !urgent.contains(&id) {
                        urgent.push(id);
                    }
                }
                Out::Line(l) => lines_out.push(l),
            }
        }
        // timeouts: unanswered questions and unacknowledged commands
        if let Some((id, at)) = asking.clone() {
            if at.elapsed() > ANSWER_WITHIN {
                asking = None;
                let mut st = state.lock().unwrap();
                st.asking = None;
                if let Some(v) = st.nodes.get_mut(&id) {
                    v.missed_in_row += 1;
                }
                changed = true;
            }
        }
        {
            let t = now();
            let mut st = state.lock().unwrap();
            for v in st.nodes.values_mut() {
                if v.pending.as_ref().is_some_and(|p| t > p.sent_ts + ACK_WITHIN) {
                    let flooded = v.pending.as_ref().unwrap().flooded;
                    let note = if flooded {
                        "It may still have been applied: its next status will show."
                    } else {
                        "The gateway did not confirm sending it."
                    };
                    finish(v, db, "no answer", Some(note.into()), false);
                    changed = true;
                }
            }
        }
        // keep powers set from here alive, inside the node's 6 h fallback
        if last_keep_check.elapsed() > Duration::from_secs(60) {
            last_keep_check = Instant::now();
            let due: Vec<(String, i32)> = {
                let st = state.lock().unwrap();
                st.nodes
                    .values()
                    .filter(|v| v.pending.is_none())
                    .filter_map(|v| Some((v.id.clone(), v.power_kept?, v.power_sent_ts?)))
                    .filter(|(_, _, ts)| now() > ts + POWER_KEEP)
                    .map(|(id, d, _)| (id, d))
                    .collect()
            };
            for (id, dbm) in due {
                if let Some((line, p)) = keeper(&id, dbm) {
                    let mut st = state.lock().unwrap();
                    if let Some(v) = st.nodes.get_mut(&id) {
                        v.pending = Some(p);
                        v.power_sent_ts = Some(now());
                        lines_out.push(line);
                        changed = true;
                    }
                }
            }
        }
        // while an image goes out, the gateway asks nothing else: the channel is busy enough
        let mut fw_line = None;
        if cap.is_none() && lines_out.is_empty() {
            if let Some(t) = fw.lock().unwrap().as_mut().filter(|t| t.active()) {
                let before = t.view.clone();
                fw_line = Some(t.next_line(Instant::now()));
                if t.view != before {
                    state.lock().unwrap().fw = Some(t.view.clone());
                    changed = true;
                }
            }
        }
        let ended = fw.lock().unwrap().as_ref().filter(|t| !t.active()).map(|t| t.view.clone());
        if let Some(v) = ended {
            log_transfer(db, &v, logged);
        }
        // what to send next; never while capturing `info`
        if cap.is_none() {
            if !lines_out.is_empty() {
                let l = lines_out.remove(0);
                send(&mut conn, &l, &mut last_write)?;
            } else if let Some(l) = fw_line {
                if let Some(l) = l {
                    send(&mut conn, &l, &mut last_write)?;
                }
            } else if last_info.map_or(true, |t| t.elapsed() > INFO_EVERY) {
                send(&mut conn, "info", &mut last_write)?;
                send(&mut conn, "rf", &mut last_write)?;
                cap = Some(Capture { text: String::new(), last: Instant::now(), started: Instant::now() });
                last_info = Some(Instant::now());
            } else if last_dump.map_or(true, |t| t.elapsed() > DUMP_EVERY) {
                send(&mut conn, "anndump", &mut last_write)?;
                send(&mut conn, "battdump", &mut last_write)?;
                last_dump = Some(Instant::now());
            } else if asking.is_none() && started.elapsed() > Duration::from_secs(8) && last_ask.map_or(true, |t| t.elapsed() > GAP) {
                let pick = {
                    let st = state.lock().unwrap();
                    let gw = st.gateway.clone().unwrap_or_default();
                    let due = |id: &String| asked_at.get(id).map_or(true, |t| t.elapsed() > EVERY);
                    let urgent_pick = urgent.iter().find(|id| **id != gw).cloned();
                    urgent_pick.or_else(|| {
                        let mut c: Vec<&NodeView> =
                            st.nodes.values().filter(|v| !v.is_gateway && v.id != gw && v.hops.is_some() && due(&v.id)).collect();
                        c.sort_by_key(|v| asked_at.get(&v.id).map(|t| std::cmp::Reverse(t.elapsed())));
                        c.first().map(|v| v.id.clone())
                    })
                };
                if let Some(id) = pick {
                    urgent.retain(|u| *u != id);
                    send(&mut conn, &format!("status {id}"), &mut last_write)?;
                    asked_at.insert(id.clone(), Instant::now());
                    last_ask = Some(Instant::now());
                    asking = Some((id.clone(), Instant::now()));
                    let mut st = state.lock().unwrap();
                    st.asking = Some(id.clone());
                    let v = st.nodes.entry(id.clone()).or_insert_with(|| NodeView { id: id.clone(), ..Default::default() });
                    v.asked += 1;
                    v.last_asked = Some(now());
                    changed = true;
                }
            }
            if last_write.elapsed() > KEEPALIVE {
                send(&mut conn, "", &mut last_write)?;
            }
        }
        if changed {
            notify(state.lock().unwrap().clone());
        }
    }
    Ok(())
}

/// Close a node's pending command with its result
fn finish(v: &mut NodeView, db: &Arc<Mutex<rusqlite::Connection>>, result: &str, note: Option<String>, provisional: bool) {
    let Some(p) = v.pending.take() else { return };
    let t = now();
    let shown = if provisional { "provisional" } else { result };
    let _ = db::finish_command(&db.lock().unwrap(), p.db_row, t, shown);
    // a provisional power is not kept: the node drops it after 60 s unless it is confirmed
    if result == "applied" && !provisional && (p.cmd == crate::sign::CMD_POWER || p.cmd == crate::sign::CMD_CONFIRM) {
        v.power_kept = p.dbm;
        v.power_sent_ts = Some(t);
    }
    if p.keep && result == "applied" {
        return; // a routine keep-alive: leave the operator's last outcome on show
    }
    v.last = Some(Outcome {
        what: p.what,
        value: p.value,
        result: shown.into(),
        note,
        ts: t,
        confirm_until: provisional.then_some(t + PROVISIONAL_S),
        dbm: p.dbm,
    });
}

/// Record one event; true when the view changed
fn apply(
    ev: Event,
    db: &Arc<Mutex<rusqlite::Connection>>,
    state: &Arc<Mutex<Snapshot>>,
    asking: &mut Option<(String, Instant)>,
    urgent: &mut Vec<String>,
) -> bool {
    let ts = now();
    let mut st = state.lock().unwrap();
    let gw = st.gateway.clone();
    // the oldest command the gateway has not yet confirmed sending
    let unflooded = |st: &Snapshot| {
        st.nodes
            .values()
            .filter(|v| v.pending.as_ref().is_some_and(|p| !p.flooded))
            .min_by_key(|v| v.pending.as_ref().map(|p| p.sent_ts))
            .map(|v| v.id.clone())
    };
    match ev {
        Event::Status(s) => {
            let _ = db::add_status(&db.lock().unwrap(), ts, "air", &s);
            if asking.as_ref().is_some_and(|(id, _)| *id == s.id) {
                *asking = None;
                st.asking = None;
            }
            let v = st.nodes.entry(s.id.clone()).or_insert_with(|| NodeView { id: s.id.clone(), ..Default::default() });
            v.answered += 1;
            v.missed_in_row = 0;
            v.status = Some(s);
            v.status_ts = Some(ts);
            true
        }
        Event::Batt(b) => {
            let _ = db::add_batt(&db.lock().unwrap(), ts, &b);
            let v = st.nodes.entry(b.id.clone()).or_insert_with(|| NodeView { id: b.id.clone(), ..Default::default() });
            v.batt = Some(b);
            v.batt_ts = Some(ts);
            true
        }
        Event::Ann(a) => {
            let v = st.nodes.entry(a.id.clone()).or_insert_with(|| NodeView { id: a.id.clone(), ..Default::default() });
            let changed = v.verified != a.ok || (a.pub_hex.is_some() && v.pub_hex != a.pub_hex);
            v.verified = a.ok;
            if a.pub_hex.is_some() {
                v.pub_hex = a.pub_hex;
            }
            changed
        }
        Event::Ack(Ack { id, cmd, applied, provisional, counter }) => {
            let Some(v) = st.nodes.get_mut(&id) else { return false };
            if !v.pending.as_ref().is_some_and(|p| p.counter == counter && p.cmd == cmd) {
                return false;
            }
            let note = (cmd == crate::sign::CMD_POWER || cmd == crate::sign::CMD_CONFIRM).then(|| format!("now {applied} dBm"));
            finish(v, db, "applied", note, provisional);
            if !urgent.contains(&id) {
                urgent.push(id); // fresh status, so the view shows the change
            }
            true
        }
        Event::Flooded => {
            let Some(id) = unflooded(&st) else { return false };
            if let Some(p) = st.nodes.get_mut(&id).and_then(|v| v.pending.as_mut()) {
                p.flooded = true;
            }
            true
        }
        Event::Local(l) => {
            // the gateway refused a command before sending it, or applied one meant for itself
            let target = match l {
                Local::Refused(_) => unflooded(&st),
                Local::Applied { .. } => gw,
            };
            let Some(v) = target.and_then(|id| st.nodes.get_mut(&id)) else { return false };
            let Some(p) = v.pending.as_ref() else { return false };
            match l {
                Local::Refused(why) => finish(v, db, "refused", Some(why), false),
                Local::Applied { provisional, counter } => {
                    if counter.is_some_and(|c| p.counter != c) {
                        return false;
                    }
                    finish(v, db, "applied", None, provisional);
                }
            }
            true
        }
    }
}
