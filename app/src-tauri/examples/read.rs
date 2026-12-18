//! Read every supported board on USB with the app's own code, without the window:
//!   cargo run --example read            (all boards)
//!   cargo run --example read -- <port>  (one; prints the raw console text too)
fn main() {
    let one = std::env::args().nth(1);
    let ports = aln_desktop_lib::serial::list_ports().expect("list ports");
    for p in &ports {
        println!("{}  {}  {}  serial={:?}  {:?}", p.name, p.usb, p.label, p.serial, p.family);
    }
    for p in ports.iter().filter(|p| one.as_deref().map_or(true, |o| o == p.name)) {
        match aln_desktop_lib::serial::read_node(&p.name) {
            Ok(r) => {
                if one.is_some() { println!("--- raw\n{}---", r.raw); }
                println!("{} read in {} ms: {}", p.name, r.millis, serde_json::to_string_pretty(&r.node).unwrap());
            }
            Err(e) => println!("{}: {e}", p.name),
        }
    }
}
