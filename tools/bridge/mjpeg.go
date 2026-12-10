package main

import (
	"bufio"
	"errors"
	"fmt"
	"io"
)

// maxJPEG bounds a single frame so a corrupt stream cannot eat all memory.
const maxJPEG = 8 << 20

var errTooBig = errors.New("jpeg frame larger than 8 MB")

// JPEGReader splits a concatenated JPEG stream (ffmpeg "-f image2pipe -c:v
// mjpeg") into frames by walking the marker structure: it does not rely on
// the first FFD9 it sees, so byte stuffing (FF00), restart markers and
// multiple scans are handled correctly.
type JPEGReader struct {
	r *bufio.Reader
}

func NewJPEGReader(r io.Reader) *JPEGReader {
	return &JPEGReader{r: bufio.NewReaderSize(r, 1<<20)}
}

// Next returns the next complete JPEG (SOI..EOI).  Garbage before an SOI is
// skipped.  io.EOF is returned at a clean end of stream.
func (j *JPEGReader) Next() ([]byte, error) {
	if err := j.syncSOI(); err != nil {
		return nil, err
	}
	buf := make([]byte, 0, 256<<10)
	buf = append(buf, 0xFF, 0xD8)

	m, err := j.readMarker()
	for {
		if err != nil {
			return nil, unexpected(err)
		}
		buf = append(buf, 0xFF, m)
		if m == 0xD9 { // EOI
			return buf, nil
		}
		if m == 0x01 || (m >= 0xD0 && m <= 0xD7) { // markers without a length field
			m, err = j.readMarker()
			continue
		}

		var lb [2]byte
		if _, err = io.ReadFull(j.r, lb[:]); err != nil {
			continue
		}
		n := int(lb[0])<<8 | int(lb[1])
		if n < 2 {
			return nil, fmt.Errorf("jpeg: bad segment length %d for marker %02X", n, m)
		}
		if len(buf)+n > maxJPEG {
			return nil, errTooBig
		}
		buf = append(buf, lb[0], lb[1])
		start := len(buf)
		buf = append(buf, make([]byte, n-2)...)
		if _, err = io.ReadFull(j.r, buf[start:]); err != nil {
			continue
		}

		if m == 0xDA { // SOS: entropy-coded data runs up to the next real marker
			buf, m, err = j.scanData(buf)
		} else {
			m, err = j.readMarker()
		}
	}
}

// syncSOI discards bytes until FF D8.
func (j *JPEGReader) syncSOI() error {
	prev := byte(0)
	for {
		b, err := j.r.ReadByte()
		if err != nil {
			return err
		}
		if prev == 0xFF && b == 0xD8 {
			return nil
		}
		prev = b
	}
}

// readMarker reads FF (fill FFs allowed) and returns the marker code.
func (j *JPEGReader) readMarker() (byte, error) {
	b, err := j.r.ReadByte()
	if err != nil {
		return 0, err
	}
	if b != 0xFF {
		return 0, fmt.Errorf("jpeg: expected a marker, got %02X", b)
	}
	for {
		if b, err = j.r.ReadByte(); err != nil {
			return 0, err
		}
		if b != 0xFF {
			return b, nil
		}
	}
}

// scanData appends entropy-coded bytes to buf and returns the code of the
// marker that ends the scan (its FF xx is consumed, not appended).
func (j *JPEGReader) scanData(buf []byte) ([]byte, byte, error) {
	for {
		b, err := j.r.ReadByte()
		if err != nil {
			return nil, 0, err
		}
		if b != 0xFF {
			buf = append(buf, b)
			if len(buf) > maxJPEG {
				return nil, 0, errTooBig
			}
			continue
		}
		n, err := j.r.ReadByte()
		for err == nil && n == 0xFF { // fill bytes
			n, err = j.r.ReadByte()
		}
		if err != nil {
			return nil, 0, err
		}
		if n == 0x00 || (n >= 0xD0 && n <= 0xD7) { // stuffed FF or restart marker
			buf = append(buf, 0xFF, n)
			continue
		}
		return buf, n, nil
	}
}

func unexpected(err error) error {
	if err == io.EOF {
		return io.ErrUnexpectedEOF
	}
	return err
}
