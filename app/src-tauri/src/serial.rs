//! Find mesh nodes on USB serial ports and read them.
//!
//! Opening a port safely matters more than anything else here:
//! - ESP32 boards reset when RTS is high while DTR is low (the auto-reset wiring, and the same
//!   logic in the ESP32-S3's own USB port), and start their bootloader when DTR is high while
//!   the chip resets. Linux raises both lines whenever a port is opened, so RTS must come down
//!   first, then DTR: lowering DTR first leaves "RTS alone high" for a moment, a reset. That is
//!   how BigRedNode restarted on 2026-12-18. Windows does not raise them.
//! - The nRF52 boards' USB console only sends while DTR is high (the host side "connected").
//! - A companion in RNode mode treats bytes as KISS frames. `C0 FF C0 0A` takes it back to the
//!   console; it returns to RNode mode by itself once the port has been closed for 1.5 s. Its
//!   phone connection pauses meanwhile, so the port is held for as short a time as possible.
//! - Never open at 1200 baud: on nRF52 boards that is the request to enter the bootloader.

use serde::Serialize;
use std::io::{ErrorKind, Read, Write};
use std::time::{Duration, Instant};

use crate::console::{self, NodeInfo};

#[derive(Serialize, Clone, Debug, PartialEq)]
pub struct PortInfo {
    pub name: String,
    pub label: String,
    /// USB vendor and product id, "239a:00b3"
    pub usb: String,
    /// USB serial number, when the chip has one. Stable for the board; the port name is not.
    pub serial: Option<String>,
    /// Which kind of board the USB chip suggests
    pub family: Family,
}

#[derive(Serialize, Clone, Copy, Debug, PartialEq)]
#[serde(rename_all = "lowercase")]
pub enum Family {
    /// nRF52840 with native USB (Adafruit / Seeed / RAK bootloaders)
    Nrf52,
    /// ESP32 with native USB, or an ESP32 behind a USB serial chip
    Esp32,
}

/// The board families the firmware supports, by USB vendor id. Anything else is not offered.
fn family(vid: u16) -> Option<Family> {
    match vid {
        0x239a | 0x2886 => Some(Family::Nrf52), // Adafruit (Pro Micro, RAK), Seeed (XIAO nRF52)
        0x303a => Some(Family::Esp32),          // Espressif native USB (XIAO ESP32-S3, Heltec V4)
        0x1a86 | 0x10c4 => Some(Family::Esp32), // CH340/CH9102, CP210x (LilyGo T-LoRa)
        _ => None,
    }
}

pub fn list_ports() -> Result<Vec<PortInfo>, String> {
    let ports = serialport::available_ports().map_err(|e| e.to_string())?;
    Ok(ports
        .into_iter()
        .filter_map(|p| match &p.port_type {
            serialport::SerialPortType::UsbPort(u) => {
                let fam = family(u.vid)?;
                Some(PortInfo {
                    label: u.product.clone().unwrap_or_else(|| "USB serial".into()),
                    usb: format!("{:04x}:{:04x}", u.vid, u.pid),
                    serial: u.serial_number.clone(),
                    family: fam,
                    name: p.port_name,
                })
            }
            _ => None,
        })
        .collect())
}

pub(crate) struct Link {
    port: Box<dyn serialport::SerialPort>,
    fam: Family,
}

/// ESP32 native USB (firmware up to 0.20.0-7) keeps 256 bytes and drops the rest of a longer
/// line while the node is busy, so long lines go to ESP32 boards in pieces with a pause.
const PIECE: usize = 128;
const PIECE_GAP: Duration = Duration::from_millis(25);

impl Link {
    pub(crate) fn open(name: &str, fam: Family) -> Result<Self, String> {
        // No dtr_on_open: the crate would set DTR before we can lower RTS
        let mut port = serialport::new(name, 115_200)
            .timeout(Duration::from_millis(50))
            .open()
            .map_err(|e| format!("Couldn't open {name}: {e}. Is another program using it?"))?;
        port.write_request_to_send(false).map_err(|e| e.to_string())?;
        port.write_data_terminal_ready(fam == Family::Nrf52).map_err(|e| e.to_string())?;
        Ok(Link { port, fam })
    }

    fn write(&mut self, bytes: &[u8]) -> Result<(), String> {
        if self.fam != Family::Esp32 {
            return self.write_whole(bytes);
        }
        for (i, piece) in bytes.chunks(PIECE).enumerate() {
            if i > 0 {
                std::thread::sleep(PIECE_GAP);
            }
            self.write_whole(piece)?;
        }
        Ok(())
    }

    fn write_whole(&mut self, bytes: &[u8]) -> Result<(), String> {
        // The port's timeout is short, for reading. A node busy for longer than that takes a long
        // line in pieces, which is not a lost connection: keep on for up to 3 s without progress.
        let mut left = bytes;
        let mut last = Instant::now();
        while !left.is_empty() {
            match self.port.write(left) {
                Ok(n) if n > 0 => {
                    left = &left[n..];
                    last = Instant::now();
                }
                Ok(_) => {}
                Err(e) if matches!(e.kind(), ErrorKind::TimedOut | ErrorKind::Interrupted | ErrorKind::WouldBlock) => {}
                Err(e) => return Err(format!("Could not send to the node: {e}")),
            }
            if !left.is_empty() && last.elapsed() > Duration::from_secs(3) {
                return Err("The node stopped taking data over USB".into());
            }
        }
        self.port.flush().map_err(|e| e.to_string())
    }

    /// Read until nothing has arrived for `quiet`, or `max` has passed.
    fn drain(&mut self, quiet: Duration, max: Duration) -> Vec<u8> {
        let start = Instant::now();
        let mut last = Instant::now();
        let mut out = Vec::new();
        let mut buf = [0u8; 1024];
        while start.elapsed() < max && last.elapsed() < quiet {
            match self.port.read(&mut buf) {
                Ok(n) if n > 0 => {
                    out.extend_from_slice(&buf[..n]);
                    last = Instant::now();
                }
                Ok(_) => {}
                Err(e) if e.kind() == ErrorKind::TimedOut => {}
                Err(_) => break,
            }
        }
        out
    }

    fn command(&mut self, line: &str) -> Result<String, String> {
        self.write(format!("{line}\r\n").as_bytes())?;
        let out = self.drain(Duration::from_millis(700), Duration::from_secs(4));
        Ok(String::from_utf8_lossy(&out).into_owned())
    }
}

/// What a read returned: the parsed node, and the raw text for when parsing fails.
#[derive(Serialize)]
pub struct NodeRead {
    pub port: String,
    pub node: Option<NodeInfo>,
    pub raw: String,
    pub millis: u64,
}

/// Open the port, leave RNode mode, run each command, close. Returns the console text.
pub fn run_commands(port: &str, cmds: &[&str]) -> Result<String, String> {
    let fam = list_ports()?
        .into_iter()
        .find(|p| p.name == port)
        .map(|p| p.family)
        .ok_or_else(|| format!("{port} is not a supported board, or it was unplugged"))?;
    let mut link = Link::open(port, fam)?;
    let _ = link.drain(Duration::from_millis(300), Duration::from_millis(600));
    link.write(&[0xC0, 0xFF, 0xC0, 0x0A])?;
    let _ = link.drain(Duration::from_millis(400), Duration::from_secs(1));
    let mut out = String::new();
    for c in cmds {
        out.push_str(&link.command(c)?);
    }
    Ok(out)
}

/// Open the port, take the node out of RNode mode if it is in it, read `info` and `rf`,
/// close. Takes about three seconds.
pub fn read_node(port: &str) -> Result<NodeRead, String> {
    let fam = list_ports()?
        .into_iter()
        .find(|p| p.name == port)
        .map(|p| p.family)
        .ok_or_else(|| format!("{port} is not a supported board, or it was unplugged"))?;
    let t0 = Instant::now();
    let mut link = Link::open(port, fam)?;
    // let a board that did reset on open finish starting; harmless otherwise
    let _ = link.drain(Duration::from_millis(300), Duration::from_millis(600));
    link.write(&[0xC0, 0xFF, 0xC0, 0x0A])?;
    let _ = link.drain(Duration::from_millis(400), Duration::from_secs(1));
    let mut raw = link.command("info")?;
    raw.push_str(&link.command("rf")?);
    drop(link);
    Ok(NodeRead { port: port.into(), node: console::parse(&raw), raw, millis: t0.elapsed().as_millis() as u64 })
}

/// A node's console, over USB or Bluetooth, held open for as long as the gateway runs.
pub trait Conn: Send {
    fn write(&mut self, bytes: &[u8]) -> Result<(), String>;
    /// Append whatever arrives within `wait`. Err when the node is gone (unplugged, out of range).
    fn read(&mut self, out: &mut Vec<u8>, wait: Duration) -> Result<(), String>;
    /// How it is connected, for people: "USB COM31", "Bluetooth AA:BB:…"
    fn label(&self) -> String;
}

pub struct UsbConn {
    link: Link,
    name: String,
}

/// Open a node's USB console and leave RNode mode. RNode mode stays paused while the port is
/// open and being read (ESP32 native USB: while the host reads; boards with a USB serial chip:
/// for 30 s after the host last sent a byte, so the gateway sends something more often).
pub fn open_usb(port: &str) -> Result<UsbConn, String> {
    let fam = list_ports()?
        .into_iter()
        .find(|p| p.name == port)
        .map(|p| p.family)
        .ok_or_else(|| format!("{port} is not a supported board, or it was unplugged"))?;
    let mut link = Link::open(port, fam)?;
    let _ = link.drain(Duration::from_millis(300), Duration::from_millis(600));
    link.write(&[0xC0, 0xFF, 0xC0, 0x0A])?;
    Ok(UsbConn { link, name: port.to_string() })
}

impl Conn for UsbConn {
    fn write(&mut self, bytes: &[u8]) -> Result<(), String> {
        self.link.write(bytes)
    }
    fn read(&mut self, out: &mut Vec<u8>, wait: Duration) -> Result<(), String> {
        let end = Instant::now() + wait;
        let mut buf = [0u8; 1024];
        loop {
            match self.link.port.read(&mut buf) {
                Ok(n) if n > 0 => out.extend_from_slice(&buf[..n]),
                Ok(_) => {}
                Err(e) if e.kind() == ErrorKind::TimedOut => {}
                Err(e) => return Err(format!("Lost the USB connection: {e}")),
            }
            if Instant::now() >= end {
                return Ok(());
            }
        }
    }
    fn label(&self) -> String {
        format!("USB {}", self.name)
    }
}
