//! Reach a node over Bluetooth: the Nordic UART service the firmware offers (`include/ble_compat.h`
//! on ESP32, Bluefruit's BLEUart on nRF52).
//!
//! What the firmware expects (`ble_poll` in `src/main.cpp`):
//! - Every characteristic needs an encrypted, PIN-authenticated link. The node shows no PIN; the
//!   computer must enter the node's 6-digit PIN while pairing ("passkey entry").
//! - The same characteristic carries the console, HDLC tunnel frames and, in RNode mode, KISS
//!   frames. Plain text lines ending in '\n' are console commands, and their output comes back as
//!   notifications. In RNode mode this holds until the first 0xC0 of the connection, so the app
//!   sends only text and never the USB escape bytes.
//! - The node takes one Bluetooth connection: while the app is connected, a phone cannot be.
//! - Nodes advertise as "RLM-<name>" or "RLM-<first 8 hex of the id>" ("ALN-" up to firmware
//!   0.20), and in RNode mode as
//!   "RNode <name>" or "RNode <first 4 hex>" (`lib/mesh/ble_name.h`). A stock RNode uses the
//!   same prefix: only a reply to `info` shows that a device is a mesh node.
//!
//! Pairing: on Windows the app pairs itself with the PIN the operator types (WinRT custom
//! pairing). macOS asks for the PIN in its own dialog when the link first needs encryption.
//! Linux needs a BlueZ agent, which is not built yet.

use btleplug::api::{Central, CentralEvent, Manager as _, Peripheral as _, ScanFilter, WriteType};
use btleplug::platform::{Adapter, Manager, Peripheral};
use futures::StreamExt;
use serde::Serialize;
use std::time::{Duration, Instant};
use uuid::Uuid;

use crate::console;
use crate::serial::NodeRead;

const NUS_RX: Uuid = Uuid::from_u128(0x6E400002_B5A3_F393_E0A9_E50E24DCCA9E); // we write
const NUS_TX: Uuid = Uuid::from_u128(0x6E400003_B5A3_F393_E0A9_E50E24DCCA9E); // node notifies

#[derive(Serialize, Clone, Debug)]
pub struct BleNode {
    /// Bluetooth address "AA:BB:CC:DD:EE:FF". Not the node id; the id comes from `info`.
    pub address: String,
    pub name: String,
    pub rssi: Option<i16>,
    /// Paired with this computer already (Windows only; None where unknown)
    pub paired: Option<bool>,
}

fn e<E: std::fmt::Display>(x: E) -> String {
    x.to_string()
}

async fn adapter() -> Result<Adapter, String> {
    let m = Manager::new().await.map_err(|x| format!("Bluetooth is not available: {x}"))?;
    m.adapters()
        .await
        .map_err(e)?
        .into_iter()
        .next()
        .ok_or_else(|| "This computer has no Bluetooth adapter, or it is switched off".to_string())
}

/// Look for nodes for `secs` seconds.
pub async fn scan(secs: u64) -> Result<Vec<BleNode>, String> {
    let a = adapter().await?;
    a.start_scan(ScanFilter::default()).await.map_err(e)?;
    tokio::time::sleep(Duration::from_secs(secs)).await;
    let _ = a.stop_scan().await;
    let mut out = Vec::new();
    for p in a.peripherals().await.map_err(e)? {
        let Ok(Some(pr)) = p.properties().await else { continue };
        let Some(name) = pr.local_name.filter(|n| n.starts_with("RLM-") || n.starts_with("ALN-") || n.starts_with("RNode ")) else { continue };
        let address = pr.address.to_string();
        out.push(BleNode { paired: paired(&address).await, address, name, rssi: pr.rssi });
    }
    out.sort_by_key(|n| -(n.rssi.unwrap_or(-200) as i32));
    Ok(out)
}

async fn find(a: &Adapter, address: &str, secs: u64) -> Result<Peripheral, String> {
    let want = address.to_ascii_uppercase();
    async fn look(ps: Vec<Peripheral>, want: &str) -> Option<Peripheral> {
        for p in ps {
            if let Ok(Some(pr)) = p.properties().await {
                if pr.address.to_string().to_ascii_uppercase() == want {
                    return Some(p);
                }
            }
        }
        None
    }
    if let Some(p) = look(a.peripherals().await.map_err(e)?, &want).await {
        return Ok(p);
    }
    let mut ev = a.events().await.map_err(e)?;
    a.start_scan(ScanFilter::default()).await.map_err(e)?;
    let end = Instant::now() + Duration::from_secs(secs);
    let mut found = None;
    while found.is_none() && Instant::now() < end {
        if let Ok(Some(CentralEvent::DeviceDiscovered(_))) = tokio::time::timeout(Duration::from_millis(500), ev.next()).await {
            found = look(a.peripherals().await.map_err(e)?, &want).await;
        }
    }
    let _ = a.stop_scan().await;
    found.ok_or_else(|| format!("No node at {address} in range. Is its Bluetooth on (`ble on`)?"))
}

/// Read `info` and `rf` over Bluetooth, the same as over USB. Pairs first when `pin` is given
/// and the node is not paired yet.
pub async fn read_node(address: &str, pin: Option<&str>) -> Result<NodeRead, String> {
    let t0 = Instant::now();
    if let Some(pin) = pin {
        pair(address, pin).await?;
    }
    let a = adapter().await?;
    let p = find(&a, address, 15).await?;
    let mut tries = 0;
    loop {
        match p.connect().await {
            Ok(()) => break,
            Err(x) if tries < 2 => {
                tries += 1;
                let _ = x;
                tokio::time::sleep(Duration::from_millis(800)).await;
            }
            Err(x) => return Err(format!("Couldn't connect: {x}. Is a phone connected to it?")),
        }
    }
    let r = session(&p).await;
    let _ = p.disconnect().await;
    let raw = r?;
    Ok(NodeRead { port: address.into(), node: console::parse(&raw), raw, millis: t0.elapsed().as_millis() as u64 })
}

async fn session(p: &Peripheral) -> Result<String, String> {
    p.discover_services().await.map_err(e)?;
    let chars = p.characteristics();
    let rx = chars.iter().find(|c| c.uuid == NUS_RX).ok_or("The node offers no console service")?.clone();
    let tx = chars.iter().find(|c| c.uuid == NUS_TX).ok_or("The node offers no console service")?.clone();
    p.subscribe(&tx).await.map_err(|x| {
        format!("The node refused the connection ({x}). It needs pairing with its PIN.")
    })?;
    let mut notes = p.notifications().await.map_err(e)?;
    let mut raw = Vec::new();
    for cmd in ["info\n", "rf\n"] {
        p.write(&rx, cmd.as_bytes(), WriteType::WithResponse).await.map_err(|x| {
            format!("The node refused the command ({x}). It needs pairing with its PIN.")
        })?;
        // collect until the node has been quiet for 800 ms, at most 5 s
        let end = Instant::now() + Duration::from_secs(5);
        while Instant::now() < end {
            match tokio::time::timeout(Duration::from_millis(800), notes.next()).await {
                Ok(Some(n)) if n.uuid == NUS_TX => raw.extend_from_slice(&n.value),
                Ok(Some(_)) => {}
                _ => break,
            }
        }
    }
    let _ = p.unsubscribe(&tx).await;
    Ok(String::from_utf8_lossy(&raw).into_owned())
}

#[cfg(windows)]
mod win {
    use windows::core::HSTRING;
    use windows::Devices::Bluetooth::BluetoothLEDevice;
    use windows::Devices::Enumeration::{
        DeviceInformationCustomPairing, DevicePairingKinds, DevicePairingProtectionLevel,
        DevicePairingRequestedEventArgs, DevicePairingResultStatus,
    };
    use windows::Foundation::TypedEventHandler;

    pub fn addr(a: &str) -> Result<u64, String> {
        u64::from_str_radix(&a.replace(':', ""), 16).map_err(|_| format!("Not a Bluetooth address: {a}"))
    }

    fn device(a: &str) -> Result<BluetoothLEDevice, String> {
        BluetoothLEDevice::FromBluetoothAddressAsync(addr(a)?)
            .and_then(|op| op.join())
            .map_err(|x| format!("Windows could not find {a}: {x}"))
    }

    pub fn paired(a: &str) -> Option<bool> {
        device(a).ok()?.DeviceInformation().ok()?.Pairing().ok()?.IsPaired().ok()
    }

    /// Pair with passkey entry, supplying `pin`. Ok if paired already.
    pub fn pair(a: &str, pin: &str) -> Result<(), String> {
        let info = device(a)?.DeviceInformation().map_err(super::e)?;
        let pairing = info.Pairing().map_err(super::e)?;
        if pairing.IsPaired().unwrap_or(false) {
            return Ok(());
        }
        let custom = pairing.Custom().map_err(super::e)?;
        let pin = HSTRING::from(pin);
        let token = custom
            .PairingRequested(&TypedEventHandler::<DeviceInformationCustomPairing, DevicePairingRequestedEventArgs>::new(
                move |_, args| {
                    if let Some(args) = args.as_ref() {
                        let kind = args.PairingKind()?;
                        if kind == DevicePairingKinds::ProvidePin {
                            args.AcceptWithPin(&pin)?;
                        } else {
                            args.Accept()?;
                        }
                    }
                    Ok(())
                },
            ))
            .map_err(super::e)?;
        let kinds = DevicePairingKinds::ProvidePin | DevicePairingKinds::ConfirmOnly | DevicePairingKinds::ConfirmPinMatch;
        let res = custom
            .PairWithProtectionLevelAsync(kinds, DevicePairingProtectionLevel::EncryptionAndAuthentication)
            .and_then(|op| op.join());
        let _ = custom.RemovePairingRequested(token);
        let status = res.map_err(super::e)?.Status().map_err(super::e)?;
        match status {
            DevicePairingResultStatus::Paired | DevicePairingResultStatus::AlreadyPaired => Ok(()),
            DevicePairingResultStatus::AuthenticationFailure | DevicePairingResultStatus::Failed => {
                Err("Pairing failed. Check the PIN (on the node: `ble` over USB).".into())
            }
            DevicePairingResultStatus::AuthenticationTimeout => Err("Pairing timed out.".into()),
            s => Err(format!("Pairing failed ({})", s.0)),
        }
    }

    pub fn unpair(a: &str) -> Result<(), String> {
        let pairing = device(a)?.DeviceInformation().map_err(super::e)?.Pairing().map_err(super::e)?;
        if !pairing.IsPaired().unwrap_or(false) {
            return Ok(());
        }
        pairing.UnpairAsync().and_then(|op| op.join()).map_err(super::e)?;
        Ok(())
    }
}

async fn paired(address: &str) -> Option<bool> {
    #[cfg(windows)]
    {
        let a = address.to_string();
        return tokio::task::spawn_blocking(move || win::paired(&a)).await.ok().flatten();
    }
    #[cfg(not(windows))]
    {
        let _ = address;
        None
    }
}

/// Pair with the node's PIN. Windows only for now; elsewhere the system asks for the PIN itself
/// (macOS) or pairing must be done in the system settings first (Linux).
pub async fn pair(address: &str, pin: &str) -> Result<(), String> {
    if pin.len() != 6 || !pin.bytes().all(|b| b.is_ascii_digit()) {
        return Err("The PIN is 6 digits".into());
    }
    #[cfg(windows)]
    {
        let (a, p) = (address.to_string(), pin.to_string());
        return tokio::task::spawn_blocking(move || win::pair(&a, &p)).await.map_err(e)?;
    }
    #[cfg(not(windows))]
    {
        let _ = address;
        Ok(())
    }
}

/// Forget the pairing on this computer (Windows only). The node keeps its side until its bonds
/// are cleared (`ble unbond` over USB).
pub async fn unpair(address: &str) -> Result<(), String> {
    #[cfg(windows)]
    {
        let a = address.to_string();
        return tokio::task::spawn_blocking(move || win::unpair(&a)).await.map_err(e)?;
    }
    #[cfg(not(windows))]
    {
        let _ = address;
        Err("Remove the node in this computer's Bluetooth settings".into())
    }
}

/// A node's console over Bluetooth, held open for the gateway. Owns a small runtime, so it can
/// be used from a plain thread.
pub struct BleConn {
    rt: tokio::runtime::Runtime,
    /// kept for the whole session: on Windows, dropping it broke the next write
    _adapter: Adapter,
    p: Peripheral,
    rx_char: btleplug::api::Characteristic,
    incoming: std::sync::mpsc::Receiver<Vec<u8>>,
    address: String,
    checked: Instant,
}

/// Connect (pairing first when a PIN is given) and subscribe to the console.
pub fn open_conn(address: &str, pin: Option<&str>) -> Result<BleConn, String> {
    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(1).enable_all().build().map_err(e)?;
    let (a, p, rx_char, incoming) = rt.block_on(async {
        if let Some(pin) = pin {
            pair(address, pin).await?;
        }
        let a = adapter().await?;
        let p = find(&a, address, 15).await?;
        let mut tries = 0;
        while let Err(x) = p.connect().await {
            tries += 1;
            if tries > 2 {
                return Err(format!("Couldn't connect: {x}. Is a phone connected to it?"));
            }
            tokio::time::sleep(Duration::from_millis(800)).await;
        }
        p.discover_services().await.map_err(e)?;
        let chars = p.characteristics();
        let rx = chars.iter().find(|c| c.uuid == NUS_RX).ok_or("The node offers no console service")?.clone();
        let tx = chars.iter().find(|c| c.uuid == NUS_TX).ok_or("The node offers no console service")?.clone();
        p.subscribe(&tx)
            .await
            .map_err(|x| format!("The node refused the connection ({x}). It needs pairing with its PIN."))?;
        let mut notes = p.notifications().await.map_err(e)?;
        let (send, recv) = std::sync::mpsc::channel();
        tokio::spawn(async move {
            while let Some(n) = notes.next().await {
                if n.uuid == NUS_TX && send.send(n.value).is_err() {
                    break;
                }
            }
        });
        Ok::<_, String>((a, p, rx, recv))
    })?;
    Ok(BleConn { rt, _adapter: a, p, rx_char, incoming, address: address.to_string(), checked: Instant::now() })
}

impl crate::serial::Conn for BleConn {
    fn write(&mut self, bytes: &[u8]) -> Result<(), String> {
        // 20-byte pieces fit any link; the node joins them into lines
        for chunk in bytes.chunks(20) {
            if let Err(first) = self.rt.block_on(self.p.write(&self.rx_char, chunk, WriteType::WithResponse)) {
                std::thread::sleep(Duration::from_millis(500));
                self.rt
                    .block_on(self.p.write(&self.rx_char, chunk, WriteType::WithResponse))
                    .map_err(|x| format!("Lost the Bluetooth connection: {x} (first try: {first})"))?;
            }
        }
        Ok(())
    }
    fn read(&mut self, out: &mut Vec<u8>, wait: Duration) -> Result<(), String> {
        let end = Instant::now() + wait;
        loop {
            let left = end.saturating_duration_since(Instant::now());
            match self.incoming.recv_timeout(left.max(Duration::from_millis(1))) {
                Ok(v) => out.extend_from_slice(&v),
                Err(std::sync::mpsc::RecvTimeoutError::Timeout) => break,
                Err(_) => return Err("Lost the Bluetooth connection".into()),
            }
            if Instant::now() >= end {
                break;
            }
        }
        if self.checked.elapsed() > Duration::from_secs(5) {
            self.checked = Instant::now();
            if !self.rt.block_on(self.p.is_connected()).unwrap_or(false) {
                return Err("Lost the Bluetooth connection".into());
            }
        }
        Ok(())
    }
    fn label(&self) -> String {
        format!("Bluetooth {}", self.address)
    }
}

impl Drop for BleConn {
    fn drop(&mut self) {
        let _ = self.rt.block_on(self.p.disconnect());
    }
}
