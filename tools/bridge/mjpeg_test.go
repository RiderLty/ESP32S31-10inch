package main

import (
	"bytes"
	"errors"
	"image"
	"image/color"
	"image/jpeg"
	"io"
	"math/rand"
	"testing"
)

// noisyJPEG returns a JPEG whose entropy data is full of FF00 stuffing.
func noisyJPEG(t *testing.T, seed int64) []byte {
	t.Helper()
	rng := rand.New(rand.NewSource(seed))
	img := image.NewRGBA(image.Rect(0, 0, 96, 64))
	for i := range img.Pix {
		img.Pix[i] = byte(rng.Intn(256))
	}
	img.Set(0, 0, color.RGBA{255, 255, 255, 255})
	var b bytes.Buffer
	if err := jpeg.Encode(&b, img, &jpeg.Options{Quality: 95}); err != nil {
		t.Fatal(err)
	}
	if !bytes.Contains(b.Bytes(), []byte{0xFF, 0x00}) {
		t.Fatal("test image has no byte stuffing; pick another seed")
	}
	return b.Bytes()
}

func TestSplitsConcatenatedFrames(t *testing.T) {
	frames := [][]byte{noisyJPEG(t, 1), noisyJPEG(t, 2), noisyJPEG(t, 3)}
	var stream bytes.Buffer
	stream.Write([]byte{0x00, 0xFF, 0x12, 0xFF}) // garbage before the first SOI
	for _, f := range frames {
		stream.Write(f)
	}

	r := NewJPEGReader(&stream)
	for i, want := range frames {
		got, err := r.Next()
		if err != nil {
			t.Fatalf("frame %d: %v", i, err)
		}
		if !bytes.Equal(got, want) {
			t.Fatalf("frame %d: got %d bytes, want %d", i, len(got), len(want))
		}
		if _, err := jpeg.Decode(bytes.NewReader(got)); err != nil {
			t.Fatalf("frame %d does not decode: %v", i, err)
		}
	}
	if _, err := r.Next(); err != io.EOF {
		t.Fatalf("want io.EOF at the end, got %v", err)
	}
}

func TestTruncatedFrame(t *testing.T) {
	f := noisyJPEG(t, 4)
	r := NewJPEGReader(bytes.NewReader(f[:len(f)/2]))
	if _, err := r.Next(); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("want ErrUnexpectedEOF, got %v", err)
	}
}

func TestRestartMarkersAndFill(t *testing.T) {
	// Minimal hand-made layout: SOI, SOS segment, data with RST0 + fill FFs, EOI.
	f := []byte{
		0xFF, 0xD8,
		0xFF, 0xDA, 0x00, 0x04, 0xAA, 0xBB, // SOS with 2 payload bytes
		0x11, 0xFF, 0x00, 0x22, 0xFF, 0xD0, 0x33, // data, stuffed FF, RST0
		0xFF, 0xFF, 0xD9, // fill FF then EOI
	}
	got, err := NewJPEGReader(bytes.NewReader(f)).Next()
	if err != nil {
		t.Fatal(err)
	}
	want := append(append([]byte{}, f[:15]...), 0xFF, 0xD9)
	if !bytes.Equal(got, want) {
		t.Fatalf("got % X\nwant % X", got, want)
	}
}
