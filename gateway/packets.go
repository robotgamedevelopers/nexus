// SPDX-License-Identifier: AGPL-3.0-only
// readPacket and unpack from mas-bandwidth/rocketnet proxy/gateway.go
// ded779ec83e02f2d5d9a9606c8fc7c4ee846918f.
package main

import (
	"context"
	"encoding/binary"
	"errors"
	"io"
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
type queue chan packet

func newQueue() queue { return make(queue, 64) }
func (q queue) put(data []byte) {
	select {
	case q <- packet{append([]byte(nil), data...), time.Now().Add(5 * time.Second)}:
	default:
	}
}
func (q queue) batch(ctx context.Context, wait bool) []byte {
	var data []byte
	for i := 0; i < maxBatch; {
		var p packet
		if i == 0 && wait {
			select {
			case <-ctx.Done():
				return nil
			case p = <-q:
			}
		} else {
			select {
			case p = <-q:
			default:
				return data
			}
		}
		if time.Now().Before(p.expires) {
			data = binary.BigEndian.AppendUint16(data, uint16(len(p.data)))
			data = append(data, p.data...)
			i++
		}
	}
	return data
}
