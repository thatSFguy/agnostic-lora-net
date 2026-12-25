package httpd

import (
	"crypto/ed25519"
	"encoding/hex"
	"errors"
	"fmt"

	"reticulum-lora-mesh/controller/internal/sign"
)

// setValue maps a "set" request onto a CTRL_SET key + validated 32-byte value. Every range
// check lives in sign.Set*Value; a refused request returns an error before any counter is
// consumed or anything is sent.
func (c cmdReq) setValue() (uint8, [sign.SetValBytes]byte, error) {
	var zero [sign.SetValBytes]byte
	wrap := func(err error, what string) error { return fmt.Errorf("%s: %w", what, err) }
	switch c.Setting {
	case "reboot":
		return sign.SetReboot, zero, nil
	case "name":
		v, err := sign.SetNameValue(c.Name)
		if err != nil {
			return 0, zero, wrap(err, "name must be at most 20 bytes with no control characters")
		}
		return sign.SetName, v, nil
	case "beacon":
		v, err := sign.SetBeaconValue(c.Seconds)
		if err != nil {
			return 0, zero, wrap(err, "beacon seconds must be 0 (auto) or 5..600")
		}
		return sign.SetBeacon, v, nil
	case "sleep":
		return sign.SetSleep, sign.SetBoolValue(c.On), nil
	case "lowbatt":
		v, err := sign.SetLowBattValue(c.CutMV, c.ResumeMV)
		if err != nil {
			return 0, zero, wrap(err, "low-battery cut-off must be 0 (off) or 2800..4000 mV; resume 0 (auto) or at least cut-off+150 mV")
		}
		return sign.SetLowBatt, v, nil
	case "location":
		v, err := sign.SetLocValue(c.Cell)
		if err != nil {
			return 0, zero, wrap(err, "cell must be a level 13 SixCell id (6 characters), or empty to remove the location")
		}
		return sign.SetLoc, v, nil
	case "ctrlkey":
		// DANGEROUS: a wrong key orphans the node until someone visits it. API-only, and
		// only with an explicit confirmation.
		if !c.ConfirmRekey {
			return 0, zero, errors.New("ctrlkey rotation replaces the controller key on that node and cannot be undone remotely; resend with confirm_rekey=true")
		}
		raw, err := hex.DecodeString(c.NewKey)
		if err != nil || len(raw) != ed25519.PublicKeySize {
			return 0, zero, errors.New("new_key must be 64 hex chars (an Ed25519 public key)")
		}
		v, err := sign.SetKeyValue(ed25519.PublicKey(raw))
		if err != nil {
			return 0, zero, wrap(err, "new_key")
		}
		return sign.SetCtrlKey, v, nil
	}
	return 0, zero, fmt.Errorf("unknown setting %q (reboot|name|beacon|sleep|lowbatt|location|ctrlkey)", c.Setting)
}
