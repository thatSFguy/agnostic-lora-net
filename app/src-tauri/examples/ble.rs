//! Bluetooth with the app's own code, without the window:
//!   ble scan
//!   ble read <address> [pin]     pairs first when a PIN is given (Windows)
//!   ble unpair <address>
#[tokio::main]
async fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let r = match a.first().map(String::as_str) {
        Some("scan") => aln_desktop_lib::ble::scan(8).await.map(|v| {
            for n in v { println!("{}  {:<24} rssi={:?} paired={:?}", n.address, n.name, n.rssi, n.paired); }
        }),
        Some("read") if a.len() >= 2 => aln_desktop_lib::ble::read_node(&a[1], a.get(2).map(String::as_str)).await.map(|r| {
            println!("--- raw\n{}---", r.raw);
            println!("read in {} ms: {}", r.millis, serde_json::to_string_pretty(&r.node).unwrap());
        }),
        Some("unpair") if a.len() >= 2 => aln_desktop_lib::ble::unpair(&a[1]).await.map(|_| println!("unpaired")),
        _ => Err("usage: ble scan | ble read <address> [pin] | ble unpair <address>".into()),
    };
    if let Err(e) = r { println!("ERROR: {e}"); std::process::exit(1); }
}
