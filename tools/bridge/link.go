package main

// Device link: USB CDC serial port + protocol v2 (docs/stream_protocol.md).

import (
	"bufio"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"log"
	"strconv"
	"strings"
	"sync"
	"time"

	"go.bug.st/serial"
	"go.bug.st/serial/enumerator"
)

const (
	usbVID = "303A"
	usbPID = "4001"

	msgStop        = 3
	msgStreamStart = 6
	msgSFRM        = 7
	msgStreamEnd   = 8
	msgStandby     = 9
	msgWake        = 10
)

var (
	errLinkClosed   = errors.New("device link closed")
	errBoardStalled = errors.New("board stopped releasing frames")
	errStartTimeout = errors.New("no reply to STREAM_START")
)

// FindPort returns the serial port of the board (VID 303A, PID 4001).
func FindPort() (string, error) {
	ports, err := enumerator.GetDetailedPortsList()
	if err != nil {
		return "", err
	}
	for _, p := range ports {
		if p.IsUSB && strings.EqualFold(p.VID, usbVID) && strings.EqualFold(p.PID, usbPID) {
			return p.Name, nil
		}
	}
	return "", fmt.Errorf("no USB device %s:%s found (is the board connected?)", usbVID, usbPID)
}

// ListPorts prints all serial ports, for -list-ports.
func ListPorts() error {
	ports, err := enumerator.GetDetailedPortsList()
	if err != nil {
		return err
	}
	for _, p := range ports {
		mark := ""
		if p.IsUSB && strings.EqualFold(p.VID, usbVID) && strings.EqualFold(p.PID, usbPID) {
			mark = "   <- P4 screen"
		}
		if p.IsUSB {
			fmt.Printf("%-16s USB %s:%s %s%s\n", p.Name, p.VID, p.PID, p.Product, mark)
		} else {
			fmt.Printf("%-16s\n", p.Name)
		}
	}
	return nil
}

// Link is one open connection to the board.
type Link struct {
	port serial.Port
	wmu  sync.Mutex // serialises whole messages

	mu        sync.Mutex
	streamSeq int  // seq of the pending STREAM_START, -1 if none
	started   bool // OK 6 received: CR lines are valid from here on
	consumed  uint32
	slots     uint32
	slotBytes uint32
	lastStats string

	credit  chan struct{} // poked on every CR
	startOK chan struct{} // closed... re-made per STREAM_START
	events  chan string   // EVT lines for the caller (non-blocking)
	dead    chan struct{} // closed when the reader stops
	err     error
}

// OpenLink opens the serial port and starts the reader goroutine.
func OpenLink(name string) (*Link, error) {
	p, err := serial.Open(name, &serial.Mode{BaudRate: 115200})
	if err != nil {
		return nil, err
	}
	// DTR on: the board then never overwrites queued replies (CR lines).
	_ = p.SetDTR(true)
	l := &Link{
		port:      p,
		streamSeq: -1,
		credit:    make(chan struct{}, 1),
		events:    make(chan string, 64),
		dead:      make(chan struct{}),
	}
	go l.readLoop()
	return l, nil
}

func (l *Link) Close() error {
	return l.port.Close()
}

// Dead is closed when the link is gone (cable pulled, board reset, Close).
func (l *Link) Dead() <-chan struct{} { return l.dead }

// Events delivers EVT lines from the board.
func (l *Link) Events() <-chan string { return l.events }

func (l *Link) readLoop() {
	defer close(l.dead)
	r := bufio.NewReader(l.port)
	for {
		line, err := r.ReadString('\n')
		if err != nil {
			l.err = err
			return
		}
		l.handleLine(strings.TrimSpace(line))
	}
}

func (l *Link) handleLine(line string) {
	f := strings.Fields(line)
	if len(f) == 0 {
		return
	}
	switch f[0] {
	case "CR": // CR <consumed> <slots>
		if len(f) < 3 {
			return
		}
		c, err1 := strconv.ParseUint(f[1], 10, 32)
		s, err2 := strconv.ParseUint(f[2], 10, 32)
		if err1 != nil || err2 != nil {
			return
		}
		l.mu.Lock()
		if l.started && uint32(c) > l.consumed {
			l.consumed = uint32(c)
			l.slots = uint32(s)
		}
		l.mu.Unlock()
		poke(l.credit)
	case "OK": // OK 6 <seq> slots=<n> slot_bytes=<b>
		if len(f) >= 3 && f[1] == strconv.Itoa(msgStreamStart) {
			seq, _ := strconv.Atoi(f[2])
			l.mu.Lock()
			if seq == l.streamSeq && !l.started {
				for _, kv := range f[3:] {
					k, v, _ := strings.Cut(kv, "=")
					n, _ := strconv.ParseUint(v, 10, 32)
					switch k {
					case "slots":
						l.slots = uint32(n)
					case "slot_bytes":
						l.slotBytes = uint32(n)
					}
				}
				l.started = true
				close(l.startOK)
			}
			l.mu.Unlock()
		}
	case "EVT":
		l.mu.Lock()
		started := l.started
		l.mu.Unlock()
		if !started {
			return // left over from before our STREAM_START (e.g. old GIF playback)
		}
		if len(f) >= 2 && f[1] == "sstats" {
			l.mu.Lock()
			l.lastStats = strings.Join(f[2:], " ")
			l.mu.Unlock()
		}
		select {
		case l.events <- line:
		default: // nobody listening fast enough: drop
		}
	}
}

func poke(c chan struct{}) {
	select {
	case c <- struct{}{}:
	default:
	}
}

// send writes one protocol message: "P4SC" | type | seq | len | payload.
func (l *Link) send(typ byte, seq uint16, payload []byte) error {
	var hdr [11]byte
	copy(hdr[:4], "P4SC")
	hdr[4] = typ
	binary.LittleEndian.PutUint16(hdr[5:], seq)
	binary.LittleEndian.PutUint32(hdr[7:], uint32(len(payload)))
	l.wmu.Lock()
	defer l.wmu.Unlock()
	if err := writeAll(l.port, hdr[:]); err != nil {
		return err
	}
	return writeAll(l.port, payload)
}

func writeAll(p serial.Port, b []byte) error {
	for len(b) > 0 {
		n, err := p.Write(b)
		if err != nil {
			return err
		}
		if n == 0 {
			return errors.New("serial write returned 0")
		}
		b = b[n:]
	}
	return nil
}

// StartStream sends STREAM_START and waits for "OK 6".  Credits restart at 0.
func (l *Link) StartStream(ctx context.Context, interval time.Duration, prebuffer int, seq uint16) error {
	l.mu.Lock()
	l.streamSeq = int(seq)
	l.started = false
	l.consumed = 0
	l.startOK = make(chan struct{})
	ok := l.startOK
	l.mu.Unlock()

	var p [6]byte
	binary.LittleEndian.PutUint32(p[0:], uint32(interval/time.Microsecond))
	binary.LittleEndian.PutUint16(p[4:], uint16(prebuffer))
	if err := l.send(msgStreamStart, seq, p[:]); err != nil {
		return err
	}
	select {
	case <-ok:
		return nil
	case <-l.dead:
		return errLinkClosed
	case <-ctx.Done():
		return ctx.Err()
	case <-time.After(3 * time.Second):
		return errStartTimeout
	}
}

// Geometry returns the slot count and size announced by the board.
func (l *Link) Geometry() (slots, slotBytes uint32) {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.slots, l.slotBytes
}

// Consumed is the board's cumulative count of released frames.
func (l *Link) Consumed() uint32 {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.consumed
}

// LastStats is the payload of the most recent "EVT sstats" line.
func (l *Link) LastStats() string {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.lastStats
}

// WaitCredit blocks until frame number `sent` may be sent
// (sent - consumed < slots).  If stall is non-zero and the board releases no
// frame for that long, errBoardStalled is returned so the caller can reset it.
func (l *Link) WaitCredit(ctx context.Context, sent uint32, stall time.Duration) error {
	warn := time.NewTicker(10 * time.Second)
	defer warn.Stop()

	var check <-chan time.Time
	var ticker *time.Ticker
	if stall > 0 {
		interval := stall / 2
		if interval > time.Second {
			interval = time.Second
		}
		if interval < 100*time.Millisecond {
			interval = 100 * time.Millisecond
		}
		ticker = time.NewTicker(interval)
		defer ticker.Stop()
		check = ticker.C
	}
	last := time.Now()

	for {
		l.mu.Lock()
		free := sent-l.consumed < l.slots
		l.mu.Unlock()
		if free {
			return nil
		}
		select {
		case <-l.credit:
			last = time.Now()
		case <-l.dead:
			return errLinkClosed
		case <-ctx.Done():
			return ctx.Err()
		case <-warn.C:
			log.Printf("board has not released a frame for 10 s (sent %d, consumed %d)", sent, l.Consumed())
		case <-check:
			if stall > 0 && time.Since(last) >= stall {
				return errBoardStalled
			}
		}
	}
}

// SendFrame sends one SFRM.
func (l *Link) SendFrame(seq uint16, jpg []byte) error {
	return l.send(msgSFRM, seq, jpg)
}

// EndStream asks the board to play out its buffer.
func (l *Link) EndStream(seq uint16) error { return l.send(msgStreamEnd, seq, nil) }

// Stop stops playback immediately (picture stays).
func (l *Link) Stop() error { return l.send(msgStop, 0, nil) }

// Standby blacks the screen and sends panel DISPOFF / turns the RGB backlight
// off.  STREAM_START/PLAY/FRM automatically wake the panel again.
func (l *Link) Standby() error { return l.send(msgStandby, 0, nil) }

// Wake switches the panel back on (it was kept black by Standby).
func (l *Link) Wake() error { return l.send(msgWake, 0, nil) }
