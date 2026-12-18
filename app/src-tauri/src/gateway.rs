//! The gateway: one node held open over USB or Bluetooth, through which the app sees the mesh.
//!
//! Read-only. It sends only console commands that change nothing:
//! - `info` and `rf` every minute: the gateway's own state, its neighbours and the nodes it can route to;
//! - `battdump` every 10 minutes: the battery each node last broadcast (every ~6 h);
//! - `status <id>`: asks one node over the air for its status reply. Uses airtime: a small
//!   query flooded through the mesh and a reply of up to ~160 bytes routed back.
//!
//! Airtime budget for `status`: one question at a time, at least `GAP` apart, and each node at
//! most every `EVERY`. Nodes answer at most once per 30 s whoever asks (firmware rule).

use serde::Serialize;
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use crate::console::{self, BattReport, Event, NodeInfo, RemoteStatus, Stream};
use crate::db;
use crate::serial::Conn;

/// Each node is asked for its status at most this often
pub const EVERY: Duration = Duration::from_secs(300);
/// Between two questions, whoever they go to
pub const GAP: Duration = Duration::from_secs(20);
/// A question not answered within this counts as missed
pub const ANSWER_WITHIN: Duration = Duration::from_secs(30);
const INFO_EVERY: Duration = Duration::from_secs(60);
const BATT_EVERY: Duration = Duration::from_secs(600);
/// Boards with a USB serial chip resume RNode mode 30 s after the host last sent anything
const KEEPALIVE: Duration = Duration::from_secs(10);

pub fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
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
}

pub struct Gateway {
    stop: Arc<AtomicBool>,
    pub state: Arc<Mutex<Snapshot>>,
    ask: Sender<String>,
}

impl Gateway {
    pub fn stop(&self) {
        self.stop.store(true, Ordering::SeqCst);
    }
    /// Ask this node next, still within the airtime budget
    pub fn ask_now(&self, id: &str) {
        let _ = self.ask.send(id.to_ascii_uppercase());
    }
    pub fn snapshot(&self) -> Snapshot {
        let mut s = self.state.lock().unwrap().clone();
        s.now = now();
        s
    }
}

impl Drop for Gateway {
    fn drop(&mut self) {
        self.stop();
    }
}

/// What the app last knew, from the history: shown until fresh answers arrive.
pub fn from_history(conn: &rusqlite::Connection) -> BTreeMap<String, NodeView> {
    let mut m = BTreeMap::new();
    for (ts, _via, s) in db::latest(conn).unwrap_or_default() {
        m.insert(
            s.id.clone(),
            NodeView { id: s.id.clone(), status_ts: Some(ts), status: Some(s), ..Default::default() },
        );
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
        nbrs: n.nbrs.clone(),
    }
}

pub fn start(
    conn: Box<dyn Conn>,
    db: Arc<Mutex<rusqlite::Connection>>,
    known: BTreeMap<String, NodeView>,
    on_change: impl Fn(Snapshot) + Send + 'static,
) -> Gateway {
    let stop = Arc::new(AtomicBool::new(false));
    let state = Arc::new(Mutex::new(Snapshot { running: true, via: Some(conn.label()), nodes: known, ..Default::default() }));
    let (ask_tx, ask_rx) = channel();
    let g = Gateway { stop: stop.clone(), state: state.clone(), ask: ask_tx };
    std::thread::spawn(move || {
        let r = run(conn, &db, &state, &stop, &ask_rx, &on_change);
        let mut s = state.lock().unwrap();
        s.running = false;
        s.asking = None;
        if let Err(e) = r {
            s.error = Some(e);
        }
        s.now = now();
        on_change(s.clone());
    });
    g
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
    ask_rx: &Receiver<String>,
    on_change: &dyn Fn(Snapshot),
) -> Result<(), String> {
    let mut stream = Stream::default();
    let mut pending = Vec::<u8>::new();
    let mut cap: Option<Capture> = None;
    let mut last_write = Instant::now();
    let mut last_info: Option<Instant> = None;
    let mut last_batt: Option<Instant> = None;
    let mut last_ask: Option<Instant> = None;
    let mut asking: Option<(String, Instant)> = None;
    let mut asked_at: BTreeMap<String, Instant> = BTreeMap::new();
    let mut urgent: Vec<String> = Vec::new();
    let started = Instant::now();

    let send = |conn: &mut Box<dyn Conn>, line: &str, last_write: &mut Instant| -> Result<(), String> {
        conn.write(format!("{line}\r\n").as_bytes())?;
        *last_write = Instant::now();
        Ok(())
    };

    while !stop.load(Ordering::SeqCst) {
        let mut changed = false;
        conn.read(&mut pending, Duration::from_millis(200))?;
        // complete lines
        while let Some(i) = pending.iter().position(|&b| b == b'\n') {
            let line: Vec<u8> = pending.drain(..=i).collect();
            let line = String::from_utf8_lossy(&line).into_owned();
            if let Some(c) = cap.as_mut() {
                c.text.push_str(&line);
                c.last = Instant::now();
            }
            for ev in stream.line(&line) {
                changed |= apply(ev, db, state, &mut asking);
            }
        }
        if pending.is_empty() {
            for ev in stream.flush() {
                changed |= apply(ev, db, state, &mut asking);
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
        while let Ok(id) = ask_rx.try_recv() {
            if !urgent.contains(&id) {
                urgent.push(id);
            }
        }
        // a question that went unanswered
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
        // what to send next; never while capturing `info`
        if cap.is_none() {
            if last_info.map_or(true, |t| t.elapsed() > INFO_EVERY) {
                send(&mut conn, "info", &mut last_write)?;
                send(&mut conn, "rf", &mut last_write)?;
                cap = Some(Capture { text: String::new(), last: Instant::now(), started: Instant::now() });
                last_info = Some(Instant::now());
            } else if last_batt.map_or(true, |t| t.elapsed() > BATT_EVERY) {
                send(&mut conn, "battdump", &mut last_write)?;
                last_batt = Some(Instant::now());
            } else if asking.is_none() && started.elapsed() > Duration::from_secs(8) && last_ask.map_or(true, |t| t.elapsed() > GAP) {
                let pick = {
                    let st = state.lock().unwrap();
                    let gw = st.gateway.clone().unwrap_or_default();
                    let due = |id: &String| asked_at.get(id).map_or(true, |t| t.elapsed() > EVERY);
                    let urgent_pick = urgent.iter().find(|id| **id != gw).cloned();
                    urgent_pick.or_else(|| {
                        // reachable nodes, the one asked longest ago first
                        let mut c: Vec<&NodeView> = st.nodes.values().filter(|v| !v.is_gateway && v.id != gw && v.hops.is_some() && due(&v.id)).collect();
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
            let mut s = state.lock().unwrap().clone();
            s.now = now();
            on_change(s);
        }
    }
    Ok(())
}

/// Record one event; true when the view changed
fn apply(ev: Event, db: &Arc<Mutex<rusqlite::Connection>>, state: &Arc<Mutex<Snapshot>>, asking: &mut Option<(String, Instant)>) -> bool {
    let ts = now();
    let mut st = state.lock().unwrap();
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
    }
}
