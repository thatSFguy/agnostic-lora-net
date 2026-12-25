//! agnostic-LoRa-Net desktop app: set up and look after the nodes of a mesh.
//! The interface is `app/ui/index.html`; this is the native side: USB serial, Bluetooth, the
//! read-only gateway and its history.

pub mod ble;
pub mod console;
pub mod db;
pub mod fwup;
pub mod gateway;
pub mod install;
pub mod keystore;
pub mod sign;
pub mod serial;
mod tiles;
mod watch;

use std::sync::{Arc, Mutex};
use tauri::{Emitter, Manager, State};

struct AppState {
    db: Arc<Mutex<rusqlite::Connection>>,
    gw: Mutex<Option<gateway::Gateway>>,
    /// The controller key, when one is loaded
    ks: Arc<Mutex<Option<keystore::KeyStore>>>,
    /// Its public half, for the gateway's snapshots
    key_pub: Arc<Mutex<Option<String>>>,
    dir: std::path::PathBuf,
    tile_cache: std::path::PathBuf,
}

fn err<E: std::fmt::Display>(e: E) -> String {
    e.to_string()
}

#[tauri::command]
fn list_ports() -> Result<Vec<serial::PortInfo>, String> {
    serial::list_ports()
}

/// Read one node over USB (blocking serial work runs off the UI thread)
#[tauri::command]
async fn read_node(port: String) -> Result<serial::NodeRead, String> {
    tauri::async_runtime::spawn_blocking(move || serial::read_node(&port)).await.map_err(err)?
}

/// Look for nodes over Bluetooth
#[tauri::command]
async fn ble_scan(secs: Option<u64>) -> Result<Vec<ble::BleNode>, String> {
    ble::scan(secs.unwrap_or(6)).await
}

/// Read one node over Bluetooth; pairs first when a PIN is given
#[tauri::command]
async fn ble_read_node(address: String, pin: Option<String>) -> Result<serial::NodeRead, String> {
    ble::read_node(&address, pin.as_deref()).await
}

#[tauri::command]
async fn ble_unpair(address: String) -> Result<(), String> {
    ble::unpair(&address).await
}

// ---- Gateway ----

fn start_gateway(app: tauri::AppHandle, st: &AppState, conn: Box<dyn serial::Conn>) {
    if let Some(old) = st.gw.lock().unwrap().take() {
        old.stop();
    }
    let known = gateway::from_history(&st.db.lock().unwrap());
    let ks = st.ks.clone();
    let acl: gateway::Acl = Arc::new(move |v: &gateway::NodeView| {
        let ks = ks.lock().unwrap();
        let Some(ks) = ks.as_ref() else { return String::new() };
        if v.is_gateway {
            "allowed".into()
        } else if v.verified && (v.pub_hex.as_deref().is_some_and(|p| ks.allowed(p)) || ks.allowed_id(&v.id)) {
            "allowed".into() // an id is the hash of the key: approving one approves the other
        } else if v.verified {
            "pending".into()
        } else if ks.allowed_id(&v.id) {
            "allowed_id".into()
        } else {
            "unverified".into()
        }
    });
    let (ks, db) = (st.ks.clone(), st.db.clone());
    let keeper: gateway::Keeper = Arc::new(move |id: &str, dbm: i32| {
        let target = sign::parse_id(id).ok()?;
        let mut ks = ks.lock().unwrap();
        let ks = ks.as_mut()?;
        let counter = ks.next().ok()?;
        let msg = sign::power(&target, dbm, counter, ks.key()).ok()?;
        let value = format!("{dbm} dBm (kept)");
        let row = db::add_command(&db.lock().unwrap(), gateway::now(), id, "Transmit power", &value, counter).ok()?;
        Some((sign::ctrlsend(&msg), pending("Transmit power", &value, sign::CMD_POWER, counter, Some(dbm), true, row)))
    });
    let g = gateway::start(conn, st.db.clone(), known, acl, st.key_pub.clone(), keeper, move |snap| {
        let _ = app.emit("gateway", snap);
    });
    *st.gw.lock().unwrap() = Some(g);
}

fn pending(what: &str, value: &str, cmd: u8, counter: u32, dbm: Option<i32>, keep: bool, db_row: i64) -> gateway::Pending {
    gateway::Pending {
        what: what.into(),
        value: value.into(),
        cmd,
        counter,
        sent_ts: gateway::now(),
        flooded: false,
        dbm,
        keep,
        db_row,
    }
}

fn emit_state(app: &tauri::AppHandle, st: &AppState) {
    if let Some(g) = st.gw.lock().unwrap().as_ref() {
        let _ = app.emit("gateway", g.snapshot());
    }
}

// ---- Controller key ----

/// The public half of the loaded key, if any
#[tauri::command]
fn key_status(state: State<'_, AppState>) -> Option<String> {
    state.key_pub.lock().unwrap().clone()
}

/// Adopt a key from the text of a key file the operator picked
#[tauri::command]
fn key_import(app: tauri::AppHandle, state: State<'_, AppState>, text: String) -> Result<String, String> {
    let ks = keystore::KeyStore::import(&state.dir, &text)?;
    let p = ks.pub_hex();
    *state.ks.lock().unwrap() = Some(ks);
    *state.key_pub.lock().unwrap() = Some(p.clone());
    emit_state(&app, &state);
    Ok(p)
}

/// Remove the key from this computer
#[tauri::command]
fn key_forget(app: tauri::AppHandle, state: State<'_, AppState>) -> Result<(), String> {
    keystore::KeyStore::forget(&state.dir)?;
    *state.ks.lock().unwrap() = None;
    *state.key_pub.lock().unwrap() = None;
    emit_state(&app, &state);
    Ok(())
}

/// Allow (or stop allowing) commands to a node. One whose identity the gateway verified is
/// approved by its key; one it cannot verify (out of its direct range) by its id.
#[tauri::command]
fn node_approve(app: tauri::AppHandle, state: State<'_, AppState>, id: String, allow: bool) -> Result<(), String> {
    sign::parse_id(&id)?;
    let pub_hex = {
        let gw = state.gw.lock().unwrap();
        let s = gw.as_ref().ok_or("The gateway is not connected")?.snapshot();
        let v = s.nodes.get(&id).ok_or("Unknown node")?;
        if v.verified { v.pub_hex.clone() } else { None }
    };
    {
        let mut ks = state.ks.lock().unwrap();
        let ks = ks.as_mut().ok_or("Load the controller key first")?;
        match (allow, pub_hex) {
            (true, Some(p)) => ks.approve(&p)?,
            (true, None) => ks.approve_id(&id)?,
            (false, p) => {
                if let Some(p) = p {
                    ks.revoke(&p)?;
                }
                ks.revoke_id(&id)?;
            }
        }
    }
    emit_state(&app, &state);
    Ok(())
}

/// Send one signed command to one node. `what`: name, power, confirm, beacon, sleep, lowbatt,
/// loc, ble, reboot. `value` as the form gives it.
#[tauri::command]
fn node_command(app: tauri::AppHandle, state: State<'_, AppState>, id: String, what: String, value: serde_json::Value) -> Result<(), String> {
    let gw = state.gw.lock().unwrap();
    let g = gw.as_ref().ok_or("The gateway is not connected")?;
    g.check(&id)?;
    let target = sign::parse_id(&id)?;
    let s = |v: &serde_json::Value| v.as_str().map(str::trim).unwrap_or("").to_string();
    let n = |v: &serde_json::Value| v.as_i64().or_else(|| v.as_str().and_then(|x| x.trim().parse().ok()));
    let mut ks_guard = state.ks.lock().unwrap();
    let ks = ks_guard.as_mut().ok_or("Load the controller key first")?;
    // check the value before spending a counter
    enum Build { Set(u8, [u8; 32]), Power(i32), Confirm(i32), Ble(bool) }
    let (label, shown, build) = match what.as_str() {
        "name" => { let v = s(&value); ("Name", if v.is_empty() { "(none)".into() } else { v.clone() }, Build::Set(sign::SET_NAME, sign::name_value(&v)?)) }
        "power" => { let d = n(&value).ok_or("Power in dBm")? as i32; sign::power(&target, d, 0, ks.key())?; ("Transmit power", format!("{d} dBm"), Build::Power(d)) }
        "confirm" => { let d = n(&value).ok_or("Power in dBm")? as i32; ("Keep transmit power", format!("{d} dBm"), Build::Confirm(d)) }
        "beacon" => { let v = n(&value).unwrap_or(0) as u32; ("Beacon interval", if v == 0 { "automatic".into() } else { format!("{v} s") }, Build::Set(sign::SET_BEACON, sign::beacon_value(v)?)) }
        "sleep" => { let on = value.as_bool().unwrap_or(false); ("Sleep between radio events", if on { "on" } else { "off" }.into(), Build::Set(sign::SET_SLEEP, sign::bool_value(on))) }
        "lowbatt" => {
            let cut = n(&value["cutoff"]).unwrap_or(0) as u32;
            let res = n(&value["resume"]).unwrap_or(0) as u32;
            let shown = if cut == 0 { "off".into() } else if res == 0 { format!("{cut} mV") } else { format!("{cut} mV, resume {res} mV") };
            ("Low-battery cut-off", shown, Build::Set(sign::SET_LOWBATT, sign::lowbatt_value(cut, res)?))
        }
        "loc" => { let c = s(&value); ("Location", if c.is_empty() { "none".into() } else { c.to_ascii_uppercase() }, Build::Set(sign::SET_LOC, sign::loc_value(&c)?)) }
        "ble" => { let on = value.as_bool().unwrap_or(false); ("Bluetooth", if on { "on (restarts)" } else { "off (restarts)" }.into(), Build::Ble(on)) }
        "reboot" => ("Restart", "now".into(), Build::Set(sign::SET_REBOOT, [0; 32])),
        _ => return Err(format!("Unknown setting: {what}")),
    };
    let counter = ks.next()?;
    let (msg, cmd, dbm) = match build {
        Build::Set(k, v) => (sign::set(&target, k, v, counter, ks.key()), sign::CMD_SET, None),
        Build::Power(d) => (sign::power(&target, d, counter, ks.key())?, sign::CMD_POWER, Some(d)),
        Build::Confirm(d) => (sign::confirm(&target, d, counter, ks.key()), sign::CMD_CONFIRM, Some(d)),
        Build::Ble(on) => (sign::ble(&target, on, counter, ks.key()), sign::CMD_BLE, None),
    };
    drop(ks_guard);
    let row = db::add_command(&state.db.lock().unwrap(), gateway::now(), &id, label, &shown, counter)?;
    g.send_command(&id, sign::ctrlsend(&msg), pending(label, &shown, cmd, counter, dbm, false, row))?;
    let _ = app.emit("gateway", g.snapshot());
    Ok(())
}

// ---- Firmware update by radio ----

/// Where the board images come from: the web flasher's copies of the newest build
const FW_BASE: &str = "https://thatsfguy.github.io/agnostic-lora-net/fw/";
const FW_AGENT: &str = concat!("ALN-desktop/", env!("CARGO_PKG_VERSION"), " (desktop app; firmware update)");

fn fw_get(name: &str, limit: u64) -> Result<Vec<u8>, String> {
    ureq::get(&format!("{FW_BASE}{name}"))
        .header("User-Agent", FW_AGENT)
        .call()
        .and_then(|mut r| r.body_mut().with_config().limit(limit).read_to_vec())
        .map_err(|e| format!("Could not download {name}: {e}"))
}

/// The version of the images on offer, for the screen
#[tauri::command]
async fn fw_version() -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(|| {
        let v = fw_get("version.txt", 200)?;
        Ok(String::from_utf8_lossy(&v).trim().to_string())
    })
    .await
    .map_err(err)?
}

/// Send an image to a node: a board's image from the web flasher (`board`, e.g.
/// "agn-rak-4631-nrf52840") or a file the operator picked (`file`, base64, named `label`).
#[tauri::command]
async fn fw_start(
    app: tauri::AppHandle,
    state: State<'_, AppState>,
    id: String,
    board: Option<String>,
    file: Option<String>,
    label: String,
) -> Result<(), String> {
    {
        let gw = state.gw.lock().unwrap();
        let g = gw.as_ref().ok_or("The gateway is not connected")?;
        let v = g.check(&id)?;
        if v.is_gateway {
            return Err("This node is the gateway: update it over USB with the web flasher".into());
        }
    }
    // the version is read with the image, and believed only if it is in it
    let (img, version) = match (file, board) {
        (Some(b64), _) => {
            use base64::Engine;
            base64::engine::general_purpose::STANDARD.decode(b64).map_err(|_| "The file could not be read").map(|i| (i, None))?
        }
        (None, Some(b)) => {
            if !b.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-') {
                return Err("Unknown board".into());
            }
            tauri::async_runtime::spawn_blocking(move || {
                let img = fw_get(&format!("{b}.app.bin"), fwup::MAX_IMAGE as u64 + 1)?;
                let v = fw_get("version.txt", 200).map(|v| String::from_utf8_lossy(&v).trim().to_string()).ok();
                let v = v.filter(|v| install::image_has(&img, v));
                Ok::<_, String>((img, v))
            })
            .await
            .map_err(err)??
        }
        _ => return Err("Pick a board or a file".into()),
    };
    let label = version.as_ref().map_or_else(|| label.clone(), |v| format!("{label} ({v})"));
    fwup::check_image(&img)?;
    let hash = fwup::image_hash(&img);
    let gw = state.gw.lock().unwrap();
    let g = gw.as_ref().ok_or("The gateway is not connected")?;
    g.check(&id)?;
    let target = sign::parse_id(&id)?;
    let shown = format!("{label}, {} KB", img.len().div_ceil(1024));
    let (line, counter) = {
        let mut ks = state.ks.lock().unwrap();
        let ks = ks.as_mut().ok_or("Load the controller key first")?;
        let counter = ks.next()?;
        (sign::ctrlsend(&sign::set(&target, sign::SET_FW, fwup::manifest_value(img.len(), &hash), counter, ks.key())), counter)
    };
    let row = db::add_command(&state.db.lock().unwrap(), gateway::now(), &id, "Firmware image", &shown, counter)?;
    let t = fwup::Transfer::new(&id, label, version, img, hash, std::time::Instant::now(), gateway::now());
    g.fw_begin(t, line, pending("Firmware image", &shown, sign::CMD_SET, counter, None, false, row))?;
    let _ = app.emit("gateway", g.snapshot());
    Ok(())
}

#[tauri::command]
fn fw_stop(app: tauri::AppHandle, state: State<'_, AppState>) {
    if let Some(g) = state.gw.lock().unwrap().as_ref() {
        g.fw_stop();
        let _ = app.emit("gateway", g.snapshot());
    }
}

/// Install the image the node holds complete and checked; it restarts into it
#[tauri::command]
fn fw_install(app: tauri::AppHandle, state: State<'_, AppState>) -> Result<(), String> {
    let gw = state.gw.lock().unwrap();
    let g = gw.as_ref().ok_or("The gateway is not connected")?;
    let (id, hash) = g.fw_staged().ok_or("No image is ready to install")?;
    g.check(&id)?;
    let target = sign::parse_id(&id)?;
    let (line, counter) = {
        let mut ks = state.ks.lock().unwrap();
        let ks = ks.as_mut().ok_or("Load the controller key first")?;
        let counter = ks.next()?;
        (sign::ctrlsend(&sign::set(&target, sign::SET_FWGO, fwup::install_value(&hash), counter, ks.key())), counter)
    };
    let row = db::add_command(&state.db.lock().unwrap(), gateway::now(), &id, gateway::INSTALL, "restart into it", counter)?;
    g.fw_install(&id, line, pending(gateway::INSTALL, "restart into it", sign::CMD_SET, counter, None, false, row))?;
    let _ = app.emit("gateway", g.snapshot());
    Ok(())
}

/// Hold a node open over USB and see the mesh through it (read-only)
#[tauri::command]
async fn gateway_start_usb(app: tauri::AppHandle, state: State<'_, AppState>, port: String) -> Result<(), String> {
    if let Some(old) = state.gw.lock().unwrap().take() {
        old.stop();
        std::thread::sleep(std::time::Duration::from_millis(400));
    }
    let conn = tauri::async_runtime::spawn_blocking(move || serial::open_usb(&port)).await.map_err(err)??;
    start_gateway(app, &state, Box::new(conn));
    Ok(())
}

/// Hold a node open over Bluetooth; pairs first when a PIN is given
#[tauri::command]
async fn gateway_start_ble(app: tauri::AppHandle, state: State<'_, AppState>, address: String, pin: Option<String>) -> Result<(), String> {
    if let Some(old) = state.gw.lock().unwrap().take() {
        old.stop();
    }
    let conn = tauri::async_runtime::spawn_blocking(move || ble::open_conn(&address, pin.as_deref())).await.map_err(err)??;
    start_gateway(app, &state, Box::new(conn));
    Ok(())
}

#[tauri::command]
fn gateway_stop(state: State<'_, AppState>) {
    if let Some(g) = state.gw.lock().unwrap().take() {
        g.stop();
    }
}

/// The current view; with no gateway running, what the history knows
#[tauri::command]
fn gateway_state(state: State<'_, AppState>) -> gateway::Snapshot {
    match state.gw.lock().unwrap().as_ref() {
        Some(g) => g.snapshot(),
        None => gateway::Snapshot {
            nodes: gateway::from_history(&state.db.lock().unwrap()),
            now: gateway::now(),
            key_pub: state.key_pub.lock().unwrap().clone(),
            ..Default::default()
        },
    }
}

/// Ask this node for its status next (still within the airtime budget)
#[tauri::command]
fn gateway_ask(state: State<'_, AppState>, id: String) {
    if let Some(g) = state.gw.lock().unwrap().as_ref() {
        g.ask_now(&id);
    }
}

// ---- Map ----

/// Where the operator placed nodes on the map
#[tauri::command]
fn placed_list(state: State<'_, AppState>) -> Result<std::collections::BTreeMap<String, db::Placed>, String> {
    db::placed(&state.db.lock().unwrap())
}

/// Place a node on the map (kept in the app only), or with no position take it off
#[tauri::command]
fn place_node(state: State<'_, AppState>, id: String, lat: Option<f64>, lon: Option<f64>) -> Result<(), String> {
    let pos = match (lat, lon) {
        (Some(a), Some(o)) if (-90.0..=90.0).contains(&a) && (-180.0..=180.0).contains(&o) => Some((a, o)),
        (None, None) => None,
        _ => return Err("Not a position".into()),
    };
    db::place(&state.db.lock().unwrap(), &id, pos, gateway::now())
}

/// Street map tiles: only cached ones when `offline`
#[tauri::command]
fn tiles_offline(offline: bool) {
    tiles::OFFLINE.store(offline, std::sync::atomic::Ordering::Relaxed);
}

/// What the About window shows: this build, and where the app keeps its files
#[tauri::command]
fn app_info(state: State<'_, AppState>) -> serde_json::Value {
    serde_json::json!({
        "version": env!("CARGO_PKG_VERSION"),
        "commit": env!("ALN_COMMIT"),
        "data_dir": state.dir.display().to_string(),
        "tile_dir": state.tile_cache.display().to_string(),
    })
}

#[tauri::command]
fn tiles_stats(state: State<'_, AppState>) -> (u64, u64) {
    tiles::stats(&state.tile_cache)
}

#[tauri::command]
fn tiles_clear(state: State<'_, AppState>) -> Result<(), String> {
    match std::fs::remove_dir_all(&state.tile_cache) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e.to_string()),
        _ => Ok(()),
    }
}

pub fn run() {
    tauri::Builder::default()
        .register_asynchronous_uri_scheme_protocol("tiles", |ctx, request, responder| {
            let cache = ctx.app_handle().state::<AppState>().tile_cache.clone();
            std::thread::spawn(move || responder.respond(tiles::serve(cache, request)));
        })
        .setup(|app| {
            let dir = app.path().app_data_dir()?;
            std::fs::create_dir_all(&dir)?;
            let db = db::open(&dir.join("history.sqlite"))?;
            let ks = keystore::KeyStore::open(&dir).unwrap_or(None);
            let key_pub = ks.as_ref().map(|k| k.pub_hex());
            app.manage(AppState {
                db: Arc::new(Mutex::new(db)),
                gw: Mutex::new(None),
                ks: Arc::new(Mutex::new(ks)),
                key_pub: Arc::new(Mutex::new(key_pub)),
                dir: dir.clone(),
                tile_cache: app.path().app_cache_dir()?.join("tiles"),
            });
            watch::start(app.handle().clone());
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.set_title(&format!("agnostic-LoRa-Net {} ({})", env!("CARGO_PKG_VERSION"), env!("ALN_COMMIT")));
            }
            // `--gateway <port>`: start with that USB node as the gateway
            let args: Vec<String> = std::env::args().collect();
            if let Some(port) = args.iter().position(|a| a == "--gateway").and_then(|i| args.get(i + 1)).cloned() {
                let handle = app.handle().clone();
                std::thread::spawn(move || match serial::open_usb(&port) {
                    Ok(conn) => start_gateway(handle.clone(), &handle.state::<AppState>(), Box::new(conn)),
                    Err(e) => eprintln!("--gateway {port}: {e}"),
                });
            }
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            list_ports,
            read_node,
            ble_scan,
            ble_read_node,
            ble_unpair,
            gateway_start_usb,
            gateway_start_ble,
            gateway_stop,
            gateway_state,
            gateway_ask,
            key_status,
            key_import,
            key_forget,
            node_approve,
            node_command,
            fw_version,
            fw_start,
            fw_stop,
            fw_install,
            placed_list,
            place_node,
            tiles_offline,
            tiles_stats,
            app_info,
            tiles_clear
        ])
        .run(tauri::generate_context!())
        .expect("error while running the app");
}
