//! Tell the interface when a supported board is plugged in or unplugged.

use std::time::Duration;
use tauri::{AppHandle, Emitter};

pub fn start(app: AppHandle) {
    std::thread::spawn(move || {
        let mut last = crate::serial::list_ports().unwrap_or_default();
        loop {
            std::thread::sleep(Duration::from_secs(2));
            let now = crate::serial::list_ports().unwrap_or_default();
            if now != last {
                let _ = app.emit("ports-changed", &now);
                last = now;
            }
        }
    });
}
