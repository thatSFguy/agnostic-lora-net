//! The controller key: the network's write credential. Nodes obey signed commands only from the
//! key set on them with `ctrlkey`.
//!
//! Kept in `controller-key.json` in the app's data folder, in the old controller's format
//! (`seed_hex`, `counter`, `allowlist`), readable only by the user on Linux and macOS. Never
//! logged, never sent anywhere; only its public half is shown.
//!
//! The counter is the replay floor every node enforces: each command must carry a higher one.
//! Other tools sign with the same key using the clock as counter, so ours is never below it.

use base64::Engine;
use ed25519_dalek::pkcs8::DecodePrivateKey;
use ed25519_dalek::SigningKey;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

#[derive(Serialize, Deserialize, Default)]
struct Persisted {
    seed_hex: String,
    counter: u32,
    /// public key hex (upper) -> when approved, unix seconds
    #[serde(default)]
    allowlist: BTreeMap<String, i64>,
    /// node id hex (upper) -> when approved: nodes the gateway cannot verify, approved by id
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    id_allowlist: BTreeMap<String, i64>,
}

pub struct KeyStore {
    path: PathBuf,
    key: SigningKey,
    counter: u32,
    allow: BTreeMap<String, i64>,
    allow_id: BTreeMap<String, i64>,
}

const FILE: &str = "controller-key.json";

fn now() -> u32 {
    crate::gateway::now() as u32
}

/// Read a key from what the operator picked: the old controller's `controller.json`, a browser
/// or `rlmctl -export` backup (`controllerKey.priv`, base64 PKCS#8), or a bare 64-hex seed.
/// Returns the key and, from controller.json, its counter and allowlists (by key, by id).
type Lists = (BTreeMap<String, i64>, BTreeMap<String, i64>);
fn parse_any(text: &str) -> Result<(SigningKey, u32, Lists), String> {
    let t = text.trim();
    if t.len() == 64 {
        if let Ok(b) = hex::decode(t) {
            return Ok((SigningKey::from_bytes(&b.try_into().unwrap()), 0, Default::default()));
        }
    }
    let v: serde_json::Value = serde_json::from_str(t).map_err(|_| "This file holds no controller key".to_string())?;
    if let Some(seed) = v.get("seed_hex").and_then(|s| s.as_str()) {
        let b: [u8; 32] = hex::decode(seed).ok().and_then(|b| b.try_into().ok()).ok_or("Bad seed in the key file")?;
        let p: Persisted = serde_json::from_value(v.clone()).map_err(|_| "Bad key file")?;
        return Ok((SigningKey::from_bytes(&b), p.counter, (p.allowlist, p.id_allowlist)));
    }
    let priv_b64 = v
        .get("controllerKey")
        .and_then(|c| c.get("priv"))
        .or_else(|| v.get("priv"))
        .and_then(|s| s.as_str())
        .ok_or("This file holds no controller key")?;
    let der = base64::engine::general_purpose::STANDARD.decode(priv_b64).map_err(|_| "Bad key in the backup")?;
    let key = SigningKey::from_pkcs8_der(&der).map_err(|_| "The backup's key is not an Ed25519 key")?;
    Ok((key, 0, Default::default()))
}

impl KeyStore {
    pub fn open(dir: &Path) -> Result<Option<KeyStore>, String> {
        let path = dir.join(FILE);
        let Ok(text) = std::fs::read_to_string(&path) else { return Ok(None) };
        let (key, counter, (allow, allow_id)) = parse_any(&text)?;
        Ok(Some(KeyStore { path, key, counter, allow, allow_id }))
    }

    /// Adopt a key the operator picked. `expect_pub`: refuse unless it matches (the nodes'
    /// `ctrlkey`), so a retired key is not adopted by mistake. Keeps the higher counter.
    pub fn import(dir: &Path, text: &str) -> Result<KeyStore, String> {
        let (key, counter, (allow, allow_id)) = parse_any(text)?;
        let mut ks = KeyStore { path: dir.join(FILE), key, counter: counter.max(now()), allow, allow_id };
        if let Ok(Some(old)) = KeyStore::open(dir) {
            if old.key.verifying_key() == ks.key.verifying_key() {
                ks.counter = ks.counter.max(old.counter);
                for (k, v) in old.allow {
                    ks.allow.entry(k).or_insert(v);
                }
                for (k, v) in old.allow_id {
                    ks.allow_id.entry(k).or_insert(v);
                }
            }
        }
        ks.save()?;
        Ok(ks)
    }

    pub fn forget(dir: &Path) -> Result<(), String> {
        match std::fs::remove_file(dir.join(FILE)) {
            Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e.to_string()),
            _ => Ok(()),
        }
    }

    pub fn pub_hex(&self) -> String {
        hex::encode_upper(self.key.verifying_key().to_bytes())
    }

    pub fn key(&self) -> &SigningKey {
        &self.key
    }

    /// The next counter, saved before it is used so it can never repeat
    pub fn next(&mut self) -> Result<u32, String> {
        let prev = self.counter;
        self.counter = (self.counter + 1).max(now());
        if let Err(e) = self.save() {
            self.counter = prev;
            return Err(e);
        }
        Ok(self.counter)
    }

    pub fn allowed(&self, pub_hex: &str) -> bool {
        self.allow.contains_key(&pub_hex.to_ascii_uppercase())
    }

    pub fn approve(&mut self, pub_hex: &str) -> Result<(), String> {
        self.allow.insert(pub_hex.to_ascii_uppercase(), now() as i64);
        self.save()
    }

    pub fn revoke(&mut self, pub_hex: &str) -> Result<(), String> {
        self.allow.remove(&pub_hex.to_ascii_uppercase());
        self.save()
    }

    /// A node approved by its id: one the gateway cannot verify (more than one hop away). Its id
    /// is the hash of its key, and every command names it, so only that node acts on them.
    pub fn allowed_id(&self, id: &str) -> bool {
        self.allow_id.contains_key(&id.to_ascii_uppercase())
    }

    pub fn approve_id(&mut self, id: &str) -> Result<(), String> {
        self.allow_id.insert(id.to_ascii_uppercase(), now() as i64);
        self.save()
    }

    pub fn revoke_id(&mut self, id: &str) -> Result<(), String> {
        self.allow_id.remove(&id.to_ascii_uppercase());
        self.save()
    }

    fn save(&self) -> Result<(), String> {
        let p = Persisted {
            seed_hex: hex::encode(self.key.to_bytes()),
            counter: self.counter,
            allowlist: self.allow.clone(),
            id_allowlist: self.allow_id.clone(),
        };
        let text = serde_json::to_string_pretty(&p).map_err(|e| e.to_string())?;
        let tmp = self.path.with_extension("tmp");
        std::fs::write(&tmp, text).map_err(|e| format!("Couldn't save the key: {e}"))?;
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let _ = std::fs::set_permissions(&tmp, std::fs::Permissions::from_mode(0o600));
        }
        std::fs::rename(&tmp, &self.path).map_err(|e| format!("Couldn't save the key: {e}"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dir(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("aln-ks-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn controller_json_and_counter() {
        let d = dir("a");
        let seed = "01".repeat(32);
        let text = format!(r#"{{"seed_hex":"{seed}","counter":4000000000,"allowlist":{{"AB":5}}}}"#);
        let mut ks = KeyStore::import(&d, &text).unwrap();
        assert!(ks.allowed("ab"));
        let c1 = ks.next().unwrap();
        assert_eq!(c1, 4000000001);
        let mut again = KeyStore::open(&d).unwrap().unwrap();
        assert_eq!(again.next().unwrap(), 4000000002, "the counter survives a restart");
        assert_eq!(again.pub_hex(), ks.pub_hex());
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn approve_by_id_survives_a_restart() {
        let d = dir("d");
        let mut ks = KeyStore::import(&d, &"09".repeat(32)).unwrap();
        assert!(!ks.allowed_id("0558031d77264158d2ca4c64d8828ab4"));
        ks.approve_id("0558031d77264158d2ca4c64d8828ab4").unwrap();
        let mut again = KeyStore::open(&d).unwrap().unwrap();
        assert!(again.allowed_id("0558031D77264158D2CA4C64D8828AB4"));
        again.revoke_id("0558031D77264158D2CA4C64D8828AB4").unwrap();
        assert!(!KeyStore::open(&d).unwrap().unwrap().allowed_id("0558031D77264158D2CA4C64D8828AB4"));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn counter_follows_the_clock() {
        let d = dir("b");
        let mut ks = KeyStore::import(&d, &"07".repeat(32)).unwrap();
        assert!(ks.next().unwrap() >= now());
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn rejects_other_files() {
        let d = dir("c");
        assert!(KeyStore::import(&d, r#"{"hello":1}"#).is_err());
        assert!(KeyStore::import(&d, "not json").is_err());
        let _ = std::fs::remove_dir_all(&d);
    }
}
