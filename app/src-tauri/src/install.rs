//! Watching a node install a new image: from the signed command until the node has kept it.
//!
//! The operator cannot take the restart back, so this says what happens at every step and what it
//! rests on. What the gateway can see of it:
//! - the node's acknowledgement: it checked the image again, and restarts about 3 s later;
//! - its beacons (direct neighbours only), whose uptime shows the restart. 16 bits: seconds, wrapping at 18 h;
//! - its status replies: the firmware it runs (cut to 12 characters) and its uptime in minutes.
//! The trial itself is not reported. A node that has not confirmed the new image restarts after
//! `TRIAL_S`, so one that stays up longer than that has kept it (`fw_tick` in src/main.cpp); after
//! three trial starts the loader puts the old image back.
//!
//! Plain logic with no I/O: the gateway loop feeds it lines, replies and the time in unix seconds.

use serde::Serialize;

/// The trial time of the firmware (AGN_FW_TRIAL_MS), and a margin for rounding and delivery
const TRIAL_S: u64 = 600;
const TRIAL_MARGIN_S: u64 = 60;
/// First question after the command, and then this often until the new version is seen
const FIRST_ASK_S: u64 = 45;
const ASK_S: u64 = 30;
/// Once it has been silent this long, or while it is on trial, ask less often
const SLOW_S: u64 = 600;
const ASK_SLOW_S: u64 = 60;
/// Silence that is longer than usual, long, and longer than three trials with their restarts
const LATE_S: u64 = 180;
const LONG_S: u64 = 900;
const LOST_S: u64 = 2700;
/// Two sightings whose start times differ by more than this are two different starts
const SAME_BOOT_S: u64 = 90;
/// A status reply cuts the version to this length
const FW_CUT: usize = 12;

#[derive(Serialize, Clone, Debug, PartialEq)]
pub struct Step {
    pub name: String,
    /// "done", "now", "todo", "bad"
    pub state: String,
}

#[derive(Serialize, Clone, Debug, PartialEq)]
pub struct Note {
    pub ts: u64,
    pub text: String,
}

/// What the screen shows
#[derive(Serialize, Clone, Debug, PartialEq)]
pub struct View {
    pub sent_ts: u64,
    pub steps: Vec<Step>,
    pub title: String,
    pub text: String,
    /// "wait", "good", "warn", "bad"
    pub mood: String,
    /// Nothing more is watched for
    pub over: bool,
    /// On trial: when the node will have shown that it keeps the new firmware
    pub trial_until: Option<u64>,
    /// What happened, oldest first
    pub log: Vec<Note>,
}

const STEPS: [&str; 5] = ["Install command accepted", "Restarting and swapping the firmware", "Back on the air", "Running the new firmware", "Trial passed: the node keeps it"];

#[derive(Clone, Copy, PartialEq, Debug)]
enum Stage {
    /// The command is out, no answer yet
    Sent,
    /// Accepted, or perhaps so: not yet heard since
    Away,
    /// Heard after a restart, version not known yet
    Back,
    /// Runs the new image
    Trial,
    Over,
}

pub struct Install {
    pub view: View,
    target: String,
    /// The version in the image, when known, and what the node ran before
    expect: Option<String>,
    before: Option<String>,
    stage: Stage,
    answered: bool,
    accepted: bool,
    /// About when the node started, from its newest sighting since the command
    boot: Option<u64>,
    last_ask: u64,
    /// How far the messages about silence have got
    silence: u8,
    /// The command did not reach the node: it may be sent again
    pub again: bool,
}

/// Whether a reported version, which may be cut, is this one
fn is_version(reported: &str, full: &str) -> bool {
    reported == full || (reported.len() >= FW_CUT && full.starts_with(reported))
}

/// The version an image was built as, if the text is in it
pub fn image_has(img: &[u8], version: &str) -> bool {
    version.len() >= 5 && img.windows(version.len()).any(|w| w == version.as_bytes())
}

impl Install {
    pub fn new(target: &str, expect: Option<String>, before: Option<String>, ts: u64) -> Install {
        let mut x = Install {
            view: View { sent_ts: ts, steps: Vec::new(), title: String::new(), text: String::new(), mood: "wait".into(), over: false, trial_until: None, log: Vec::new() },
            target: target.to_ascii_uppercase(),
            expect,
            before,
            stage: Stage::Sent,
            answered: false,
            accepted: false,
            boot: None,
            last_ask: ts,
            silence: 0,
            again: false,
        };
        x.steps(0, false);
        x.say("wait", "Sending the install command", "The node still runs its old firmware. It checks the image once more before it accepts.");
        x.note(ts, "Install command sent.");
        x
    }

    /// Still without a sign of the new firmware, and not silent for long: nothing else should start
    pub fn busy(&self) -> bool {
        matches!(self.stage, Stage::Sent | Stage::Away | Stage::Back) && self.silence < 2
    }

    fn note(&mut self, ts: u64, text: &str) {
        self.view.log.push(Note { ts, text: text.into() });
    }
    fn say(&mut self, mood: &str, title: &str, text: &str) {
        self.view.mood = mood.into();
        self.view.title = title.into();
        self.view.text = text.into();
    }
    /// The steps before `at` are done, `at` is under way or went wrong
    fn steps(&mut self, at: usize, bad: bool) {
        self.view.steps = STEPS
            .iter()
            .enumerate()
            .map(|(i, n)| Step { name: n.to_string(), state: if i < at { "done" } else if i > at { "todo" } else if bad { "bad" } else { "now" }.into() })
            .collect();
    }
    fn end(&mut self) {
        self.stage = Stage::Over;
        self.view.over = true;
        self.view.trial_until = None;
    }
    fn wanted(&self) -> String {
        self.expect.clone().unwrap_or_else(|| "the new firmware".into())
    }

    /// How the signed command ended: "applied", "refused" (by the gateway) or "no answer"
    pub fn answer(&mut self, result: &str, why: Option<&str>, ts: u64) {
        if self.stage == Stage::Over || self.answered {
            return;
        }
        self.answered = true;
        match result {
            "applied" => {
                self.accepted = true;
                self.note(ts, "The node checked the image and accepted the install.");
                if self.stage == Stage::Sent {
                    self.stage = Stage::Away;
                    self.steps(1, false);
                    self.say("wait", "The node is restarting", "It swaps the old and the new firmware and then starts the new one. It cannot be heard meanwhile: silence is normal now. Most nodes are back in one to two minutes. The old firmware stays on the node, and a power cut does no harm: it carries on where it was.");
                }
            }
            "refused" => {
                self.steps(0, true);
                self.say("bad", "The install command was not sent", &format!("{} Nothing has changed on the node: it still runs its old firmware and still holds the new image.", why.unwrap_or("The gateway refused it.")));
                self.note(ts, "The gateway refused the command.");
                self.again = true;
                self.end();
            }
            _ if self.stage == Stage::Sent => {
                self.stage = Stage::Away;
                self.steps(0, false);
                self.say("warn", "No answer to the install command", "Either the command or the answer was lost on the way. The node may have started the install all the same, so the app now asks it what it runs. No need to do anything yet.");
                self.note(ts, "No answer within a minute. Asking the node what it runs.");
            }
            _ => {}
        }
    }

    /// A console line: a beacon of the node shows its uptime
    pub fn line(&mut self, line: &str, ts: u64) {
        let Some(rest) = line.trim().strip_prefix("[RX] beacon") else { return };
        let get = |k: &str| rest.split_whitespace().find_map(|w| w.strip_prefix(k));
        if !get("src=").is_some_and(|id| id.eq_ignore_ascii_case(&self.target)) {
            return;
        }
        let Some(up) = get("up=").and_then(|u| u.trim_end_matches('s').parse::<u64>().ok()) else { return };
        // an uptime longer than the time since the command: from before the restart
        if up <= ts.saturating_sub(self.view.sent_ts) {
            self.started(ts - up, ts);
            self.lasted(up, ts);
        }
    }

    /// A sighting after the restart, by a node that started at about `boot`
    fn started(&mut self, boot: u64, ts: u64) {
        if self.stage == Stage::Over {
            return;
        }
        self.silence = 0;
        let again = self.boot.is_some_and(|b| boot > b + SAME_BOOT_S);
        self.boot = Some(boot);
        if again {
            self.note(ts, "The node restarted once more.");
            self.last_ask = 0;
        } else if matches!(self.stage, Stage::Back | Stage::Trial) {
            return;
        } else {
            self.note(ts, "The node is back on the air after its restart.");
            self.last_ask = self.last_ask.min(ts.saturating_sub(ASK_S - 5)); // ask in a moment
        }
        self.stage = Stage::Back;
        self.view.trial_until = None;
        self.steps(3, false);
        if again {
            self.say("warn", "The node restarted during its trial", "The new firmware did not pass its first try. The node tries it up to three times and then puts the old firmware back by itself. The app is asking which one it runs now.");
        } else {
            self.say("wait", "The node is back", "It restarted and can be heard again. The app is asking which firmware it runs now.");
        }
    }

    /// The new firmware has been up this long without a restart
    fn lasted(&mut self, up: u64, ts: u64) {
        if self.stage != Stage::Trial || up < TRIAL_S + TRIAL_MARGIN_S {
            return;
        }
        self.end();
        self.steps(STEPS.len(), false);
        self.note(ts, "Trial time over without a restart: the node keeps the new firmware.");
        let t = format!("The node runs {} and has kept it. Nothing more to do.", self.wanted());
        self.say("good", "Update finished", &t);
    }

    /// A status reply of the node
    pub fn status(&mut self, fw: Option<&str>, up_min: Option<u32>, ts: u64) {
        let since = ts.saturating_sub(self.view.sent_ts);
        // sent before the restart, which comes about 3 s after the answer
        if self.stage == Stage::Over || since < 15 {
            return;
        }
        let (Some(fw), Some(up)) = (fw, up_min.map(|m| u64::from(m) * 60)) else { return };
        let is_new = self.expect.as_deref().map(|e| is_version(fw, e));
        let same = self.before.as_deref().is_some_and(|b| b == fw || is_version(fw, b) || is_version(b, fw));
        // the minutes are rounded down: it started between `up` and `up` + 59 s ago
        let after = up + 59 <= since || (up <= since && !same);
        if !after {
            if up > since && self.answered && since > 60 && self.boot.is_none() {
                self.not_restarted(fw, ts);
            }
            return;
        }
        self.started(ts.saturating_sub(up), ts);
        if is_new == Some(false) {
            self.end();
            if same {
                self.steps(3, true);
                self.note(ts, &format!("The node reports {fw}, its old firmware."));
                self.say("warn", "The node went back to its old firmware", &format!("It restarted, runs {fw} again and works as before. The new firmware failed the check at the start or its trial, so the node put the old one back: that is what the trial is for. Check that the image was for this board before you try again."));
            } else {
                self.steps(3, true);
                self.note(ts, &format!("The node reports {fw}."));
                self.say("warn", "The node runs another version than expected", &format!("It is on the air and reports {fw}; {} was expected.", self.wanted()));
            }
            return;
        }
        if self.stage != Stage::Trial {
            self.stage = Stage::Trial;
            self.steps(4, false);
            self.view.trial_until = Some(self.boot.unwrap_or(ts) + TRIAL_S + TRIAL_MARGIN_S);
            let but = if same { " That is the version it had before, so the number alone does not show the change." } else { "" };
            self.note(ts, &format!("The node reports {fw}.{but}"));
            let shown = self.expect.clone().unwrap_or_else(|| fw.to_string());
            self.expect = Some(shown.clone());
            self.say("good", &format!("The node runs {shown}"), &format!("The hard part is done.{but} The new firmware is on trial for its first ten minutes: the node keeps it once it has heard another node, and otherwise goes back to the old one by itself. You need not wait for it."));
        }
        self.lasted(up, ts);
    }

    fn not_restarted(&mut self, fw: &str, ts: u64) {
        self.steps(if self.accepted { 1 } else { 0 }, true);
        self.note(ts, &format!("The node still runs {fw} and has not restarted."));
        self.end();
        if self.accepted {
            self.say("bad", "The node did not restart", &format!("It accepted the install but still runs {fw}, and works as before. Send the image again to retry."));
        } else {
            self.again = true;
            self.say("warn", "The install did not start", &format!("The command did not reach the node. It still runs {fw}, works as before and still holds the new image: press Install and restart to try again."));
        }
    }

    /// The gateway is gone: the node goes on by itself, only unseen
    pub fn gateway_gone(&mut self, ts: u64) {
        if self.stage == Stage::Over {
            return;
        }
        let seen = self.stage == Stage::Trial;
        self.end();
        self.note(ts, "The gateway was disconnected: the app can no longer watch.");
        let t = format!("The node carries on by itself and does not need the app. Connect the gateway again and look at the node's firmware on the Network tab: it should say {}.", self.wanted());
        self.say("warn", if seen { "The new firmware runs; the rest of its trial was not watched" } else { "The app lost sight of the install" }, &t);
    }

    /// Time passes: what to say about silence. True when the node should be asked for its status now
    pub fn tick(&mut self, ts: u64) -> bool {
        if matches!(self.stage, Stage::Over | Stage::Sent) {
            return false;
        }
        let since = ts.saturating_sub(self.view.sent_ts);
        if self.stage == Stage::Away {
            if self.silence < 1 && since > LATE_S {
                self.silence = 1;
                self.note(ts, "Not heard for 3 minutes. Still asking.");
                self.say("wait", "Still waiting for the node", "This takes a little longer than usual, which can also mean that a question or an answer was lost. Leave the node powered and alone. If the new firmware does not work, the node goes back to the old one by itself.");
            } else if self.silence < 2 && since > LONG_S {
                self.silence = 2;
                self.note(ts, "Not heard for 15 minutes. Still asking.");
                self.say("warn", "The node has not been heard for 15 minutes", "It may be out of reach, or be trying the new firmware without hearing anyone. Each try lasts up to ten minutes, and after three the node puts the old firmware back by itself. That can take 35 minutes in all, so leave it powered until then.");
            } else if self.silence < 3 && since > LOST_S {
                self.silence = 3;
                self.steps(2, true);
                self.note(ts, "Not heard for 45 minutes. Still asking.");
                self.say("bad", "The node is still silent", "By now it should be back on one firmware or the other. Check that it has power and an antenna, and whether other nodes hear it. If it is within reach, restart it, and connect it over USB if that does not help. The app keeps asking.");
            }
        }
        let every = match self.stage {
            // beacons and the usual questions cover the trial; ask when it should be over
            Stage::Trial if self.view.trial_until.is_some_and(|t| ts < t) => return false,
            Stage::Trial => ASK_SLOW_S,
            _ if since > SLOW_S => ASK_SLOW_S,
            _ => ASK_S,
        };
        if since < FIRST_ASK_S || ts < self.last_ask + every {
            return false;
        }
        self.last_ask = ts;
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const ID: &str = "3B48E8AD5DA138D6DCB1038046AAA9F5";
    const OLD: &str = "0.18.0-83-ge";
    const T: u64 = 1_798_208_221;

    fn new() -> Install {
        Install::new(ID, Some("0.20.0-8-gfed93b5".into()), Some(OLD.into()), T)
    }
    fn accepted() -> Install {
        let mut x = new();
        x.answer("applied", None, T + 3);
        x
    }
    fn states(x: &Install) -> String {
        x.view.steps.iter().map(|s| match s.state.as_str() { "done" => 'D', "now" => 'N', "bad" => 'B', _ => '-' }).collect()
    }
    fn beacon(up: u64) -> String {
        format!("[RX] beacon  src={ID} seq=2 up={up}s  rssi=-45.0 dBm  snr=12.0 dB  q=1.00  neighbors=3  routes=5")
    }

    /// The times and answers of the first install from this app, on SeeedProDev
    #[test]
    fn a_good_install() {
        let mut x = new();
        assert_eq!(states(&x), "N----");
        x.answer("applied", None, T + 3);
        assert_eq!(states(&x), "DN---");
        x.status(Some(OLD), Some(1992), T + 6); // answered just before it restarted
        x.line(&beacon(53984), T + 6);
        assert_eq!(states(&x), "DN---");
        assert!(!x.tick(T + 20));
        assert!(x.tick(T + 46) && !x.tick(T + 47));
        x.line(&beacon(5), T + 70);
        assert_eq!(states(&x), "DDDN-");
        assert!(x.busy());
        assert!(x.tick(T + 76));
        x.status(Some("0.20.0-8-gfe"), Some(4), T + 304);
        assert_eq!(states(&x), "DDDDN");
        assert_eq!(x.view.mood, "good");
        assert!(x.view.title.contains("0.20.0-8-gfed93b5"));
        assert!(!x.busy() && !x.view.over);
        x.line(&beacon(500), T + 565);
        assert!(!x.view.over);
        x.line(&beacon(665), T + 730);
        assert!(x.view.over);
        assert_eq!(states(&x), "DDDDD");
        assert_eq!(x.view.title, "Update finished");
    }

    #[test]
    fn a_far_node_without_beacons() {
        let mut x = accepted();
        x.status(Some("0.20.0-8-gfe"), Some(0), T + 80);
        assert_eq!(states(&x), "DDDDN");
        assert!(!x.tick(T + 400));
        assert!(x.tick(T + 760));
        x.status(Some("0.20.0-8-gfe"), Some(11), T + 765);
        assert_eq!(x.view.title, "Update finished");
    }

    #[test]
    fn a_node_that_goes_back() {
        let mut x = accepted();
        x.status(Some("0.20.0-8-gfe"), Some(1), T + 100);
        x.line(&beacon(10), T + 700); // it restarted after the trial time
        assert_eq!(x.view.mood, "warn");
        assert!(x.view.title.contains("during its trial"));
        assert!(x.tick(T + 701));
        x.status(Some(OLD), Some(0), T + 730);
        assert!(x.view.over && !x.again);
        assert!(x.view.title.contains("went back"));
        assert_eq!(states(&x), "DDDB-");
    }

    #[test]
    fn a_lost_command_can_be_sent_again() {
        let mut x = new();
        x.answer("no answer", None, T + 61);
        assert_eq!(x.view.mood, "warn");
        assert!(x.tick(T + 62));
        x.status(Some(OLD), Some(1993), T + 65);
        assert!(x.view.over && x.again);
        // but a lost answer is not a lost command
        let mut y = new();
        y.answer("no answer", None, T + 61);
        y.status(Some("0.20.0-8-gfe"), Some(0), T + 90);
        assert_eq!(states(&y), "DDDDN");
        // the gateway refused it
        let mut z = new();
        z.answer("refused", Some("Wrong key."), T + 1);
        assert!(z.view.over && z.again && z.view.text.contains("Wrong key."));
    }

    #[test]
    fn accepted_but_not_restarted() {
        let mut x = accepted();
        x.status(Some(OLD), Some(1994), T + 90);
        assert!(x.view.over && !x.again);
        assert_eq!(states(&x), "DB---");
    }

    #[test]
    fn silence_is_explained() {
        let mut x = accepted();
        let mut asked = 0;
        let mut titles = vec![x.view.title.clone()];
        for s in 4..3000 {
            asked += x.tick(T + s) as u32;
            if titles.last() != Some(&x.view.title) {
                titles.push(x.view.title.clone());
            }
        }
        assert_eq!(titles.len(), 4, "{titles:?}");
        assert_eq!(x.view.mood, "bad");
        assert!(!x.view.over && !x.busy());
        assert!((50..65).contains(&asked), "{asked}");
        // and it comes back after all
        x.line(&beacon(20), T + 3001);
        assert_eq!(states(&x), "DDDN-");
    }

    #[test]
    fn versions() {
        assert!(is_version("0.20.0-8-gfe", "0.20.0-8-gfed93b5"));
        assert!(is_version("0.20.0", "0.20.0"));
        assert!(!is_version("0.20.0-1", "0.20.0-12-gabcdef0"));
        assert!(!is_version("0.20.0", "0.20.0-8-gfed93b5"));
        assert!(image_has(b"xx0.20.0-8-gfed93b5\0", "0.20.0-8-gfed93b5"));
        assert!(!image_has(b"xx0.20.0\0", "0.20.1"));
        assert!(!image_has(b"abc", ""));
        // a file of unknown version, and the same version again
        let mut x = Install::new(ID, None, Some(OLD.into()), T);
        x.answer("applied", None, T + 3);
        x.status(Some("0.19.0"), Some(1), T + 90);
        assert!(x.view.title.contains("0.19.0"));
        let mut y = Install::new(ID, Some("0.18.0-83-ge1fcc66".into()), Some(OLD.into()), T);
        y.answer("applied", None, T + 3);
        y.status(Some(OLD), Some(1), T + 125);
        assert_eq!(states(&y), "DDDDN");
        assert!(y.view.text.contains("version it had before"));
    }

    #[test]
    fn other_nodes_and_the_gateway_going() {
        let mut x = accepted();
        let v = x.view.clone();
        x.line(&beacon(5).replace(ID, "0558031D77264158D2CA4C64D8828AB4"), T + 60);
        assert_eq!(x.view, v);
        x.gateway_gone(T + 100);
        assert!(x.view.over && x.view.text.contains("0.20.0-8-gfed93b5"));
        let v = x.view.clone();
        x.status(Some(OLD), Some(1), T + 200);
        assert_eq!(x.view, v);
    }
}
