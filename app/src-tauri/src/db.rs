//! History: every status reply and battery report the gateway hears, with its time, in SQLite
//! (`history.sqlite` in the app's data folder). Health answers need a node's past, not one reading.

use rusqlite::{params, Connection};
use std::path::Path;

use crate::console::{BattReport, Neighbor, RemoteStatus};

pub fn open(path: &Path) -> Result<Connection, String> {
    let c = Connection::open(path).map_err(|e| e.to_string())?;
    c.execute_batch(
        "PRAGMA journal_mode=WAL;
         CREATE TABLE IF NOT EXISTS status (
           ts INTEGER NOT NULL, id TEXT NOT NULL, via TEXT NOT NULL,
           fw TEXT, up_min INTEGER, sf INTEGER, power_dbm INTEGER, batt_mv INTEGER, batt_pct INTEGER,
           role TEXT, ble INTEGER, name TEXT, cell TEXT);
         CREATE INDEX IF NOT EXISTS status_id_ts ON status(id, ts);
         -- one row per neighbour in a status reply, as the reporting node `src` sees `dst`:
         -- q_rx = how well src hears dst, q_tx = how well dst hears src (NULL = not hearing)
         CREATE TABLE IF NOT EXISTS link (
           ts INTEGER NOT NULL, src TEXT NOT NULL, dst TEXT NOT NULL,
           q_rx INTEGER, q_tx INTEGER, rssi INTEGER, snr INTEGER);
         CREATE INDEX IF NOT EXISTS link_src_ts ON link(src, ts);
         CREATE TABLE IF NOT EXISTS batt (
           ts INTEGER NOT NULL, id TEXT NOT NULL, mv INTEGER, pct INTEGER, age_s INTEGER NOT NULL);
         CREATE INDEX IF NOT EXISTS batt_id_ts ON batt(id, ts);
         -- every signed command sent from here, and what came of it
         CREATE TABLE IF NOT EXISTS command (
           ts INTEGER NOT NULL, id TEXT NOT NULL, what TEXT NOT NULL, value TEXT NOT NULL,
           counter INTEGER NOT NULL, result TEXT, result_ts INTEGER);
         -- where the operator put a node on the map: kept in the app only, never sent
         CREATE TABLE IF NOT EXISTS placed (
           id TEXT PRIMARY KEY, lat REAL NOT NULL, lon REAL NOT NULL, ts INTEGER NOT NULL);",
    )
    .map_err(|e| e.to_string())?;
    Ok(c)
}

/// `via`: "air" for a reply heard through the gateway, "local" for the gateway node itself.
pub fn add_status(c: &Connection, ts: u64, via: &str, s: &RemoteStatus) -> Result<(), String> {
    let tx = c.unchecked_transaction().map_err(|e| e.to_string())?;
    tx.execute(
        "INSERT INTO status (ts,id,via,fw,up_min,sf,power_dbm,batt_mv,batt_pct,role,ble,name,cell)
         VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13)",
        params![ts as i64, s.id, via, s.fw, s.up_min, s.sf, s.power_dbm, s.batt_mv, s.batt_pct, s.role, s.ble, s.name, s.cell],
    )
    .map_err(|e| e.to_string())?;
    for n in &s.nbrs {
        tx.execute(
            "INSERT INTO link (ts,src,dst,q_rx,q_tx,rssi,snr) VALUES (?1,?2,?3,?4,?5,?6,?7)",
            params![ts as i64, s.id, n.id, n.q_rx, n.q_tx, n.rssi, n.snr],
        )
        .map_err(|e| e.to_string())?;
    }
    tx.commit().map_err(|e| e.to_string())
}

pub fn add_batt(c: &Connection, ts: u64, b: &BattReport) -> Result<(), String> {
    c.execute(
        "INSERT INTO batt (ts,id,mv,pct,age_s) VALUES (?1,?2,?3,?4,?5)",
        params![ts as i64, b.id, b.mv, b.pct, b.age_s],
    )
    .map(|_| ())
    .map_err(|e| e.to_string())
}

pub fn add_command(c: &Connection, ts: u64, id: &str, what: &str, value: &str, counter: u32) -> Result<i64, String> {
    c.execute(
        "INSERT INTO command (ts,id,what,value,counter) VALUES (?1,?2,?3,?4,?5)",
        params![ts as i64, id, what, value, counter],
    )
    .map_err(|e| e.to_string())?;
    Ok(c.last_insert_rowid())
}

pub fn finish_command(c: &Connection, row: i64, ts: u64, result: &str) -> Result<(), String> {
    c.execute("UPDATE command SET result = ?1, result_ts = ?2 WHERE rowid = ?3", params![result, ts as i64, row])
        .map(|_| ())
        .map_err(|e| e.to_string())
}

#[derive(serde::Serialize, Clone, Debug)]
pub struct Placed {
    pub lat: f64,
    pub lon: f64,
    pub ts: u64,
}

pub fn placed(c: &Connection) -> Result<std::collections::BTreeMap<String, Placed>, String> {
    let mut q = c.prepare("SELECT id, lat, lon, ts FROM placed").map_err(|e| e.to_string())?;
    let rows = q
        .query_map([], |r| Ok((r.get::<_, String>(0)?, Placed { lat: r.get(1)?, lon: r.get(2)?, ts: r.get::<_, i64>(3)? as u64 })))
        .map_err(|e| e.to_string())?;
    rows.collect::<Result<_, _>>().map_err(|e| e.to_string())
}

/// Put a node on the map, or (None) take it off
pub fn place(c: &Connection, id: &str, pos: Option<(f64, f64)>, ts: u64) -> Result<(), String> {
    match pos {
        Some((lat, lon)) => c.execute(
            "INSERT INTO placed (id,lat,lon,ts) VALUES (?1,?2,?3,?4) ON CONFLICT(id) DO UPDATE SET lat=?2, lon=?3, ts=?4",
            params![id, lat, lon, ts as i64],
        ),
        None => c.execute("DELETE FROM placed WHERE id = ?1", params![id]),
    }
    .map(|_| ())
    .map_err(|e| e.to_string())
}

/// The newest status of every node, with its neighbours: what the app knew when it last ran.
pub fn latest(c: &Connection) -> Result<Vec<(u64, String, RemoteStatus)>, String> {
    let mut q = c
        .prepare(
            "SELECT s.ts,s.via,s.id,s.fw,s.up_min,s.sf,s.power_dbm,s.batt_mv,s.batt_pct,s.role,s.ble,s.name,s.cell
             FROM status s JOIN (SELECT id, MAX(ts) m FROM status GROUP BY id) l ON s.id = l.id AND s.ts = l.m",
        )
        .map_err(|e| e.to_string())?;
    let rows = q
        .query_map([], |r| {
            Ok((
                r.get::<_, i64>(0)? as u64,
                r.get::<_, String>(1)?,
                RemoteStatus {
                    id: r.get(2)?,
                    fw: r.get(3)?,
                    up_min: r.get(4)?,
                    sf: r.get(5)?,
                    power_dbm: r.get(6)?,
                    batt_mv: r.get(7)?,
                    batt_pct: r.get(8)?,
                    role: r.get(9)?,
                    ble: r.get(10)?,
                    name: r.get(11)?,
                    cell: r.get(12)?,
                    settings: None,   // not kept: shown from the newest reply only
                    board: None,      // the page remembers it
                    nbrs: Vec::new(),
                },
            ))
        })
        .map_err(|e| e.to_string())?;
    let mut out = Vec::new();
    for row in rows {
        let (ts, via, mut s) = row.map_err(|e| e.to_string())?;
        let mut l = c
            .prepare("SELECT dst,q_rx,q_tx,rssi,snr FROM link WHERE src = ?1 AND ts = ?2")
            .map_err(|e| e.to_string())?;
        s.nbrs = l
            .query_map(params![s.id, ts as i64], |r| {
                Ok(Neighbor { id: r.get(0)?, q_rx: r.get(1)?, q_tx: r.get(2)?, rssi: r.get(3)?, snr: r.get(4)? })
            })
            .map_err(|e| e.to_string())?
            .filter_map(Result::ok)
            .collect();
        out.push((ts, via, s));
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_and_returns_the_newest() {
        let c = open(Path::new(":memory:")).unwrap();
        let mut s = RemoteStatus { id: "A".into(), batt_mv: Some(4000), ..Default::default() };
        s.nbrs.push(Neighbor { id: "B".into(), q_rx: 90, q_tx: None, rssi: Some(-50), snr: Some(9) });
        add_status(&c, 100, "air", &s).unwrap();
        s.batt_mv = Some(3900);
        s.nbrs[0].q_rx = 70;
        add_status(&c, 200, "air", &s).unwrap();
        let l = latest(&c).unwrap();
        assert_eq!(l.len(), 1);
        assert_eq!(l[0].0, 200);
        assert_eq!(l[0].2.batt_mv, Some(3900));
        assert_eq!(l[0].2.nbrs, vec![Neighbor { id: "B".into(), q_rx: 70, q_tx: None, rssi: Some(-50), snr: Some(9) }]);
    }
}
