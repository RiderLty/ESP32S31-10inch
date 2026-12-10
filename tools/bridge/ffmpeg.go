package main

// ffmpeg does all the picture work (decode any input, crop, rotate, scale,
// fixed frame rate, MJPEG encode); we only read the JPEG stream it writes.

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"os/exec"
	"strings"
	"sync/atomic"
	"time"
)

const (
	screenW = 800
	screenH = 1280
)

type VideoOptions struct {
	FFmpeg     string        // ffmpeg executable
	Input      string        // -i value: file, URL, "video=OBS Virtual Camera", /dev/video0 ...
	Format     string        // -f before -i: dshow, v4l2, gdigrab, x11grab, ... (optional)
	InputArgs  []string      // extra args before -i (e.g. -framerate 30 -video_size 1920x1080)
	Loop       bool          // loop a file input forever
	Realtime   bool          // -re: read a file at its native speed
	Crop       string        // ffmpeg crop "w:h:x:y" on the source picture (optional)
	Rotate     int           // clockwise: 0, 90, 180, 270
	Fit        string        // pad | fill | stretch
	FPS        int           // output frame rate (30)
	Quality    int           // mjpeg -q:v, 2 (best) .. 31
	ExtraVF    string        // appended to the filter chain (optional)
	InputStall time.Duration // restart ffmpeg if no output frame for this long
}

// filterChain builds the -vf value.
func (o *VideoOptions) filterChain() (string, error) {
	var f []string
	if o.Crop != "" {
		f = append(f, "crop="+o.Crop)
	}
	// Frame rate first: everything after it runs at most FPS times a second.
	f = append(f, fmt.Sprintf("fps=%d", o.FPS))
	switch o.Rotate {
	case 0:
	case 90:
		f = append(f, "transpose=clock")
	case 180:
		f = append(f, "hflip", "vflip")
	case 270:
		f = append(f, "transpose=cclock")
	default:
		return "", fmt.Errorf("rotate must be 0, 90, 180 or 270, not %d", o.Rotate)
	}
	// JPEG/JFIF is full-range YUV and that is what the board's decoder
	// expects; limited range would turn black into grey (16) on the panel.
	size := fmt.Sprintf("%d:%d", screenW, screenH)
	scale := "scale=" + size + ":out_range=full"
	switch o.Fit {
	case "pad": // whole picture, black bars
		f = append(f, scale+":force_original_aspect_ratio=decrease",
			fmt.Sprintf("pad=%s:(ow-iw)/2:(oh-ih)/2:black", size))
	case "fill": // fill the screen, crop the overflow
		f = append(f, scale+":force_original_aspect_ratio=increase", "crop="+size)
	case "stretch":
		f = append(f, scale)
	default:
		return "", fmt.Errorf("fit must be pad, fill or stretch, not %q", o.Fit)
	}
	f = append(f, "setsar=1", "format=yuv420p")
	if o.ExtraVF != "" {
		f = append(f, o.ExtraVF)
	}
	return strings.Join(f, ","), nil
}

// Args returns the complete ffmpeg command line (without the program).
func (o *VideoOptions) Args() ([]string, error) {
	vf, err := o.filterChain()
	if err != nil {
		return nil, err
	}
	a := []string{"-hide_banner", "-loglevel", "warning", "-nostdin"}
	if o.Loop {
		a = append(a, "-stream_loop", "-1")
	}
	if o.Realtime {
		a = append(a, "-re")
	}
	if o.Format != "" {
		a = append(a, "-f", o.Format)
	}
	a = append(a, o.InputArgs...)
	a = append(a, "-i", o.Input,
		"-an", "-sn", "-dn",
		"-vf", vf,
		"-c:v", "mjpeg", "-q:v", fmt.Sprint(o.Quality), "-color_range", "pc",
		"-f", "image2pipe", "-")
	return a, nil
}

// RunFFmpeg runs ffmpeg once and calls onFrame for every JPEG.  It returns
// nil at a clean end of the input.  If InputStall is non-zero, a source that
// produces no JPEG for that long is killed and reported as an error so the
// caller can restart it (network stream dropped, ffmpeg wedged, etc.).
func RunFFmpeg(ctx context.Context, o *VideoOptions, onFrame func([]byte)) error {
	args, err := o.Args()
	if err != nil {
		return err
	}

	runCtx, cancel := context.WithCancel(ctx)
	defer cancel()

	var lastFrame atomic.Int64
	lastFrame.Store(time.Now().UnixNano())
	var inputStalled atomic.Bool

	cmd := exec.CommandContext(runCtx, o.FFmpeg, args...)
	childAttrs(cmd)
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return err
	}
	stderr, err := cmd.StderrPipe()
	if err != nil {
		return err
	}
	if err := cmd.Start(); err != nil {
		return fmt.Errorf("start %s: %w", o.FFmpeg, err)
	}

	if o.InputStall > 0 {
		interval := o.InputStall / 2
		if interval < 100*time.Millisecond {
			interval = 100 * time.Millisecond
		}
		go func() {
			t := time.NewTicker(interval)
			defer t.Stop()
			for {
				select {
				case <-runCtx.Done():
					return
				case <-t.C:
					if time.Since(time.Unix(0, lastFrame.Load())) >= o.InputStall {
						inputStalled.Store(true)
						cancel()
						return
					}
				}
			}
		}()
	}

	go func() { // forward ffmpeg's own warnings
		s := bufio.NewScanner(stderr)
		for s.Scan() {
			log.Printf("ffmpeg: %s", s.Text())
		}
	}()

	jr := NewJPEGReader(stdout)
	var readErr error
	for {
		jpg, err := jr.Next()
		if err != nil {
			if !errors.Is(err, io.EOF) {
				readErr = err
			}
			break
		}
		lastFrame.Store(time.Now().UnixNano())
		onFrame(jpg)
	}
	_, _ = io.Copy(io.Discard, stdout) // let ffmpeg finish writing
	waitErr := cmd.Wait()
	switch {
	case ctx.Err() != nil:
		return ctx.Err()
	case inputStalled.Load():
		return fmt.Errorf("input stalled: no frame for %s", o.InputStall)
	case readErr != nil:
		return fmt.Errorf("reading ffmpeg output: %w", readErr)
	case waitErr != nil:
		return fmt.Errorf("ffmpeg: %w", waitErr)
	}
	return nil
}

// Produce feeds the queue from ffmpeg.  Live sources are restarted when they
// end or fail (camera unplugged, OBS stopped, RTMP publisher gone); a file
// input closes the queue at its end.
func Produce(ctx context.Context, o *VideoOptions, live bool, q *FrameQueue, st *Stats) {
	defer q.Close()
	for {
		err := RunFFmpeg(ctx, o, func(jpg []byte) {
			st.AddInput(len(jpg))
			q.Push(jpg)
		})
		if ctx.Err() != nil {
			return
		}
		if !live {
			if err != nil {
				log.Printf("input failed: %v", err)
			} else {
				log.Printf("input finished")
			}
			return
		}
		if err != nil {
			log.Printf("input lost: %v; retrying in 2 s", err)
		} else {
			log.Printf("input ended; retrying in 2 s")
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(2 * time.Second):
		}
	}
}
