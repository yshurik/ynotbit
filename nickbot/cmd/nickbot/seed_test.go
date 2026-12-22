package main

import (
	"os"
	"strings"
	"testing"
)

const (
	seedBot  = "BM-87echoAkzstiHuPGSN8PH88m4WPm4attre8"
	seedNick = "BM-2cVdr5sKJWPUGP9MtqdVAn4NHM3TScMMzN"
	seedRoom = "BM-2DAV89w336ovy6BUJnfVRD5B9qipFbRgmr"
)

func TestParseSeed(t *testing.T) {
	text := "\xef\xbb\xbf# the names ynotbit's own contacts use\r\n" +
		"\r\n" +
		"#\n" +
		"/echobot " + seedBot + "\r\n" +
		"  /nickbot\t" + seedNick + "  \n" +
		"@admin\n" +
		"#general " + seedRoom + "\n"
	entries, err := parseSeed(strings.NewReader(text))
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 4 {
		t.Fatalf("%d entries: %+v", len(entries), entries)
	}
	want := []struct{ nick, address string }{{"/echobot", seedBot}, {"/nickbot", seedNick}, {"@admin", ""}, {"#general", seedRoom}}
	for i, w := range want {
		if entries[i].Nick.String() != w.nick || entries[i].Address != w.address {
			t.Errorf("entry %d = %s %q, want %s %q", i, entries[i].Nick, entries[i].Address, w.nick, w.address)
		}
	}
}

func TestACommentNeedsASpaceAfterTheHash(t *testing.T) {
	entries, err := parseSeed(strings.NewReader("# a comment\n#room " + seedRoom + "\n"))
	if err != nil || len(entries) != 1 || entries[0].Nick.String() != "#room" {
		t.Errorf("%+v, %v: #room is a chan name, not a comment", entries, err)
	}
}

func TestParseSeedRefusesWhatItCannotReadAndSaysWhere(t *testing.T) {
	for name, text := range map[string]string{
		"bad nick":        "@b " + seedBot + "\n",
		"no sigil":        "echobot " + seedBot + "\n",
		"bad address":     "/echobot BM-nope\n",
		"three fields":    "/echobot " + seedBot + " extra\n",
		"lower-case bm":   "/echobot bm-87echoAkzstiHuPGSN8PH88m4WPm4attre8\n",
		"a repeated name": "/echobot " + seedBot + "\n/EchoBot " + seedBot + "\n",
		// An address has one name, so the second line would take the first one's place.
		"two names for an address": "/echobot " + seedBot + "\n/nickbot " + seedBot + "\n",
	} {
		_, err := parseSeed(strings.NewReader(text))
		if err == nil {
			t.Errorf("%s: no error", name)
			continue
		}
		if !strings.Contains(err.Error(), "line ") {
			t.Errorf("%s: the error does not say which line: %v", name, err)
		}
	}
}

// The seed file that comes with the service keeps names of groups free: nobody can register them.
func TestTheExampleSeedKeepsGroupNamesFree(t *testing.T) {
	file, err := os.Open("../../seed.example.txt")
	if err != nil {
		t.Fatal(err)
	}
	defer file.Close()
	entries, err := parseSeed(file)
	if err != nil {
		t.Fatal(err)
	}
	free := map[string]bool{}
	for _, e := range entries {
		if e.Address == "" {
			free[e.Nick.String()] = true
		}
	}
	for _, name := range []string{"+bitmessage", "+general", "+ynotbit"} {
		if !free[name] {
			t.Errorf("%s is not kept free", name)
		}
	}
}

func TestAnEmptySeedIsFine(t *testing.T) {
	entries, err := parseSeed(strings.NewReader(""))
	if err != nil || len(entries) != 0 {
		t.Errorf("%+v, %v", entries, err)
	}
}
