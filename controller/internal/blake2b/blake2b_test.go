package blake2b

import (
	"encoding/hex"
	"testing"
)

func pat(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i*31 + 7)
	}
	return b
}

func TestRFC7693Abc512(t *testing.T) {
	want := "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"
	if got := hex.EncodeToString(Sum([]byte("abc"), 64)); got != want {
		t.Fatalf("got %s", got)
	}
}

// Expected values come from python3 hashlib.blake2b(data, digest_size=28).
func TestSum224(t *testing.T) {
	cases := []struct {
		name string
		data []byte
		want string
	}{
		{"empty", nil, "836cc68931c2e4e3e838602eca1902591d216837bafddfe6f0c8cb07"},
		{"abc", []byte("abc"), "9bd237b02a29e43bdd6738afa5b53ff0eee178d6210b618e4511aec8"},
		{"128 (exact block)", pat(128), "09f3f4f05cf10cfc5a0f6ea5d0c87b8ca7b1ce1a738d75057117d4f9"},
		{"129", pat(129), "cfc8615dde7238a1dda70854230a10bd519bf7ec2f26d094209c6692"},
		{"1000", pat(1000), "fd8523aa38d48332e173ccb16d2084bda67e2d4a42c360ed13815cbe"},
		{"300000", pat(300000), "9df026588d7cfb7e3d244a35209f0e40929a372a0f7207634d0ba6f1"},
	}
	for _, c := range cases {
		d := Sum224(c.data)
		if got := hex.EncodeToString(d[:]); got != c.want {
			t.Errorf("%s: got %s want %s", c.name, got, c.want)
		}
	}
}
