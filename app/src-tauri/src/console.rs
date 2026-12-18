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
    fn key_must_start_a_word() {
        assert_eq!(kv("host ble_rx=5 rx=7", "rx"), Some("7"));
        assert_eq!(kv("host ble_rx=5", "rx"), None);
    }
}
