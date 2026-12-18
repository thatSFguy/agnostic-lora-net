//! Run console commands on a USB node with the app's own port handling:
//!   con <port> <command> [command...]
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let cmds: Vec<&str> = a[1..].iter().map(String::as_str).collect();
    match aln_desktop_lib::serial::run_commands(&a[0], &cmds) {
        Ok(t) => print!("{t}"),
        Err(e) => println!("ERROR: {e}"),
    }
}
