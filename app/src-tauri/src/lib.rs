//! agnostic-LoRa-Net desktop app: set up and look after the nodes of a mesh.
//! The interface is `app/ui/index.html`; this is the native side: USB serial, Bluetooth, the
//! read-only gateway and its history.

pub mod ble;
pub mod console;
pub mod db;
pub mod gateway;
pub mod serial;
mod watch;

use std::sync::{Arc, Mutex};
use tauri::{Emitter, Manager, State};

struct AppState {
    db: Arc<Mutex<rusqlite::Connection>>,
    gw: Mutex<Option<gateway::Gateway>>,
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
    let g = gateway::start(conn, st.db.clone(), known, move |snap| {
        let _ = app.emit("gateway", snap);
    });
    *st.gw.lock().unwrap() = Some(g);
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
        None => gateway::Snapshot { nodes: gateway::from_history(&state.db.lock().unwrap()), now: gateway::now(), ..Default::default() },
    }
}

/// Ask this node for its status next (still within the airtime budget)
#[tauri::command]
fn gateway_ask(state: State<'_, AppState>, id: String) {
    if let Some(g) = state.gw.lock().unwrap().as_ref() {
        g.ask_now(&id);
    }
}

pub fn run() {
    tauri::Builder::default()
        .setup(|app| {
            let dir = app.path().app_data_dir()?;
            std::fs::create_dir_all(&dir)?;
            let db = db::open(&dir.join("history.sqlite"))?;
            app.manage(AppState { db: Arc::new(Mutex::new(db)), gw: Mutex::new(None) });
            watch::start(app.handle().clone());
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
            gateway_ask
        ])
        .run(tauri::generate_context!())
        .expect("error while running the app");
}
