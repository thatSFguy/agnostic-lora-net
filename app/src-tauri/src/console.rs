//! Read what a node prints on its USB console.
//!
//! The formats are the firmware's (`src/main.cpp`: `print_info`, `rf_print`). Lines the parser
//! does not know are skipped: beacons, heartbeats and Bluetooth counters are printed in
//! between the answers at any time.

use serde::Serialize;

/// A node as it describes itself in `info` and `rf`.
#[derive(Serialize, Default, Debug, Clone, PartialEq)]
pub struct NodeInfo {
    /// 32 hex characters, upper case
    pub id: String,
    pub fw: Option<String>,
    pub built: Option<String>,
    /// The board the firmware is for, "generic-promicro-nrf52840"; None on older firmware
    pub board: Option<String>,
    pub name: Option<String>,
    /// "companion" or "repeater". None on firmware before 0.18.0-78, which did not say.
    pub role: Option<String>,
    pub neighbors: Option<u32>,
    pub routes: Option<u32>,
    pub blocked: Vec<String>,
    /// Map cell the node broadcasts, if one is set
    pub cell: Option<String>,
    pub batt_mv: Option<u32>,
    pub batt_pct: Option<u32>,
    /// The board has no battery sense, or it is not calibrated
    pub batt_note: Option<String>,
    pub sleep: Option<bool>,
    /// Low-battery cut-off and resume, mV; (0, 0) = off
    pub lowbatt: Option<(u32, u32)>,
    /// How often the radio chip had to be restarted since the node started
    pub radio_restarts: Option<u32>,
    /// Packets given up on after all retries, since the node started
    pub arq_dropped: Option<u32>,
    pub nbrs: Vec<Neighbor>,
    pub routes_to: Vec<Route>,
    pub rf: Option<Radio>,
}

/// A direct neighbour, as this node sees it.
#[derive(Serialize, Debug, Clone, PartialEq)]
pub struct Neighbor {
    pub id: String,
    /// How well this node hears it, 0..100
    pub q_rx: i32,
    /// How well it hears this node, 0..100; None while unknown (the neighbour has not
    /// reported us, or stopped)
    pub q_tx: Option<i32>,
    /// Signal of its last frame heard here; None on firmware that does not print it
    pub rssi: Option<i32>,
    pub snr: Option<i32>,
}

#[derive(Serialize, Debug, Clone, PartialEq)]
pub struct Route {
    pub dst: String,
    pub via: String,
    pub cost: i32,
    pub hops: u32,
}

#[derive(Serialize, Debug, Clone, PartialEq)]
pub struct Radio {
    pub freq_hz: u64,
    pub bw_hz: u32,
    pub sf: u32,
    pub cr: u32,
    pub power_dbm: i32,
    pub sync: String,
    pub preamble: u32,
}

/// `key=value` pairs of a line; a value runs to the next space.
fn kv<'a>(line: &'a str, key: &str) -> Option<&'a str> {
    let pat = format!("{key}=");
    let mut from = 0;
    while let Some(i) = line[from..].find(&pat) {
        let at = from + i;
        // the key must start a word, so `rx=` does not match inside `ble_rx=`
        if at == 0 || line.as_bytes()[at - 1] == b' ' {
            let rest = &line[at + pat.len()..];
            return Some(rest.split_whitespace().next().unwrap_or(""));
        }
        from = at + pat.len();
    }
    None
}

fn num<T: std::str::FromStr>(line: &str, key: &str) -> Option<T> {
    kv(line, key)?.trim_end_matches("mV").trim_end_matches('%').parse().ok()
}

fn is_id(s: &str) -> bool {
    s.len() == 32 && s.bytes().all(|b| b.is_ascii_hexdigit())
}

/// Parse the output of `info` followed by `rf`, in any order, with other lines mixed in.
/// None when no `node` line was found.
pub fn parse(text: &str) -> Option<NodeInfo> {
    let mut n = NodeInfo::default();
    for raw in text.lines() {
        let line = raw.trim_end_matches('\r');
        let t = line.trim_start();
        if let Some(rest) = t.strip_prefix("fw ") {
            let mut it = rest.splitn(2, "built");
            n.fw = it.next().map(|s| s.trim().to_string()).filter(|s| !s.is_empty());
            n.built = it.next().map(|s| s.trim().to_string()).filter(|s| !s.is_empty());
        } else if let Some(rest) = t.strip_prefix("board ") {
            n.board = Some(rest.trim().to_string()).filter(|s| !s.is_empty());
        } else if let Some(rest) = t.strip_prefix("node ") {
            let id = rest.split_whitespace().next().unwrap_or("");
            if !is_id(id) {
                continue;
            }
            n.id = id.to_ascii_uppercase();
            n.neighbors = num(t, "neighbors");
            n.routes = num(t, "routes");
            n.role = kv(t, "role").map(str::to_string);
            // the name is last and may contain spaces
            n.name = t.find(" name=").map(|i| t[i + 6..].trim().to_string()).filter(|s| !s.is_empty());
        } else if let Some(rest) = t.strip_prefix("[blocked]") {
            n.blocked = rest.split_whitespace().filter(|s| is_id(s)).map(str::to_string).collect();
        } else if t.starts_with("[loc] ") {
            n.cell = kv(t, "cell").filter(|c| *c != "none").map(str::to_string);
        } else if t.starts_with("pwr ") {
            n.sleep = kv(t, "sleep").map(|v| v == "on");
            n.lowbatt = kv(t, "lowbatt").and_then(|v| {
                let mut p = v.trim_end_matches("mV").split('/');
                Some((p.next()?.parse().ok()?, p.next()?.parse().ok()?))
            });
        } else if t.starts_with("radio restarts=") {
            n.radio_restarts = num(t, "restarts");
        } else if t.starts_with("arq ") {
            n.arq_dropped = num(t, "dropped");
        } else if t.starts_with("batt mv=") {
            n.batt_mv = num(t, "mv");
            n.batt_pct = num(t, "pct");
        } else if t.starts_with("batt raw=") {
            n.batt_note = Some("battery reading not calibrated".into());
        } else if t.starts_with("batt: no VBAT") {
            n.batt_note = Some("this board cannot measure its battery".into());
        } else if let Some(rest) = t.strip_prefix("nbr ") {
            // `info`'s form has "(x100)"; nbrdump prints a different `nbr` line for the
            // neighbours' own reports, which is not this node's view.
            if !t.contains("(x100)") {
                continue;
            }
            let id = rest.split_whitespace().next().unwrap_or("");
            let (Some(q_rx), Some(q_tx)) = (num::<i32>(t, "q_rx"), num::<i32>(t, "q_tx")) else { continue };
            if !is_id(id) {
                continue;
            }
            n.nbrs.push(Neighbor {
                id: id.to_ascii_uppercase(),
                q_rx,
                q_tx: (q_tx >= 0).then_some(q_tx),
                rssi: num(t, "rssi"),
                snr: num(t, "snr"),
            });
        } else if t.starts_with("route dst=") {
            if let (Some(dst), Some(via), Some(cost), Some(hops)) =
                (kv(t, "dst"), kv(t, "via"), num(t, "cost"), num(t, "hops"))
            {
                n.routes_to.push(Route { dst: dst.to_ascii_uppercase(), via: via.to_ascii_uppercase(), cost, hops });
            }
        } else if t.starts_with("[rf] freq_hz=") {
            if let (Some(freq_hz), Some(bw_hz), Some(sf), Some(cr), Some(power_dbm), Some(sync), Some(preamble)) = (
                num(t, "freq_hz"),
                num(t, "bw_hz"),
                num(t, "sf"),
                num(t, "cr"),
                num(t, "power_dbm"),
                kv(t, "sync"),
                num(t, "preamble"),
            ) {
                n.rf = Some(Radio { freq_hz, bw_hz, sf, cr, power_dbm, sync: sync.to_string(), preamble });
            }
        }
    }
    (!n.id.is_empty()).then_some(n)
}


// ---- Streaming: lines a gateway node prints at any time ----

/// A node's status reply, heard through the gateway (`telem_print_status` in `src/main.cpp`):
/// `[loc] <id> cell=…`, from 0.19.0-6 `[set] <id> lowbatt=<cut>/<resume>|off beacon=<s>|auto sleep=0|1 [board=<name>]`,
/// then `[status] <id> fw= up=Nmin sf= pwr= batt=NmV/N%|? role= ble= name=`,
/// then one `  nbr <id> q_rx= q_tx= [rssi= snr=]` line per neighbour.
/// The settings a status reply carries since firmware 0.19.0-6 (`[set]`); a field is None when
/// the node did not say.
#[derive(Serialize, Debug, Clone, PartialEq, Default)]
pub struct Settings {
    /// Low-battery cut-off and resume, mV; (0, 0) = off
    pub lowbatt: Option<(u32, u32)>,
    /// Beacon interval, s; 0 = automatic
    pub beacon_s: Option<u32>,
    pub sleep: Option<bool>,
}

/// `[set] <id> lowbatt=3300/3600|off beacon=120|auto sleep=0|1`
fn parse_set(t: &str) -> Settings {
    Settings {
        lowbatt: kv(t, "lowbatt").and_then(|v| {
            if v == "off" { return Some((0, 0)); }
            let mut p = v.split('/');
            Some((p.next()?.parse().ok()?, p.next()?.parse().ok()?))
        }),
        beacon_s: kv(t, "beacon").and_then(|v| if v == "auto" { Some(0) } else { v.parse().ok() }),
        sleep: kv(t, "sleep").map(|v| v == "1"),
    }
}

#[derive(Serialize, Debug, Clone, PartialEq, Default)]
pub struct RemoteStatus {
    pub id: String,
    pub fw: Option<String>,
    pub up_min: Option<u32>,
    pub sf: Option<u32>,
    pub power_dbm: Option<i32>,
    pub batt_mv: Option<u32>,
    pub batt_pct: Option<u32>,
    pub role: Option<String>,
    pub ble: Option<bool>,
    pub name: Option<String>,
    pub cell: Option<String>,
    /// None from firmware before 0.19.0-6
    pub settings: Option<Settings>,
    /// The board its firmware is for; None from older firmware (its own or the gateway's)
    pub board: Option<String>,
    pub nbrs: Vec<Neighbor>,
}

/// One node's cached battery report (`battdump`), from its 6-hourly broadcast.
#[derive(Serialize, Debug, Clone, PartialEq)]
pub struct BattReport {
    pub id: String,
    pub mv: Option<u32>,
    pub pct: Option<u32>,
    /// How old the report is, seconds
    pub age_s: u32,
}

/// A node's identity as the gateway verified it from its signed announce:
/// `[ann] <id> pub=<64 hex> sig=ok|bad|none`
#[derive(Serialize, Debug, Clone, PartialEq)]
pub struct Ann {
    pub id: String,
    pub pub_hex: Option<String>,
    pub ok: bool,
}

/// A node acknowledged a signed command: `[ctrl] ack <id> cmd= applied= provisional= counter=`.
/// For SET, `applied` is the setting's key; for POWER and CONFIRM the dBm now in use.
#[derive(Serialize, Debug, Clone, PartialEq)]
pub struct Ack {
    pub id: String,
    pub cmd: u8,
    pub applied: i32,
    pub provisional: bool,
    pub counter: u32,
}

/// What the gateway prints when it applies a command meant for itself (no ack comes back then)
#[derive(Debug, Clone, PartialEq)]
pub enum Local {
    /// applied, provisional, counter (None for CONFIRM, which prints none)
    Applied { provisional: bool, counter: Option<u32> },
    Refused(String),
}

#[derive(Debug, Clone, PartialEq)]
pub enum Event {
    Status(RemoteStatus),
    Batt(BattReport),
    Ann(Ann),
    Ack(Ack),
    Local(Local),
    /// The gateway took a `ctrlsend` and flooded it
    Flooded,
}

/// Turns console lines into events. Feed every line; call `flush` when the node has been quiet,
/// so a status reply whose neighbour lines are complete is not held back.
#[derive(Default)]
pub struct Stream {
    cur: Option<RemoteStatus>,
    /// `[loc]` comes just before `[status]`
    loc: Option<(String, Option<String>)>,
    /// and `[set]` between them
    set: Option<(String, Settings, Option<String>)>,
}

impl Stream {
    pub fn line(&mut self, raw: &str) -> Vec<Event> {
        let line = raw.trim_end_matches(['\r', '\n']);
        let t = line.trim_start();
        let indented = line.len() != t.len();
        let mut out = Vec::new();
        if indented && t.starts_with("nbr ") {
            if let Some(cur) = self.cur.as_mut() {
                // a status reply's neighbour: q_tx present, no "(x100)" (that is `info`), no alias (`nbrdump`)
                if !t.contains("(x100)") && !t.contains("alias=") {
                    let id = t[4..].split_whitespace().next().unwrap_or("");
                    if let (true, Some(q_rx), Some(q_tx)) = (is_id(id), num::<i32>(t, "q_rx"), num::<i32>(t, "q_tx")) {
                        cur.nbrs.push(Neighbor {
                            id: id.to_ascii_uppercase(),
                            q_rx,
                            q_tx: (q_tx >= 0).then_some(q_tx),
                            rssi: num(t, "rssi"),
                            snr: num(t, "snr"),
                        });
                    }
                    return out;
                }
            }
        }
        if t.is_empty() {
            return out;
        }
        // any other line ends a status reply's neighbour list
        out.extend(self.flush());
        if let Some(rest) = t.strip_prefix("[loc] ") {
            let id = rest.split_whitespace().next().unwrap_or("");
            if is_id(id) {
                self.loc = Some((id.to_ascii_uppercase(), kv(t, "cell").filter(|c| *c != "none").map(str::to_string)));
            }
        } else if let Some(rest) = t.strip_prefix("[set] ") {
            let id = rest.split_whitespace().next().unwrap_or("");
            if is_id(id) {
                self.set = Some((id.to_ascii_uppercase(), parse_set(t), kv(t, "board").map(str::to_string)));
            }
        } else if let Some(rest) = t.strip_prefix("[status] ") {
            let id = rest.split_whitespace().next().unwrap_or("");
            if !is_id(id) {
                return out;
            }
            let id = id.to_ascii_uppercase();
            let (batt_mv, batt_pct) = match kv(t, "batt") {
                Some(b) if b != "?" => {
                    let mut p = b.split('/');
                    (
                        p.next().and_then(|v| v.trim_end_matches("mV").parse().ok()),
                        p.next().and_then(|v| v.trim_end_matches('%').parse().ok()),
                    )
                }
                _ => (None, None),
            };
            let cell = match self.loc.take() {
                Some((lid, c)) if lid == id => c,
                _ => None,
            };
            let (settings, board) = match self.set.take() {
                Some((sid, s, b)) if sid == id => (Some(s), b),
                _ => (None, None),
            };
            self.cur = Some(RemoteStatus {
                fw: kv(t, "fw").map(str::to_string),
                up_min: kv(t, "up").and_then(|v| v.trim_end_matches("min").parse().ok()),
                sf: num(t, "sf"),
                power_dbm: num(t, "pwr"),
                batt_mv,
                batt_pct,
                role: kv(t, "role").map(str::to_string),
                ble: kv(t, "ble").map(|v| v == "1"),
                name: t.find(" name=").map(|i| t[i + 6..].trim().to_string()).filter(|s| !s.is_empty()),
                cell,
                settings,
                board,
                nbrs: Vec::new(),
                id,
            });
        } else if let Some(rest) = t.strip_prefix("[ann] ") {
            let id = rest.split_whitespace().next().unwrap_or("");
            if is_id(id) {
                out.push(Event::Ann(Ann {
                    id: id.to_ascii_uppercase(),
                    pub_hex: kv(t, "pub").filter(|p| p.len() == 64).map(|p| p.to_ascii_uppercase()),
                    ok: kv(t, "sig") == Some("ok"),
                }));
            }
        } else if let Some(rest) = t.strip_prefix("[ctrl] ") {
            let counter = || {
                t.find("counter=").and_then(|i| t[i + 8..].trim_end_matches(')').split(|c: char| !c.is_ascii_digit()).next()?.parse().ok())
            };
            if let Some(a) = rest.strip_prefix("ack ") {
                let id = a.split_whitespace().next().unwrap_or("");
                if let (true, Some(cmd), Some(applied), Some(p), Some(c)) =
                    (is_id(id), num(t, "cmd"), num(t, "applied"), num::<u8>(t, "provisional"), num(t, "counter"))
                {
                    out.push(Event::Ack(Ack { id: id.to_ascii_uppercase(), cmd, applied, provisional: p == 1, counter: c }));
                }
            } else if rest.starts_with("command flooded") {
                out.push(Event::Flooded);
            } else if rest.starts_with("REJECTED") {
                out.push(Event::Local(Local::Refused(format!("the gateway refused it ({rest})"))));
            } else if rest.starts_with("no ctrlkey set") {
                out.push(Event::Local(Local::Refused("the gateway has no controller key set".into())));
            } else if rest.starts_with("SET key=") {
                if rest.contains("REFUSED") {
                    out.push(Event::Local(Local::Refused("the node refused the value".into())));
                } else {
                    out.push(Event::Local(Local::Applied { provisional: false, counter: counter() }));
                }
            } else if rest.starts_with("POWER ") || rest.starts_with("BLE ") {
                out.push(Event::Local(Local::Applied { provisional: rest.contains("PROVISIONALLY"), counter: counter() }));
            } else if rest.starts_with("CONFIRM") {
                out.push(Event::Local(Local::Applied { provisional: false, counter: None }));
            }
        } else if let Some(rest) = t.strip_prefix("[batt] ") {
            let id = rest.split_whitespace().next().unwrap_or("");
            if is_id(id) {
                if let Some(age_s) = num::<u32>(t, "age").or_else(|| kv(t, "age").and_then(|a| a.trim_end_matches('s').parse().ok())) {
                    out.push(Event::Batt(BattReport { id: id.to_ascii_uppercase(), mv: num(t, "mv"), pct: num(t, "pct"), age_s }));
                }
            }
        }
        out
    }

    pub fn flush(&mut self) -> Vec<Event> {
        self.cur.take().map(Event::Status).into_iter().collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const V082: &str = include_str!("../tests/fixtures/info_companion_v082.txt");
    const V074: &str = include_str!("../tests/fixtures/info_old_v074.txt");

    #[test]
    fn companion_on_current_firmware() {
        let n = parse(V082).unwrap();
        assert_eq!(n.id, "C7576F3E691459B3A1AC92F784C42F17");
        assert_eq!(n.fw.as_deref(), Some("0.18.0-82-g2215fde"));
        assert_eq!(n.built.as_deref(), Some("Dec 17 2026 20:25:01"));
        assert_eq!(n.role.as_deref(), Some("companion"));
        assert_eq!(n.name.as_deref(), Some("CrystalBluePocket"));
        assert_eq!((n.neighbors, n.routes), (Some(3), Some(6)));
        assert!(n.blocked.is_empty());
        assert_eq!(n.cell, None);
        assert_eq!((n.batt_mv, n.batt_pct), (Some(4006), Some(83)));
        assert_eq!(n.lowbatt, Some((0, 0)));
        assert_eq!(n.sleep, Some(false));
        assert_eq!(n.radio_restarts, Some(0));
        assert_eq!(n.arq_dropped, Some(0));
        assert_eq!(n.nbrs.len(), 3);
        assert_eq!(
            n.nbrs[1],
            Neighbor { id: "A36F6EE3739D431AC7967CBE6702FD0B".into(), q_rx: 100, q_tx: Some(100), rssi: Some(-55), snr: Some(11) }
        );
        assert_eq!(n.routes_to.len(), 6);
        assert_eq!(n.routes_to[3].hops, 11);
    }

    #[test]
    fn board_line() {
        let with = V082.replacen("node ", "board rak-4631-nrf52840\r\nnode ", 1);
        assert_eq!(parse(&with).unwrap().board.as_deref(), Some("rak-4631-nrf52840"));
        assert_eq!(parse(V082).unwrap().board, None);
    }

    #[test]
    fn older_firmware_without_role() {
        let n = parse(V074).unwrap();
        assert_eq!(n.fw.as_deref(), Some("0.18.0-74-gbd45600"));
        assert_eq!(n.role, None);
        assert_eq!(n.name.as_deref(), Some("thatSFguy"));
        assert_eq!(n.nbrs.len(), 5);
        assert_eq!(n.arq_dropped, Some(2));
        // beacons and heartbeats in between change nothing
        assert_eq!(n.routes_to.len(), 6);
    }

    #[test]
    fn names_with_spaces_unknown_tx_and_radio() {
        let t = "node 7308974151B9520E48135B7AFA0623D4  neighbors=6 routes=7 blocked=1  role=repeater  name=Mischmesh SMA\r\n\
                 [blocked] 3B48E8AD5DA138D6DCB1038046AAA9F5\r\n\
                 [loc] 7308974151B9520E48135B7AFA0623D4 cell=89c25a4\r\n\
                 pwr sleep=on slept=12 lowbatt=3300/3450mV batt=3700mV\r\n\
                   nbr 3B48E8AD5DA138D6DCB1038046AAA9F5  q_rx=100 q_tx=-100 (x100)  myAlias=250 theirAlias=218\r\n\
                 [nbrs] 3B48E8AD5DA138D6DCB1038046AAA9F5 age=3s rssi=-8 snr=12 batt=95%\r\n\
                   nbr 0558031D77264158D2CA4C64D8828AB4 q_rx=99 alias=13\r\n\
                 [rf] freq_hz=906625024 bw_hz=62500 sf=7 cr=5 power_dbm=22 sync=0x4D preamble=16 (active)\r\n";
        let n = parse(t).unwrap();
        assert_eq!(n.name.as_deref(), Some("Mischmesh SMA"));
        assert_eq!(n.blocked, vec!["3B48E8AD5DA138D6DCB1038046AAA9F5".to_string()]);
        assert_eq!(n.cell.as_deref(), Some("89c25a4"));
        assert_eq!(n.lowbatt, Some((3300, 3450)));
        assert_eq!(n.sleep, Some(true));
        assert_eq!(n.nbrs.len(), 1, "nbrdump's report lines are not this node's neighbours");
        assert_eq!(n.nbrs[0].q_tx, None);
        assert_eq!(n.nbrs[0].rssi, None);
        let rf = n.rf.unwrap();
        assert_eq!((rf.freq_hz, rf.bw_hz, rf.sf, rf.cr, rf.power_dbm, rf.preamble), (906625024, 62500, 7, 5, 22, 16));
        assert_eq!(rf.sync, "0x4D");
    }

    #[test]
    fn battery_variants_and_no_node() {
        let n = parse("node 0558031D77264158D2CA4C64D8828AB4  neighbors=0 routes=1 blocked=0  role=repeater  name=\nbatt: no VBAT sense on this board\n").unwrap();
        assert_eq!(n.name, None);
        assert_eq!(n.batt_mv, None);
        assert!(n.batt_note.is_some());
        assert_eq!(parse("[hb] up=4s node=0558031D77264158D2CA4C64D8828AB4\nunknown cmd: x\n"), None);
    }

    #[test]
    fn status_with_settings() {
        let mut st = Stream::default();
        let mut ev = Vec::new();
        for l in [
            "[loc] 182EE698E679FC9A46DF08DF42DBC271 cell=none",
            "[set] 182EE698E679FC9A46DF08DF42DBC271 lowbatt=3300/3600 beacon=auto sleep=1 board=generic-promicro-nrf52840",
            "[status] 182EE698E679FC9A46DF08DF42DBC271 fw=0.19.0-6-g1 up=3min sf=7 pwr=22 batt=? role=repeater ble=0 name=MagMountNode",
            "[set] 3B48E8AD5DA138D6DCB1038046AAA9F5 lowbatt=off beacon=120 sleep=0",
            "[status] 3B48E8AD5DA138D6DCB1038046AAA9F5 fw=0.19.0-6-g1 up=3min sf=7 pwr=22 batt=? role=repeater ble=0 name=SeeedProDev",
            "[status] 0558031D77264158D2CA4C64D8828AB4 fw=0.18.0 up=3min sf=7 pwr=22 batt=? role=repeater ble=0 name=Old",
        ] {
            ev.extend(st.line(l));
        }
        ev.extend(st.flush());
        let s: Vec<_> = ev.into_iter().filter_map(|e| if let Event::Status(s) = e { Some(s) } else { None }).collect();
        assert_eq!(s.len(), 3);
        assert_eq!(s[0].name.as_deref(), Some("MagMountNode"));
        assert_eq!(s[0].settings, Some(Settings { lowbatt: Some((3300, 3600)), beacon_s: Some(0), sleep: Some(true) }));
        assert_eq!(s[1].settings, Some(Settings { lowbatt: Some((0, 0)), beacon_s: Some(120), sleep: Some(false) }));
        assert_eq!(s[0].board.as_deref(), Some("generic-promicro-nrf52840"));
        assert_eq!((&s[1].board, &s[2].board), (&None, &None), "older firmware does not say");
        assert_eq!(s[2].settings, None, "firmware before 0.19.0-6 sends no [set]");
    }

    #[test]
    fn key_must_start_a_word() {
        assert_eq!(kv("host ble_rx=5 rx=7", "rx"), Some("7"));
        assert_eq!(kv("host ble_rx=5", "rx"), None);
    }

    #[test]
    fn status_reply_streamed() {
        let mut st = Stream::default();
        let mut ev = Vec::new();
        for l in [
            "[RX] beacon  src=A36F6EE3739D431AC7967CBE6702FD0B seq=1 up=5s",
            "[loc] 182EE698E679FC9A46DF08DF42DBC271 cell=89c25b",
            "[status] 182EE698E679FC9A46DF08DF42DBC271 fw=0.18.0-82-g221 up=1440min sf=7 pwr=22 batt=4137mV/95% role=repeater ble=0 name=Mishmesh IPEX",
            "  nbr A36F6EE3739D431AC7967CBE6702FD0B q_rx=100 q_tx=99 rssi=-14 snr=12",
            "  nbr 0558031D77264158D2CA4C64D8828AB4 q_rx=80 q_tx=0",
            "[status] 0558031D77264158D2CA4C64D8828AB4 fw=0.18.0-56 up=9min sf=7 pwr=17 batt=? role=repeater ble=0 name=",
        ] {
            ev.extend(st.line(l));
        }
        assert_eq!(ev.len(), 1, "the second reply is held until its neighbours are complete");
        ev.extend(st.flush());
        let Event::Status(a) = &ev[0] else { panic!() };
        assert_eq!(a.name.as_deref(), Some("Mishmesh IPEX"));
        assert_eq!((a.batt_mv, a.batt_pct, a.up_min, a.power_dbm), (Some(4137), Some(95), Some(1440), Some(22)));
        assert_eq!(a.cell.as_deref(), Some("89c25b"));
        assert_eq!(a.ble, Some(false));
        assert_eq!(a.nbrs.len(), 2);
        assert_eq!(a.nbrs[1].rssi, None);
        let Event::Status(b) = &ev[1] else { panic!() };
        assert_eq!((b.batt_mv, b.name.clone(), b.cell.clone()), (None, None, None));
        assert!(st.flush().is_empty());
    }

    #[test]
    fn info_and_nbrdump_lines_are_not_status_neighbours() {
        let mut st = Stream::default();
        let mut ev = st.line("[status] 182EE698E679FC9A46DF08DF42DBC271 fw=x up=1min sf=7 pwr=1 batt=? role=repeater ble=0 name=a");
        for l in ["  nbr 3B48E8AD5DA138D6DCB1038046AAA9F5  q_rx=100 q_tx=100 (x100)  myAlias=220 theirAlias=222",
                  "  nbr 0558031D77264158D2CA4C64D8828AB4 q_rx=99 alias=13"] {
            ev.extend(st.line(l));
        }
        ev.extend(st.flush());
        let Event::Status(a) = &ev[0] else { panic!() };
        assert!(a.nbrs.is_empty());
    }

    #[test]
    fn battdump_lines() {
        let mut st = Stream::default();
        let ev = st.line("[batt] 0558031D77264158D2CA4C64D8828AB4 mv=3912 pct=71 age=4210s");
        assert_eq!(ev, vec![Event::Batt(BattReport { id: "0558031D77264158D2CA4C64D8828AB4".into(), mv: Some(3912), pct: Some(71), age_s: 4210 })]);
        let ev = st.line("[batt] 182EE698E679FC9A46DF08DF42DBC271 UNKNOWN age=12s");
        assert_eq!(ev, vec![Event::Batt(BattReport { id: "182EE698E679FC9A46DF08DF42DBC271".into(), mv: None, pct: None, age_s: 12 })]);
    }

    #[test]
    fn identities_and_acks() {
        let mut st = Stream::default();
        let p = "AB".repeat(32);
        assert_eq!(
            st.line(&format!("[ann] 182EE698E679FC9A46DF08DF42DBC271 pub={p} sig=ok")),
            vec![Event::Ann(Ann { id: "182EE698E679FC9A46DF08DF42DBC271".into(), pub_hex: Some(p.clone()), ok: true })]
        );
        assert_eq!(
            st.line("[ctrl] ack 182EE698E679FC9A46DF08DF42DBC271 cmd=1 applied=-3 provisional=1 counter=1797444001"),
            vec![Event::Ack(Ack { id: "182EE698E679FC9A46DF08DF42DBC271".into(), cmd: 1, applied: -3, provisional: true, counter: 1797444001 })]
        );
        assert_eq!(st.line("[ctrl] command flooded"), vec![Event::Flooded]);
        assert_eq!(
            st.line("[ctrl] SET key=2 applied (counter=1797444002)"),
            vec![Event::Local(Local::Applied { provisional: false, counter: Some(1797444002) })]
        );
        assert_eq!(
            st.line("[ctrl] POWER 10 dBm applied PROVISIONALLY (60s revert) runtime-only (counter=7)"),
            vec![Event::Local(Local::Applied { provisional: true, counter: Some(7) })]
        );
        assert!(matches!(st.line("[ctrl] REJECTED verdict=3")[0], Event::Local(Local::Refused(_))));
        assert!(st.line("[ctrl] BLOCK ttl expired -> unblocked 182EE698E679FC9A46DF08DF42DBC271").is_empty());
    }
}
