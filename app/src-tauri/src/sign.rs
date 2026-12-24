//! Signed control commands, byte for byte as the firmware checks them (`lib/mesh/control.h`) and
//! as the old controller built them (`controller/internal/sign`).
//!
//! Layout (little-endian), all signed with Ed25519 over "AGN-CTRL-1" || unsigned part:
//!   POWER/CONFIRM/BLE  ver|cmd|target[16]|arg(i8)|counter(u32)            23 + 64 = 87 bytes
//!   SET                ver|cmd|target[16]|key|value[32]|counter(u32)      55 + 64 = 119 bytes
//! The node answers with `[ctrl] ack <id> cmd= applied= provisional= counter=` at the gateway.

use ed25519_dalek::{Signer, SigningKey};

pub const VER: u8 = 2;
pub const CMD_POWER: u8 = 1;
pub const CMD_CONFIRM: u8 = 2;
pub const CMD_BLE: u8 = 5;
pub const CMD_SET: u8 = 7;

pub const SET_REBOOT: u8 = 1;
pub const SET_NAME: u8 = 2;
pub const SET_BEACON: u8 = 3;
pub const SET_SLEEP: u8 = 5;
pub const SET_LOWBATT: u8 = 6;
pub const SET_LOC: u8 = 10;
/// Firmware update: the manifest (size | blake2b-224) and the install (the hash), `lib/mesh/control.h`
pub const SET_FW: u8 = 8;
pub const SET_FWGO: u8 = 9;

const DOMAIN: &[u8] = b"AGN-CTRL-1";
pub const NAME_MAX: usize = 20;
pub const POWER_MIN: i32 = -9;
pub const POWER_MAX: i32 = 22;

pub type NodeId = [u8; 16];

pub fn parse_id(s: &str) -> Result<NodeId, String> {
    let b = hex::decode(s.trim()).map_err(|_| format!("Not a node id: {s}"))?;
    let id: NodeId = b.try_into().map_err(|_| format!("A node id is 32 hex characters: {s}"))?;
    if id == [0; 16] {
        return Err("The node id is zero".into());
    }
    Ok(id)
}

fn finish(key: &SigningKey, unsigned: Vec<u8>) -> Vec<u8> {
    let mut view = DOMAIN.to_vec();
    view.extend_from_slice(&unsigned);
    let sig = key.sign(&view);
    let mut out = unsigned;
    out.extend_from_slice(&sig.to_bytes());
    out
}

fn short(cmd: u8, target: &NodeId, arg: i8, counter: u32, key: &SigningKey) -> Vec<u8> {
    let mut u = vec![VER, cmd];
    u.extend_from_slice(target);
    u.push(arg as u8);
    u.extend_from_slice(&counter.to_le_bytes());
    finish(key, u)
}

/// Transmit power. Lowering it is provisional on the node: it reverts after 60 s without CONFIRM.
pub fn power(target: &NodeId, dbm: i32, counter: u32, key: &SigningKey) -> Result<Vec<u8>, String> {
    if !(POWER_MIN..=POWER_MAX).contains(&dbm) {
        return Err(format!("Power is {POWER_MIN} to {POWER_MAX} dBm"));
    }
    Ok(short(CMD_POWER, target, dbm as i8, counter, key))
}

/// Keep a provisional (lowered) power; `dbm` must be the value that was sent.
pub fn confirm(target: &NodeId, dbm: i32, counter: u32, key: &SigningKey) -> Vec<u8> {
    short(CMD_CONFIRM, target, dbm as i8, counter, key)
}

/// Bluetooth on or off. The node restarts to apply it.
pub fn ble(target: &NodeId, on: bool, counter: u32, key: &SigningKey) -> Vec<u8> {
    short(CMD_BLE, target, on as i8, counter, key)
}

pub fn set(target: &NodeId, setkey: u8, val: [u8; 32], counter: u32, key: &SigningKey) -> Vec<u8> {
    let mut u = vec![VER, CMD_SET];
    u.extend_from_slice(target);
    u.push(setkey);
    u.extend_from_slice(&val);
    u.extend_from_slice(&counter.to_le_bytes());
    finish(key, u)
}

pub fn name_value(name: &str) -> Result<[u8; 32], String> {
    if name.len() > NAME_MAX {
        return Err(format!("A name is at most {NAME_MAX} bytes"));
    }
    if name.bytes().any(|b| b < 0x20 || b == 0x7f) {
        return Err("A name cannot contain control characters".into());
    }
    let mut v = [0u8; 32];
    v[..name.len()].copy_from_slice(name.as_bytes());
    Ok(v)
}

/// Seconds between beacons: 0 = automatic, else 5..600
pub fn beacon_value(seconds: u32) -> Result<[u8; 32], String> {
    if seconds != 0 && !(5..=600).contains(&seconds) {
        return Err("The beacon interval is automatic, or 5 to 600 s".into());
    }
    let mut v = [0u8; 32];
    v[..2].copy_from_slice(&(seconds as u16).to_le_bytes());
    Ok(v)
}

pub fn bool_value(on: bool) -> [u8; 32] {
    let mut v = [0u8; 32];
    v[0] = on as u8;
    v
}

/// Low-battery cut-off and resume, mV. (0, 0) = off. Resume 0 lets the node pick (cut-off + 150).
pub fn lowbatt_value(cutoff: u32, resume: u32) -> Result<[u8; 32], String> {
    let mut v = [0u8; 32];
    if cutoff == 0 {
        return if resume == 0 { Ok(v) } else { Err("Resume needs a cut-off".into()) };
    }
    if !(2800..=4000).contains(&cutoff) {
        return Err("The cut-off is 2800 to 4000 mV".into());
    }
    if resume != 0 && (resume < cutoff + 150 || resume > 0xffff) {
        return Err("Resume must be at least 150 mV above the cut-off".into());
    }
    v[..2].copy_from_slice(&(cutoff as u16).to_le_bytes());
    v[2..4].copy_from_slice(&(resume as u16).to_le_bytes());
    Ok(v)
}

/// A 6-character map cell (S2 level 13, `lib/mesh/cell.h`), or "" for none
pub fn loc_value(cell: &str) -> Result<[u8; 32], String> {
    const DIGITS: &[u8] = b"0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    let mut v = [0u8; 32];
    if cell.is_empty() {
        return Ok(v);
    }
    let bad = || format!("Not a map cell: {cell}");
    if cell.len() != 6 {
        return Err(bad());
    }
    let mut c: u32 = 0;
    for ch in cell.to_ascii_uppercase().bytes() {
        let i = DIGITS.iter().position(|&d| d == ch).ok_or_else(bad)?;
        c = c << 5 | i as u32;
    }
    c <<= 2;
    if c & 7 != 4 || c >> 29 > 5 {
        return Err(bad());
    }
    v[..4].copy_from_slice(&c.to_be_bytes());
    Ok(v)
}

/// The console line that hands a command to the gateway, which floods it over the mesh
pub fn ctrlsend(msg: &[u8]) -> String {
    format!("ctrlsend {}", hex::encode(msg))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn interop_key() -> SigningKey {
        let mut seed = [0u8; 32];
        for (i, b) in seed.iter_mut().enumerate() {
            *b = (i * 7 + 1) as u8;
        }
        SigningKey::from_bytes(&seed)
    }

    /// Generated by the firmware; also pinned in controller/internal/sign/control_test.go
    const GOLDEN_SET: &str = "020722222222000000000000000000000000025269646765204e6f72746800000000000000000000000000000000000000000009000000f62b65defe536ced6a1697078488725e5edd5ce04e89310650113b81c2160582707f38b6e99703954c932ffcecf9d853b50f29a1a56b6a95b1477b21508b5b08";

    #[test]
    fn golden_set_vector() {
        let mut t = [0u8; 16];
        t[..4].copy_from_slice(&[0x22; 4]);
        let m = set(&t, SET_NAME, name_value("Ridge North").unwrap(), 9, &interop_key());
        assert_eq!(hex::encode(&m), GOLDEN_SET);
        assert_eq!(m.len(), 119);
    }

    #[test]
    fn short_layout_and_signature() {
        use ed25519_dalek::Verifier;
        let k = interop_key();
        let t = parse_id("9828f51b1122334455667788990011aa").unwrap();
        let m = power(&t, -3, 42, &k).unwrap();
        assert_eq!(m.len(), 87);
        assert_eq!(&m[..2], &[2, 1]);
        assert_eq!(&m[2..18], &t);
        assert_eq!(m[18] as i8, -3);
        assert_eq!(u32::from_le_bytes(m[19..23].try_into().unwrap()), 42);
        let mut view = DOMAIN.to_vec();
        view.extend_from_slice(&m[..23]);
        let sig = ed25519_dalek::Signature::from_bytes(m[23..].try_into().unwrap());
        assert!(k.verifying_key().verify(&view, &sig).is_ok());
        assert!(power(&t, 23, 1, &k).is_err());
        assert_eq!(ble(&t, true, 1, &k)[18], 1);
    }

    #[test]
    fn values() {
        // same vectors as controller/internal/sign and test/test_telemetry
        assert_eq!(&loc_value("G22RD5").unwrap()[..4], &[0x80, 0x85, 0x86, 0x94]);
        assert_eq!(&loc_value("91v09h").unwrap()[..4], &[0x48, 0x76, 0x04, 0xC4]);
        assert_eq!(loc_value("").unwrap(), [0; 32]);
        for bad in ["G22RD", "G22RD4", "G22RDU", "Z22RD5"] {
            assert!(loc_value(bad).is_err(), "{bad}");
        }
        assert_eq!(&beacon_value(120).unwrap()[..2], &[120, 0]);
        assert!(beacon_value(4).is_err());
        assert_eq!(&lowbatt_value(3300, 3450).unwrap()[..4], &[0xE4, 0x0C, 0x7A, 0x0D]);
        assert!(lowbatt_value(3300, 3400).is_err());
        assert!(name_value("012345678901234567890").is_err());
        assert!(parse_id("00000000000000000000000000000000").is_err());
    }
}
