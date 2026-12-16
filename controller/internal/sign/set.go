package sign

import (
	"crypto/ed25519"
	"encoding/binary"
	"strings"
	"unicode/utf8"
)

// Validated 32-byte value builders for CTRL_SET. Ranges match the node's own checks
// (lib/mesh/control.h); the node silently drops a refused value, so reject it here.

// SetNameValue encodes a node name: UTF-8, at most SetNameMax bytes, no control bytes
// (< 0x20 or 0x7F). The empty string clears the name.
func SetNameValue(name string) ([SetValBytes]byte, error) {
	var v [SetValBytes]byte
	if len(name) > SetNameMax || !utf8.ValidString(name) {
		return v, ErrBadValue
	}
	for i := 0; i < len(name); i++ {
		if name[i] < 0x20 || name[i] == 0x7F {
			return v, ErrBadValue
		}
	}
	copy(v[:], name)
	return v, nil
}

// SetBeaconValue encodes the beacon period: 0 = automatic, else 5..600 seconds.
func SetBeaconValue(seconds int) ([SetValBytes]byte, error) {
	var v [SetValBytes]byte
	if seconds != 0 && (seconds < 5 || seconds > 600) {
		return v, ErrBadValue
	}
	v[0], v[1] = byte(seconds), byte(seconds>>8)
	return v, nil
}

// SetBoolValue encodes a 0/1 flag (SLEEP).
func SetBoolValue(on bool) [SetValBytes]byte {
	var v [SetValBytes]byte
	if on {
		v[0] = 1
	}
	return v
}

// SetLowBattValue encodes the low-battery cut-off and resume thresholds in mV.
// cutoff 0 = disabled (resume is ignored by the node and must be 0 here); otherwise
// cutoff is 2800..4000. resume 0 = let the node choose (cutoff + 300). A non-zero resume
// closer than 150 mV to the cut-off would be silently replaced by the node, so it is
// refused here instead; the upper bound is the u16 field.
func SetLowBattValue(cutoffMV, resumeMV int) ([SetValBytes]byte, error) {
	var v [SetValBytes]byte
	if cutoffMV == 0 {
		if resumeMV != 0 {
			return v, ErrBadValue
		}
		return v, nil
	}
	if cutoffMV < 2800 || cutoffMV > 4000 {
		return v, ErrBadValue
	}
	if resumeMV != 0 && (resumeMV < cutoffMV+150 || resumeMV > 0xFFFF) {
		return v, ErrBadValue
	}
	v[0], v[1] = byte(cutoffMV), byte(cutoffMV>>8)
	v[2], v[3] = byte(resumeMV), byte(resumeMV>>8)
	return v, nil
}

// SetLocValue encodes a location from its text: 6 characters of Crockford base32, an S2 cell
// of level 13 (https://github.com/thatSFguy/SixCell). The empty string removes the location.
func SetLocValue(cell string) ([SetValBytes]byte, error) {
	const digits = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
	var v [SetValBytes]byte
	if cell == "" {
		return v, nil
	}
	if len(cell) != 6 {
		return v, ErrBadValue
	}
	var c uint32
	for _, r := range strings.ToUpper(cell) {
		i := strings.IndexRune(digits, r)
		if i < 0 {
			return v, ErrBadValue
		}
		c = c<<5 | uint32(i)
	}
	c <<= 2
	if c&7 != 4 || c>>29 > 5 { // another level, or no such cube face
		return v, ErrBadValue
	}
	binary.BigEndian.PutUint32(v[:], c)
	return v, nil
}

// SetKeyValue encodes a replacement controller public key (CTRLKEY).
func SetKeyValue(pub ed25519.PublicKey) ([SetValBytes]byte, error) {
	var v [SetValBytes]byte
	if len(pub) != ed25519.PublicKeySize || string(pub) == string(v[:]) { // all-zero is refused by the node
		return v, ErrBadValue
	}
	copy(v[:], pub)
	return v, nil
}

// Firmware image limits and hash size (lib/mesh/fwxfer.h).
const (
	FwChunk     = 192
	FwMaxImage  = 393216
	FwHashBytes = 28
)

// SetFwValue encodes the firmware manifest: u32 LE image size, then the 28-byte
// BLAKE2b-224 of the image. Size must be 1..FwMaxImage.
func SetFwValue(size int, digest [FwHashBytes]byte) ([SetValBytes]byte, error) {
	var v [SetValBytes]byte
	if size <= 0 || size > FwMaxImage {
		return v, ErrBadValue
	}
	v[0], v[1], v[2], v[3] = byte(size), byte(size>>8), byte(size>>16), byte(size>>24)
	copy(v[4:], digest[:])
	return v, nil
}

// SetFwGoValue encodes the install command: the 28-byte digest of the staged image,
// zero-padded to 32.
func SetFwGoValue(digest [FwHashBytes]byte) [SetValBytes]byte {
	var v [SetValBytes]byte
	copy(v[:], digest[:])
	return v
}
