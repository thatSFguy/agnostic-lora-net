//! agnostic-LoRa-Net desktop app: set up and look after the nodes of a mesh.
//! The interface is `app/ui/index.html`; this is the native side (USB serial for now).

pub mod ble;
pub mod console;
pub mod serial;
mod watch;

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

pub fn run() {
    tauri::Builder::default()
        .setup(|app| {
            watch::start(app.handle().clone());
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![list_ports, read_node, ble_scan, ble_read_node, ble_unpair])
        .run(tauri::generate_context!())
        .expect("error while running the app");
}
