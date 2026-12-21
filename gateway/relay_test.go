package main

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/binary"
	"errors"
	"fmt"
	"math/big"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

func check(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func testPair(t *testing.T, deny bool, hooks ...func(http.ResponseWriter, *http.Request) bool) (string, [3]*tls.Config, *atomic.Int32) {
	t.Helper()
	g := &relay{inbox: [2]*queue{newQueue(), newQueue()}}
	var polls atomic.Int32
	srv := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if deny && r.URL.Path == "/socket" && bytes.Equal(r.TLS.PeerCertificates[0].Raw, g.cert[1]) {
			w.WriteHeader(426)
			return
		}
		if r.URL.Path == "/exchange" {
			polls.Add(1)
		}
		for _, hook := range hooks {
			if hook(w, r) {
				return
			}
		}
		g.ServeHTTP(w, r)
	}))
	roots := x509.NewCertPool()
	clients := x509.NewCertPool()
	var config [3]*tls.Config
	for i := range config {
		pub, priv, e := ed25519.GenerateKey(rand.Reader)
		check(t, e)
		tmpl := &x509.Certificate{SerialNumber: big.NewInt(int64(i + 1)), Subject: pkix.Name{CommonName: fmt.Sprint(i)}, NotBefore: time.Now().Add(-time.Minute), NotAfter: time.Now().Add(time.Hour), ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}}
		der, e := x509.CreateCertificate(rand.Reader, tmpl, tmpl, pub, priv)
		check(t, e)
		leaf, e := x509.ParseCertificate(der)
		check(t, e)
		clients.AddCert(leaf)
		config[i] = &tls.Config{MinVersion: tls.VersionTLS13, RootCAs: roots, Certificates: []tls.Certificate{{Certificate: [][]byte{der}, PrivateKey: priv}}}
		if i < 2 {
			g.cert[i] = der
		}
	}
	srv.TLS = &tls.Config{MinVersion: tls.VersionTLS13, ClientAuth: tls.RequireAndVerifyClientCert, ClientCAs: clients}
	srv.StartTLS()
	roots.AddCert(srv.Certificate())
	t.Cleanup(srv.Close)
	return strings.TrimPrefix(srv.URL, "https://"), config, &polls
}

func TestFallbackAfterUpgrade(t *testing.T) {
	if !shouldPoll(false, 31*time.Second, nil) {
		t.Fatal("silent upgraded socket skipped HTTPS after the read timeout")
	}
	if !shouldPoll(true, time.Second, nil) || shouldPoll(true, 30*time.Second, nil) {
		t.Fatal("unexpected fallback for a responsive socket")
	}
	for _, status := range []int{http.StatusUnauthorized, http.StatusForbidden} {
		if shouldPoll(false, time.Second, &http.Response{StatusCode: status}) {
			t.Fatalf("unexpected fallback after HTTP %d", status)
		}
	}
}

func TestRelay(t *testing.T) {
	for _, deny := range []bool{false, true} {
		t.Run(fmt.Sprint("denyUpgrade=", deny), func(t *testing.T) {
			host, cfg, polls := testPair(t, deny)
			ctx, cancel := context.WithTimeout(t.Context(), 10*time.Second)
			defer cancel()
			a, b := newQueue(), newQueue()
			replies := make(chan []byte, 1)
			go connect(ctx, host, cfg[0], a, a.put)
			go connect(ctx, host, cfg[1], b, func(p []byte) { replies <- bytes.Clone(p) })
			data := bytes.Repeat([]byte{13}, maxPacket)
			b.put(data)
			select {
			case got := <-replies:
				if !bytes.Equal(got, data) || deny != (polls.Load() > 0) {
					t.Fatal("bad route or payload")
				}
			case <-ctx.Done():
				t.Fatal(ctx.Err())
			}
			c := &http.Client{Transport: &http.Transport{TLSClientConfig: cfg[2]}, Timeout: 3 * time.Second}
			resp, err := c.Get("https://" + host + "/exchange")
			check(t, err)
			resp.Body.Close()
			if resp.StatusCode != 403 {
				t.Fatal("unpaired client admitted")
			}
		})
	}
}

func TestBounds(t *testing.T) {
	one := binary.BigEndian.AppendUint16(nil, 1)
	for _, b := range [][]byte{{0}, {0, 0}, one, bytes.Repeat(append(one, 1), maxBatch+1), binary.BigEndian.AppendUint16(nil, maxPacket+1)} {
		if _, e := unpack(b); e == nil {
			t.Fatal("invalid batch accepted")
		}
	}
	var buf [maxPacket + 1]byte
	if readPacket(bytes.NewReader(buf[:]), &buf) != 0 {
		t.Fatal("oversize accepted")
	}
}

func bind(t *testing.T) *net.UDPConn {
	c, e := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	check(t, e)
	t.Cleanup(func() { c.Close() })
	return c
}

func TestEngine(t *testing.T) {
	engine := os.Getenv("NEXUS_TEST_ENGINE")
	if engine == "" {
		t.Skip("set NEXUS_TEST_ENGINE to the absolute nexus-engine path")
	}
	t.Run("DirectUDP", func(t *testing.T) { engineTrial(t, engine, directRoute) })
	t.Run("HTTPS", func(t *testing.T) { engineTrial(t, engine, httpsRoute) })
}

type trialRoute func(*testing.T, context.Context, *net.UDPAddr, string) (args []string, reopen func() []string)

func engineTrial(t *testing.T, engine string, route trialRoute) {
	repo, err := filepath.Abs("..")
	check(t, err)
	state := t.TempDir()
	config := filepath.Join(state, "nexus-config")
	for _, p := range []string{config, state + "/work/alpha", state + "/accounts/fixture"} {
		check(t, os.MkdirAll(p, 0700))
	}
	write := func(name, data string) { check(t, os.WriteFile(filepath.Join(config, name), []byte(data), 0700)) }
	write("accounts.json", `{"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]}`)
	write("ais.json", `{"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]}`)
	write("driver-launch.json", fmt.Sprintf(`{"version":1,"binaries":{"claude":%q}}`, config+"/claude"))
	write("claude", `#!/bin/sh
while IFS= read -r line; do
 case "$line" in *flight-check*)
 echo accepted >> "$0.calls"
 tries=0
 while [ ! -f "$0.offline" ]; do
  tries=$((tries + 1))
  [ "$tries" -le 10 ] || exit 1
  sleep 1
 done
 echo '{"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"flight"}}}'
 echo '{"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"studio-reply"}}}'
 echo '{"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}}'
 echo '{"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}}'
 echo '{"type":"result","subtype":"success","is_error":false,"result":"studio-reply"}'
 : > "$0.done"
 esac
done
`)
	ready := state + "/pair"
	sock := bind(t)
	addr := sock.LocalAddr().(*net.UDPAddr)
	sock.Close()
	ctx, cancel := context.WithTimeout(t.Context(), 45*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, engine, "ssp-server", "--repo-root", repo, "--state-dir", state, "--text-session", "1", "--ready-file", ready, "--port", fmt.Sprint(addr.Port), "--max-ms", "45000")
	cmd.Stderr = os.Stderr
	check(t, cmd.Start())
	defer func() { cancel(); cmd.Wait() }()
	for i := 0; i < 500; i++ {
		if _, e := os.Stat(ready); e == nil {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if _, e := os.Stat(ready); e != nil {
		t.Fatal("server did not start")
	}
	routeArgs, reopen := route(t, ctx, addr, config)
	args := []string{"text-client", "--state-dir", t.TempDir(), "--repo-root", repo, "--text-session", "1", "--connect-file", ready, "--max-ms", "23000"}
	for _, read := range []bool{false, true} {
		if read {
			routeArgs = append(reopen(), "--read-latest")
		}
		c := exec.CommandContext(ctx, engine, append(args, routeArgs...)...)
		if !read {
			c.Stdin = strings.NewReader("flight-check\n")
		}
		c.Stderr = os.Stderr
		data, e := c.Output()
		if e != nil || strings.TrimSpace(string(data)) != "studio-reply" {
			t.Fatalf("read=%v reply=%q err=%v", read, data, e)
		}
	}
	calls, e := os.ReadFile(config + "/claude.calls")
	check(t, e)
	if string(calls) != "accepted\n" {
		t.Fatal("expected one provider submission across outage")
	}
}

// Model a tailnet outage without touching host interfaces. Both peers see
// the first loopback socket disappear and packets resume from a new port.
func directRoute(t *testing.T, _ context.Context, server *net.UDPAddr, config string) ([]string, func() []string) {
	first, next := bind(t), bind(t)
	done := make(chan struct{})
	var resumed atomic.Bool
	go func() {
		defer close(done)
		var buf [65535]byte
		var client *net.UDPAddr
		var restore time.Time
		var lostClient, lostServer bool
		path := first
		for {
			n, from, err := path.ReadFromUDP(buf[:])
			if err != nil {
				if !errors.Is(err, net.ErrClosed) {
					t.Errorf("direct route read: %v", err)
				}
				return
			}
			toServer := from.Port != server.Port
			if toServer {
				client = from
			}
			if restore.IsZero() {
				if _, err := os.Stat(config + "/claude.calls"); err == nil {
					// Stay offline past SSP's eight second outage threshold.
					restore = time.Now().Add(9 * time.Second)
					if err := os.WriteFile(config+"/claude.offline", nil, 0600); err != nil {
						t.Errorf("signal outage: %v", err)
						return
					}
				}
			}
			if !restore.IsZero() && path == first {
				_, err := os.Stat(config + "/claude.done")
				if !toServer || err != nil || time.Now().Before(restore) {
					lostClient = lostClient || toServer
					lostServer = lostServer || !toServer
					continue
				}
				// Only a fresh client transmission can teach the server
				// the new return address. Never drain the old socket.
				path = next
				if !lostClient || !lostServer {
					t.Errorf("expected drops in both directions: client=%v server=%v", lostClient, lostServer)
				}
				resumed.Store(true)
			}
			dest := client
			if toServer {
				dest = server
			}
			if _, err := path.WriteToUDP(buf[:n], dest); err != nil {
				if !errors.Is(err, net.ErrClosed) {
					t.Errorf("direct route write: %v", err)
				}
				return
			}
		}
	}()
	t.Cleanup(func() {
		first.Close()
		next.Close()
		<-done
	})
	args := func(path *net.UDPConn) []string {
		return []string{"--port", fmt.Sprint(path.LocalAddr().(*net.UDPAddr).Port)}
	}
	return args(first), func() []string {
		if !resumed.Load() {
			t.Fatal("client completed before the direct route returned")
		}
		return args(next)
	}
}

func httpsRoute(t *testing.T, ctx context.Context, addr *net.UDPAddr, config string) ([]string, func() []string) {
	// Drop the travelling link after the provider gets the prompt. The
	// provider completes while cut off. Let SSP repair the lost response.
	var startOutage sync.Once
	var outageUntil time.Time
	var rejectedPolls atomic.Int32
	host, cfg, polls := testPair(t, true, func(w http.ResponseWriter, r *http.Request) bool {
		if r.URL.Path != "/exchange" || r.TLS.PeerCertificates[0].Subject.CommonName != "1" {
			return false
		}
		if _, e := os.Stat(config + "/claude.calls"); e != nil {
			return false
		}
		startOutage.Do(func() {
			if err := os.WriteFile(config+"/claude.offline", nil, 0600); err != nil {
				t.Errorf("signal outage: %v", err)
			}
			outageUntil = time.Now().Add(2500 * time.Millisecond)
		})
		if _, err := os.Stat(config + "/claude.done"); err != nil || time.Now().Before(outageUntil) {
			w.WriteHeader(503)
			rejectedPolls.Add(1)
			return true
		}
		return false
	})
	studio, e := net.DialUDP("udp4", nil, addr)
	check(t, e)
	go bridge(ctx, studio, host, cfg[0], 2, false)
	local := bind(t)
	src := local.LocalAddr().(*net.UDPAddr)
	local.Close()
	window, e := net.DialUDP("udp4", src, &net.UDPAddr{IP: src.IP, Port: src.Port + 1})
	check(t, e)
	go bridge(ctx, window, host, cfg[1], 1, true)
	blackhole := bind(t)
	args := []string{"--gateway-port", fmt.Sprint(src.Port), "--port", fmt.Sprint(blackhole.LocalAddr().(*net.UDPAddr).Port)}
	return args, func() []string {
		if rejectedPolls.Load() == 0 {
			t.Fatalf("polls=%d rejected travel polls=%d", polls.Load(), rejectedPolls.Load())
		}
		return args
	}
}

// Refuse all but one TCP connection, or stall a lane. Check the independent
// working sockets complete an exchange before the stalled one is released.
func TestLaneLimits(t *testing.T) {
	for _, https := range []bool{false, true} {
		for _, capOne := range []bool{false, true} {
			t.Run(fmt.Sprintf("https=%t/one=%t", https, capOne), func(t *testing.T) {
				ctx, cancel := context.WithTimeout(t.Context(), 9*time.Second)
				defer cancel()
				var first atomic.Pointer[string]
				var secondSeen sync.Once
				second := make(chan struct{})
				host, cfg, _ := testPair(t, https, func(w http.ResponseWriter, r *http.Request) bool {
					if r.TLS.PeerCertificates[0].Subject.CommonName != "1" {
						return false
					}
					remote := r.RemoteAddr
					first.CompareAndSwap(nil, &remote)
					isFirst := *first.Load() == remote
					if !isFirst {
						defer secondSeen.Do(func() { close(second) })
						if capOne {
							w.WriteHeader(403)
							return true
						}
					}
					if !capOne && isFirst {
						<-ctx.Done()
						w.WriteHeader(503)
						return true
					}
					return false
				})
				a, b := newQueue(), newQueue()
				replies := make(chan []byte, 4)
				go connect(ctx, host, cfg[0], a, a.put)
				go striped(ctx, 2, host, cfg[1], b, func(p []byte) { replies <- bytes.Clone(p) })
				select {
				case <-second:
				case <-ctx.Done():
					t.Fatalf("second connection did not reach the relay: %v", ctx.Err())
				}
				for _, msg := range []string{"first", "second"} {
					b.put([]byte(msg))
					select {
					case p := <-replies:
						if string(p) != msg {
							t.Fatal("bad delivery")
						}
					case <-ctx.Done():
						t.Fatal(ctx.Err())
					}
				}
			})
		}
	}
}

// Stop reading a socket after its first payload. Continue offering work
// during lane startup. A different TCP connection must deliver before the
// first is released, even if the kernel buffers writes on the stalled one.
func TestActiveStripes(t *testing.T) {
	for _, https := range []bool{false, true} {
		t.Run(fmt.Sprint("https=", https), func(t *testing.T) {
			ctx, cancel := context.WithTimeout(t.Context(), 8*time.Second)
			defer cancel()
			got := make(chan string, 2)
			host, cfg, _ := testPair(t, https, func(w http.ResponseWriter, r *http.Request) bool {
				if https {
					packets, e := readBatch(r.Body)
					if e != nil || len(packets) == 0 {
						time.Sleep(20 * time.Millisecond)
						w.WriteHeader(200)
						return true
					}
				} else {
					u := websocket.Upgrader{}
					ws, e := u.Upgrade(w, r, nil)
					if e != nil {
						return true
					}
					defer ws.Close()
					ws.SetReadDeadline(time.Now().Add(5 * time.Second))
					if _, _, e = ws.ReadMessage(); e != nil {
						return true
					}
				}
				got <- r.RemoteAddr
				<-ctx.Done()
				return true
			})
			q := newQueue()
			go striped(ctx, 2, host, cfg[1], q, func([]byte) {})
			var first string
			tick := time.NewTicker(50 * time.Millisecond)
			defer tick.Stop()
			q.put([]byte{0})
			for {
				select {
				case <-tick.C:
					q.put([]byte{1})
				case a := <-got:
					if first == a {
						t.Fatal("both payloads used the same TCP socket")
					}
					if first != "" {
						return
					}
					first = a
				case <-ctx.Done():
					t.Fatal("stalled lane blocked traffic")
				}
			}
		})
	}
}

func TestFullQueueAfterDisconnect(t *testing.T) {
	for _, expired := range []int{0, 3, 64} {
		q := newQueue()
		for i := range q.slots {
			q.put([]byte{byte(i)})
		}
		for i := 0; i < expired; i++ {
			q.slots[i].expires = time.Time{}
		}
		for i := 0; i <= expired; i++ {
			q.put([]byte{byte(len(q.slots) + i)})
		}
		// Reconnect after a full backlog. Retain the live suffix in order,
		// then the new arrivals that fit. Drop the last overflow packet.
		var got []byte
		for {
			b := q.batch(context.Background(), false)
			if len(b) == 0 {
				break
			}
			ps, err := unpack(b)
			if err != nil {
				t.Fatal(err)
			}
			for _, p := range ps {
				got = append(got, p...)
			}
		}
		if len(got) != len(q.slots) {
			t.Fatalf("expired %d: got %d packets", expired, len(got))
		}
		for i, b := range got {
			if int(b) != expired+i {
				t.Fatalf("expired %d: packet %d = %d", expired, i, b)
			}
		}
	}
}
