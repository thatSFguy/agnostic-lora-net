//! Run the gateway without the window, printing what it learns:
//!   gw usb <port> [minutes]
//!   gw ble <address> [pin] [minutes]
//! With ALN_KEY=<key file> it loads that controller key (into a temporary folder; the key is
//! never printed) and, with ALN_SEND="<node id> <setting> <value>", sends that one command once
//! the gateway has verified the node. Settings as in node_command: name, power, beacon, …
//! History goes to ./gw-test.sqlite.
use std::sync::{Arc, Mutex};
use std::time::Duration;
use aln_desktop_lib::{db, gateway, keystore, serial, sign};

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let (conn, mins): (Box<dyn serial::Conn>, u64) = match a.first().map(String::as_str) {
        Some("usb") => (Box::new(serial::open_usb(&a[1]).expect("open")), a.get(2).and_then(|m| m.parse().ok()).unwrap_or(5)),
        Some("ble") => {
            let pin = a.get(2).filter(|p| p.len() == 6).cloned();
            let mins = a.iter().skip(2).find(|m| m.len() < 4).and_then(|m| m.parse().ok()).unwrap_or(5);
            (Box::new(aln_desktop_lib::ble::open_conn(&a[1], pin.as_deref()).expect("open")), mins)
        }
        _ => { println!("usage: gw usb <port> [minutes] | gw ble <address> [pin] [minutes]"); return; }
    };
    let dbc = Arc::new(Mutex::new(db::open(std::path::Path::new("gw-test.sqlite")).unwrap()));
    let tmp = std::env::temp_dir().join(format!("aln-gw-key-{}", std::process::id()));
    std::fs::create_dir_all(&tmp).unwrap();
    let ks: Arc<Mutex<Option<keystore::KeyStore>>> = Arc::new(Mutex::new(std::env::var("ALN_KEY").ok().map(|p| {
        keystore::KeyStore::import(&tmp, &std::fs::read_to_string(p).expect("key file")).expect("key")
    })));
    let key_pub = Arc::new(Mutex::new(ks.lock().unwrap().as_ref().map(|k| k.pub_hex())));
    if let Some(p) = key_pub.lock().unwrap().as_ref() { println!("key {}…{}", &p[..8], &p[60..]); }
    let ks2 = ks.clone();
    let acl: gateway::Acl = Arc::new(move |v| {
        let g = ks2.lock().unwrap();
        let Some(k) = g.as_ref() else { return String::new() };
        if v.is_gateway || (v.verified && v.pub_hex.as_deref().is_some_and(|p| k.allowed(p))) { "allowed".into() }
        else if v.verified { "pending".into() } else { "unverified".into() }
    });
    let keeper: gateway::Keeper = Arc::new(|_, _| None);
    let t0 = std::time::Instant::now();
    let g = gateway::start(conn, dbc.clone(), Default::default(), acl, key_pub, keeper, move |s| {
        let t = t0.elapsed().as_secs();
        let line: Vec<String> = s.nodes.values().map(|v| {
            let st = v.status.as_ref();
            format!("{}{}:{}{} a{}/{} {} {}{}{}",
                &v.id[..8], if v.is_gateway { "*" } else { "" },
                st.and_then(|x| x.name.clone()).unwrap_or_default(),
                st.and_then(|x| x.power_dbm).map(|m| format!(" {m}dBm")).unwrap_or_default(),
                v.answered, v.asked, v.acl,
                v.pending.as_ref().map(|p| format!("[waiting: {} {}{}]", p.what, p.value, if p.flooded { " flooded" } else { "" })).unwrap_or_default(),
                v.last.as_ref().map(|o| format!("[{} {}: {} {}]", o.what, o.value, o.result, o.note.clone().unwrap_or_default())).unwrap_or_default(),
                if v.verified { " ✓id" } else { "" })
        }).collect();
        println!("[{t:>4}s] asking={} err={:?} | {}", s.asking.as_deref().map(|x| &x[..8]).unwrap_or("-"), s.error, line.join(" | "));
    });
    let mut sent = false;
    let end = std::time::Instant::now() + Duration::from_secs(mins * 60);
    while std::time::Instant::now() < end && g.snapshot().running {
        std::thread::sleep(Duration::from_millis(500));
        if let (false, Ok(spec)) = (sent, std::env::var("ALN_SEND")) {
            let p: Vec<&str> = spec.splitn(3, ' ').collect();
            let id = p[0].to_ascii_uppercase();
            if g.check(&id).is_ok() {
                let target = sign::parse_id(&id).unwrap();
                let mut kg = ks.lock().unwrap();
                let k = kg.as_mut().unwrap();
                let c = k.next().unwrap();
                let (msg, cmd, dbm, what) = match p[1] {
                    "name" => (sign::set(&target, sign::SET_NAME, sign::name_value(p[2]).unwrap(), c, k.key()), sign::CMD_SET, None, "Name"),
                    "power" => { let d: i32 = p[2].parse().unwrap(); (sign::power(&target, d, c, k.key()).unwrap(), sign::CMD_POWER, Some(d), "Transmit power") }
                    other => panic!("test tool knows name and power, not {other}"),
                };
                let row = db::add_command(&dbc.lock().unwrap(), gateway::now(), &id, what, p[2], c).unwrap();
                let pend = gateway::Pending { what: what.into(), value: p[2].into(), cmd, counter: c, sent_ts: gateway::now(), flooded: false, dbm, keep: false, db_row: row };
                println!("SEND {what} {} to {}", p[2], &id[..8]);
                g.send_command(&id, sign::ctrlsend(&msg), pend).unwrap();
                sent = true;
            }
        }
    }
    g.stop();
    std::thread::sleep(Duration::from_secs(1));
    let _ = std::fs::remove_dir_all(&tmp);
}
