// SPDX-License-Identifier: AGPL-3.0-only
package main

import (
	"bytes"
	"context"
	"crypto/tls"
	"io"
	"net/http"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

// One pair per listener. The sender cannot supply a destination, role or session ID.
type relay struct {
	cert  [2][]byte
	inbox [2]*queue
}

func (g *relay) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	role := -1
	if r.TLS != nil && len(r.TLS.VerifiedChains) > 0 {
		for i, c := range g.cert {
			if bytes.Equal(c, r.TLS.PeerCertificates[0].Raw) {
				role = i
			}
		}
	}
	if role < 0 || r.Header.Get("Origin") != "" {
		w.WriteHeader(http.StatusForbidden)
		return
	}
	in, out := g.inbox[role], g.inbox[1-role]
	w.Header().Set("Cache-Control", "no-store")
	switch {
	case r.URL.Path == "/socket" && r.Method == "GET":
		u := websocket.Upgrader{HandshakeTimeout: 8 * time.Second}
		ws, err := u.Upgrade(w, r, nil)
		if err == nil {
			socket(r.Context(), ws, in, out.put)
		}
	case r.URL.Path == "/exchange" && r.Method == "POST":
		ps, err := readBatch(r.Body)
		if err != nil {
			w.WriteHeader(400)
			return
		}
		for _, p := range ps {
			out.put(p)
		}
		// Each poll is full duplex at the packet level. Even one TCP connection
		// can carry both directions. A write never waits on a second socket.
		ctx, cancel := context.WithTimeout(r.Context(), 750*time.Millisecond)
		defer cancel()
		w.Header().Set("Content-Type", "application/octet-stream")
		w.Write(in.batch(ctx, len(ps) == 0))
	default:
		http.NotFound(w, r)
	}
}

func readBatch(r io.Reader) ([][]byte, error) {
	data, err := io.ReadAll(io.LimitReader(r, maxBody+1))
	if err != nil {
		return nil, err
	}
	return unpack(data)
}

func socket(parent context.Context, ws *websocket.Conn, send *queue, recv func([]byte)) (responsive bool) {
	ctx, cancel := context.WithCancel(parent)
	done := make(chan struct{})
	go func() {
		defer close(done)
		defer ws.Close()
		ping := time.NewTicker(10 * time.Second)
		defer ping.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-ping.C:
				if ws.WriteControl(websocket.PingMessage, nil, time.Now().Add(5*time.Second)) != nil {
					return
				}
			case <-send.ready:
				p := send.take()
				if !time.Now().Before(p.expires) {
					continue
				}
				ws.SetWriteDeadline(time.Now().Add(8 * time.Second))
				if ws.WriteMessage(websocket.BinaryMessage, p.data) != nil {
					return
				}
			}
		}
	}()
	defer func() { cancel(); <-done }()
	ws.SetReadLimit(maxPacket)
	renew := func(string) error { return ws.SetReadDeadline(time.Now().Add(30 * time.Second)) }
	ws.SetPongHandler(func(data string) error {
		responsive = true
		return renew(data)
	})
	var buf [maxPacket + 1]byte
	for {
		renew("")
		kind, r, err := ws.NextReader()
		if err != nil || kind != websocket.BinaryMessage {
			return
		}
		n := readPacket(r, &buf)
		if n == 0 {
			return
		}
		responsive = true
		recv(buf[:n])
	}
}

// Each lane owns its own TCP connection. Workers take packets from a shared
// bounded queue only when ready, so losing a lane needs no renegotiation.
func poll(ctx context.Context, client *http.Client, url string, send *queue, recv func([]byte)) (ready bool) {
	// A refused extra connection must not consume a packet from the working lane.
	for ctx.Err() == nil {
		var data []byte
		if ready {
			data = send.batch(ctx, false)
		}
		r, err := http.NewRequestWithContext(ctx, "POST", url, bytes.NewReader(data))
		if err != nil {
			return
		}
		r.Header.Set("Content-Type", "application/octet-stream")
		resp, err := client.Do(r)
		if err != nil {
			return
		}
		packets, err := readBatch(resp.Body)
		resp.Body.Close()
		if err != nil || resp.StatusCode != 200 {
			return
		}
		ready = true
		for _, p := range packets {
			recv(p)
		}
	}
	return
}

func striped(ctx context.Context, lanes int, host string, cfg *tls.Config, send *queue, recv func([]byte)) {
	var workers sync.WaitGroup
	for i := 0; i < lanes; i++ {
		workers.Go(func() {
			select {
			case <-ctx.Done():
				return
			case <-time.After(time.Duration(i) * 200 * time.Millisecond):
			}
			connect(ctx, host, cfg, send, recv)
		})
	}
	workers.Wait()
}

// An upgraded socket can stay silent until its entire read deadline expires.
// Elapsed time alone does not establish that the lane worked.
func shouldPoll(responsive bool, elapsed time.Duration, resp *http.Response) bool {
	return (!responsive || elapsed < 30*time.Second) &&
		(resp == nil || resp.StatusCode != http.StatusUnauthorized && resp.StatusCode != http.StatusForbidden)
}

func connect(ctx context.Context, host string, cfg *tls.Config, send *queue, recv func([]byte)) {
	d := websocket.Dialer{TLSClientConfig: cfg, HandshakeTimeout: 8 * time.Second}
	c := &http.Client{Transport: &http.Transport{TLSClientConfig: cfg, DisableCompression: true, MaxConnsPerHost: 1, MaxIdleConnsPerHost: 1},
		Timeout: 25 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	defer c.CloseIdleConnections()
	backoff := time.Second
	for ctx.Err() == nil {
		started := time.Now()
		ws, resp, err := d.DialContext(ctx, "wss://"+host+"/socket", nil)
		if resp != nil {
			resp.Body.Close()
		}
		responsive := false
		if err == nil {
			started = time.Now()
			responsive = socket(ctx, ws, send, recv)
		}
		// Both paths require the same verified server and pinned client identity.
		if ctx.Err() == nil && shouldPoll(responsive, time.Since(started), resp) {
			started = time.Now()
			responsive = poll(ctx, c, "https://"+host+"/exchange", send, recv)
		}
		c.CloseIdleConnections()
		if responsive && time.Since(started) >= 30*time.Second {
			backoff = time.Second
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(backoff):
		}
		backoff = min(time.Minute, backoff*2)
	}
}
