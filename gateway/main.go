// SPDX-License-Identifier: AGPL-3.0-only
package main

import (
	"bytes"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"flag"
	"log"
	"net"
	"net/http"
	"net/netip"
	"os"
	"runtime"
	"time"
)

func pin(path string) []byte {
	b, err := os.ReadFile(path)
	if err != nil {
		log.Fatal(err)
	}
	block, _ := pem.Decode(b)
	if block == nil || block.Type != "CERTIFICATE" {
		log.Fatal("expected PEM leaf certificate")
	}
	if _, err = x509.ParseCertificate(block.Bytes); err != nil {
		log.Fatal(err)
	}
	return block.Bytes
}

func local(addr netip.Addr) bool {
	if addr.IsLoopback() {
		return true
	}
	addrs, err := net.InterfaceAddrs()
	if err != nil {
		return false
	}
	for _, a := range addrs {
		if p, e := netip.ParsePrefix(a.String()); e == nil && p.Addr().Unmap() == addr.Unmap() {
			return true
		}
	}
	return false
}

func bridge(ctx context.Context, c *net.UDPConn, host string, cfg *tls.Config, lanes int, onDemand bool) error {
	// The travelling endpoint pays no idle traffic while direct UDP works.
	// Studio stays reachable even without a packet from its local engine.
	var q *queue
	var shutdown func()
	start := func() {
		active, cancel := context.WithCancel(ctx)
		q = newQueue()
		done := make(chan struct{})
		go func() {
			striped(active, lanes, host, cfg, q, func(data []byte) { c.Write(data) })
			close(done)
		}()
		shutdown = func() { cancel(); <-done; q = nil }
	}
	if !onDemand {
		start()
	}
	defer func() {
		if q != nil {
			shutdown()
		}
	}()
	stop := context.AfterFunc(ctx, func() { c.Close() })
	defer stop()
	var buf [maxPacket + 1]byte
	for {
		n, err := c.Read(buf[:])
		if err != nil {
			if ctx.Err() != nil || errors.Is(err, net.ErrClosed) {
				return err
			}
			if onDemand && errors.Is(err, os.ErrDeadlineExceeded) {
				shutdown()
				c.SetReadDeadline(time.Time{})
				continue
			}
			// A local engine can stop and reopen on its configured port.
			time.Sleep(100 * time.Millisecond)
			continue
		}
		if n > 0 && n <= maxPacket {
			if q == nil {
				start()
			}
			if onDemand {
				c.SetReadDeadline(time.Now().Add(30 * time.Second))
			}
			q.put(buf[:n])
		}
	}
}

func main() {
	mode := flag.String("mode", "", "relay, studio or window")
	host := flag.String("relay", "", "relay host:port")
	ca := flag.String("ca", "", "trust roots (PEM)")
	cert := flag.String("cert", "", "local TLS certificate chain")
	key := flag.String("key", "", "local TLS key file")
	studio := flag.String("studio-cert", "", "relay's pinned Studio leaf certificate")
	window := flag.String("window-cert", "", "relay's pinned window leaf certificate")
	port := flag.Int("gateway-port", 0, "window loopback port (engine uses the next port)")
	target := flag.String("server", "", "local Studio SSP address:port")
	lanes := flag.Int("lanes", 3, "parallel TCP connections per endpoint (1 to 4)")
	flag.Parse()
	if *lanes < 1 || *lanes > 4 {
		log.Fatal("-lanes must be 1 to 4")
	}
	if _, _, err := net.SplitHostPort(*host); err != nil {
		log.Fatal("expected -relay host:port")
	}
	info, err := os.Lstat(*key)
	if err != nil || !info.Mode().IsRegular() || (runtime.GOOS != "windows" && info.Mode().Perm()&0077 != 0) {
		log.Fatal("expected an owner-only TLS key file")
	}
	pair, err := tls.LoadX509KeyPair(*cert, *key)
	if err != nil {
		log.Fatal(err)
	}
	roots := x509.NewCertPool()
	b, err := os.ReadFile(*ca)
	if err != nil || !roots.AppendCertsFromPEM(b) {
		log.Fatal("missing or invalid CA")
	}
	cfg := &tls.Config{MinVersion: tls.VersionTLS13, Certificates: []tls.Certificate{pair}, RootCAs: roots}
	var src, dst *net.UDPAddr
	switch *mode {
	case "relay":
		cfg.ClientCAs = roots
		cfg.ClientAuth = tls.RequireAndVerifyClientCert
		g := relay{cert: [2][]byte{pin(*studio), pin(*window)}, inbox: [2]*queue{newQueue(), newQueue()}}
		if bytes.Equal(g.cert[0], g.cert[1]) {
			log.Fatal("two distinct leaf certificates required")
		}
		s := http.Server{Addr: *host, Handler: &g, TLSConfig: cfg, ReadTimeout: 25 * time.Second, ReadHeaderTimeout: 8 * time.Second, WriteTimeout: 25 * time.Second, IdleTimeout: 45 * time.Second, MaxHeaderBytes: 8192}
		log.Fatal(s.ListenAndServeTLS("", ""))
	case "studio":
		a, e := netip.ParseAddrPort(*target)
		if e != nil || a.Port() == 0 || !local(a.Addr()) {
			log.Fatal("-server must name the local SSP listener")
		}
		dst = net.UDPAddrFromAddrPort(a)
	case "window":
		if *port < 1024 || *port > 65534 {
			log.Fatal("invalid -gateway-port")
		}
		src = &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: *port}
		dst = &net.UDPAddr{IP: src.IP, Port: *port + 1}
	default:
		flag.Usage()
		os.Exit(2)
	}
	c, err := net.DialUDP("udp", src, dst)
	if err != nil {
		log.Fatal(err)
	}
	log.Fatal(bridge(context.Background(), c, *host, cfg, *lanes, *mode == "window"))
}
