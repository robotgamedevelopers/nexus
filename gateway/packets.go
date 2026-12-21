// SPDX-License-Identifier: AGPL-3.0-only
// readPacket and unpack from mas-bandwidth/rocketnet proxy/gateway.go
// ded779ec83e02f2d5d9a9606c8fc7c4ee846918f.
package main

import (
	"context"
	"encoding/binary"
	"errors"
	"io"
	"sync"
	"time"
)

const (
	maxPacket = 1452
	maxBatch  = 16
	maxBody   = (maxPacket + 2) * maxBatch
)

// WebSocket messages may span frames. Only a clean message boundary
// completes a packet, including a packet of exactly maxPacket bytes.
func readPacket(r io.Reader, buf *[maxPacket + 1]byte) int {
	n := 0
	for {
		k, err := r.Read(buf[n:])
		n += k
		if n > maxPacket {
			return 0
		}
		if err == io.EOF {
			return n
		}
		if err != nil {
			return 0
		}
	}
}

func unpack(data []byte) ([][]byte, error) {
	packets := make([][]byte, 0, maxBatch)
	for len(data) > 0 {
		if len(data) < 2 || len(packets) == maxBatch {
			return nil, errors.New("invalid batch")
		}
		n := int(binary.BigEndian.Uint16(data))
		data = data[2:]
		if n == 0 || n > maxPacket || n > len(data) {
			return nil, errors.New("invalid packet")
		}
		packets = append(packets, data[:n])
		data = data[n:]
	}
	return packets, nil
}

// SSP owns retransmission. Drop stale datagrams instead of building up
// minutes of work behind a disconnected receiver.
type packet struct {
	data    []byte
	expires time.Time
}

// Each occupied slot has one token, either queued or claimed by a reader.
// A full queue can replace an expired head without stealing a live packet
// from another lane or changing the number of tokens.
type queue struct {
	mu         sync.Mutex
	slots      [64]packet
	head, size int
	ready      chan struct{}
}

func newQueue() *queue {
	q := &queue{}
	q.ready = make(chan struct{}, len(q.slots))
	return q
}

func (q *queue) put(data []byte) {
	q.mu.Lock()
	defer q.mu.Unlock()
	now := time.Now()
	full := q.size == len(q.slots)
	if full && now.Before(q.slots[q.head].expires) {
		return
	}
	tail := (q.head + q.size) % len(q.slots)
	q.slots[tail] = packet{append([]byte(nil), data...), now.Add(5 * time.Second)}
	if full {
		q.head = (q.head + 1) % len(q.slots)
		return
	}
	q.size++
	q.ready <- struct{}{}
}

// Call only after receiving one token from ready.
func (q *queue) take() packet {
	q.mu.Lock()
	defer q.mu.Unlock()
	p := q.slots[q.head]
	q.slots[q.head] = packet{}
	q.head = (q.head + 1) % len(q.slots)
	q.size--
	return p
}

func (q *queue) batch(ctx context.Context, wait bool) []byte {
	var data []byte
	for i := 0; i < maxBatch; {
		if i == 0 && wait {
			select {
			case <-ctx.Done():
				return nil
			case <-q.ready:
			}
		} else {
			select {
			case <-q.ready:
			default:
				return data
			}
		}
		p := q.take()
		if time.Now().Before(p.expires) {
			data = binary.BigEndian.AppendUint16(data, uint16(len(p.data)))
			data = append(data, p.data...)
			i++
		}
	}
	return data
}
