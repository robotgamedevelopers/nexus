package program

import "testing"

// BinDirOf answers as server/home.h helperDirOf does (tests/server's helperDirOf cases).
func TestBinDirOf(t *testing.T) {
	cases := map[string]string{
		"/opt/nexus/builds/abc/Nexus.app/Contents/MacOS/Nexus": "/opt/nexus/builds/abc/bin",
		"/build/nexus.app/Contents/MacOS/Nexus":                "/build/bin",
		"/opt/nexus/builds/abc/bin/nexus":                      "/opt/nexus/builds/abc/bin",
		"/build/nexus":                                         "/build",
		"/Nexus.app/Contents/MacOS/Nexus":                      "/Nexus.app/Contents/MacOS",
		"relative/nexus":                                       "",
		"":                                                     "",
		"/dir/":                                                "",
	}
	for self, want := range cases {
		if got := BinDirOf(self); got != want {
			t.Errorf("BinDirOf(%q) = %q, want %q", self, got, want)
		}
	}
}

// Command runs this program with the verb first.
func TestCommandPutsTheVerbFirst(t *testing.T) {
	cmd, err := Command("reserve", "--watch", "1", "2")
	if err != nil {
		t.Fatal(err)
	}
	if len(cmd.Args) != 5 || cmd.Args[1] != "reserve" || cmd.Args[2] != "--watch" {
		t.Fatalf("args %q", cmd.Args)
	}
	self, err := Self()
	if err != nil {
		t.Fatal(err)
	}
	if cmd.Path != self {
		t.Fatalf("path %q, want %q", cmd.Path, self)
	}
}
