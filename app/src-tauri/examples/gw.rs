//! Run the read-only gateway without the window, printing what it learns:
//!   gw usb <port> [minutes]
//!   gw ble <address> [pin] [minutes]
//! History goes to ./gw-test.sqlite.
use std::sync::{Arc, Mutex};
use std::time::Duration;

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let (conn, mins): (Box<dyn aln_desktop_lib::serial::Conn>, u64) = match a.first().map(String::as_str) {
        Some("usb") => (Box::new(aln_desktop_lib::serial::open_usb(&a[1]).expect("open")), a.get(2).and_then(|m| m.parse().ok()).unwrap_or(5)),
        Some("ble") => {
            let pin = a.get(2).filter(|p| p.len() == 6).cloned();
            let mins = a.iter().skip(2).find(|m| m.len() < 4).and_then(|m| m.parse().ok()).unwrap_or(5);
            (Box::new(aln_desktop_lib::ble::open_conn(&a[1], pin.as_deref()).expect("open")), mins)
        }
        _ => { println!("usage: gw usb <port> [minutes] | gw ble <address> [pin] [minutes]"); return; }
    };
    let db = Arc::new(Mutex::new(aln_desktop_lib::db::open(std::path::Path::new("gw-test.sqlite")).unwrap()));
    let t0 = std::time::Instant::now();
    let g = aln_desktop_lib::gateway::start(conn, db, Default::default(), move |s| {
        let t = t0.elapsed().as_secs();
        let line: Vec<String> = s.nodes.values().map(|v| {
            let st = v.status.as_ref();
            format!("{}{}:{}{} a{}/{} {}",
                &v.id[..8], if v.is_gateway { "*" } else { "" },
                st.and_then(|x| x.name.clone()).unwrap_or_default(),
                st.and_then(|x| x.batt_mv).map(|m| format!(" {m}mV")).unwrap_or_default(),
                v.answered, v.asked,
                st.map(|x| format!("n{}", x.nbrs.len())).unwrap_or_default())
        }).collect();
        println!("[{t:>4}s] via={} asking={} err={:?} | {}", s.via.unwrap_or_default(),
            s.asking.as_deref().map(|x| &x[..8]).unwrap_or("-"), s.error, line.join(" | "));
    });
    let end = std::time::Instant::now() + Duration::from_secs(mins * 60);
    while std::time::Instant::now() < end && g.snapshot().running { std::thread::sleep(Duration::from_millis(500)); }
    g.stop();
    std::thread::sleep(Duration::from_secs(1));
}
