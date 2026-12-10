// p4bridge: any video input -> ffmpeg (crop/rotate/scale, fixed fps, MJPEG)
// -> USB CDC -> ESP32-P4 serial screen (stream mode, docs/stream_protocol.md).
//
// Examples:
//
//	p4bridge -i movie.mp4
//	p4bridge -i movie.mp4 -loop -rotate 90 -fit fill
//	p4bridge -f v4l2 -i /dev/video0                          # Linux camera / OBS v4l2loopback
//	p4bridge -f dshow -i "video=OBS Virtual Camera"          # Windows OBS virtual camera
//	p4bridge -i rtmp://0.0.0.0:1935/live/screen -iargs "-listen 1"   # OBS "Custom" RTMP server
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"log"
	"os"
	"os/signal"
	"strings"
	"sync/atomic"
	"syscall"
	"time"
)

type config struct {
	video         VideoOptions
	port          string
	mode          string
	prebuffer     int
	queueLen      int
	statsIvl      time.Duration
	boardStall    time.Duration
	resetCmd      string
	resetWait     time.Duration
	standbyOnExit bool
	console       bool
}

func main() {
	log.SetFlags(log.Ltime)
	var c config
	var iargs string
	var listPorts, dryRun bool

	flag.StringVar(&c.video.Input, "i", "", "input: file, URL (rtmp://, srt://, udp://, rtsp://), device")
	flag.StringVar(&c.video.Format, "f", "", "input format for devices: v4l2, dshow, x11grab, gdigrab, ...")
	flag.StringVar(&iargs, "iargs", "", "extra ffmpeg input options, e.g. \"-listen 1\" or \"-framerate 30\"")
	flag.BoolVar(&c.video.Loop, "loop", false, "loop a file input forever")
	flag.BoolVar(&c.video.Realtime, "re", false, "read a file input at its native speed (ffmpeg -re)")
	flag.StringVar(&c.video.Crop, "crop", "", "crop the source first, ffmpeg syntax w:h:x:y (e.g. 1080:1080:420:0)")
	flag.IntVar(&c.video.Rotate, "rotate", 0, "rotate clockwise: 0, 90, 180, 270")
	flag.StringVar(&c.video.Fit, "fit", "pad", "fit to 800x1280: pad (black bars), fill (crop overflow), stretch")
	flag.IntVar(&c.video.FPS, "fps", 30, "output frame rate")
	flag.IntVar(&c.video.Quality, "q", 5, "JPEG quality, ffmpeg -q:v 2 (best) .. 31")
	flag.StringVar(&c.video.ExtraVF, "vf", "", "extra ffmpeg filters appended to the chain")
	flag.StringVar(&c.video.FFmpeg, "ffmpeg", "ffmpeg", "ffmpeg executable")
	flag.StringVar(&c.port, "port", "", "serial port (default: auto-detect USB 303A:4001)")
	flag.StringVar(&c.mode, "mode", "auto", "auto | live (drop frames, never block the input) | file (never drop)")
	flag.IntVar(&c.prebuffer, "prebuffer", 30, "frames the board buffers before playing / after an underrun")
	flag.IntVar(&c.queueLen, "queue", 60, "host-side frame queue length")
	flag.DurationVar(&c.statsIvl, "stats", 5*time.Second, "statistics interval (0 = off)")
	flag.DurationVar(&c.video.InputStall, "input-stall", 15*time.Second, "restart ffmpeg if no input frame for this long (live inputs; 0 = off)")
	flag.DurationVar(&c.boardStall, "board-stall", 20*time.Second, "reset the board if it releases no frames for this long (0 = off)")
	flag.StringVar(&c.resetCmd, "reset-cmd", "", "shell command used to reset the board after a stall, e.g. esptool ...")
	flag.DurationVar(&c.resetWait, "reset-wait", 3*time.Second, "wait after -reset-cmd before reconnecting")
	flag.BoolVar(&c.standbyOnExit, "standby-on-exit", true, "black the screen (panel off) when p4bridge stops")
	flag.BoolVar(&c.console, "console", true, "read standby/wake/stop/quit commands from stdin")
	flag.BoolVar(&listPorts, "list-ports", false, "list serial ports and exit")
	flag.BoolVar(&dryRun, "dry-run", false, "print the ffmpeg command and exit")
	flag.Usage = func() {
		fmt.Fprintf(flag.CommandLine.Output(), "usage: p4bridge -i <input> [options]\n\n")
		flag.PrintDefaults()
	}
	flag.Parse()
	c.video.InputArgs = strings.Fields(iargs)

	if listPorts {
		if err := ListPorts(); err != nil {
			log.Fatal(err)
		}
		return
	}
	if c.video.Input == "" {
		flag.Usage()
		os.Exit(2)
	}
	if dryRun {
		args, err := c.video.Args()
		if err != nil {
			log.Fatal(err)
		}
		fmt.Println(c.video.FFmpeg, quoteArgs(args))
		return
	}
	if err := run(c); err != nil && !errors.Is(err, context.Canceled) {
		log.Fatal(err)
	}
}

func run(c config) error {
	if _, err := c.video.Args(); err != nil { // validate options before anything starts
		return err
	}
	live := isLive(c)
	if !live {
		c.video.InputStall = 0 // a file source may legitimately wait on a full board queue
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()

	q := NewFrameQueue(c.queueLen, live)
	st := &Stats{}
	var cur atomic.Pointer[Link]
	if c.console {
		go readConsole(ctx, &cur, cancel)
	}

	log.Printf("input %q (%s mode), %d fps, rotate %d, fit %s, q %d",
		c.video.Input, map[bool]string{true: "live", false: "file"}[live], c.video.FPS, c.video.Rotate, c.video.Fit, c.video.Quality)

	go Produce(ctx, &c.video, live, q, st)
	if c.statsIvl > 0 {
		go report(ctx, c.statsIvl, q, st, &cur)
	}
	return sessions(ctx, c, q, st, &cur)
}

// isLive decides whether frames may be dropped on the host side.
func isLive(c config) bool {
	switch c.mode {
	case "live":
		return true
	case "file":
		return false
	}
	if c.video.Format != "" {
		return true // capture devices
	}
	for _, s := range []string{"rtmp://", "rtmps://", "srt://", "udp://", "rtp://", "rtsp://", "tcp://", "http://", "https://"} {
		if strings.HasPrefix(strings.ToLower(c.video.Input), s) {
			return true
		}
	}
	return false
}

// sessions keeps a stream to the board alive: (re)connect, STREAM_START,
// send frames under credit control; on a lost link start over.
func sessions(ctx context.Context, c config, q *FrameQueue, st *Stats, cur *atomic.Pointer[Link]) error {
	var pending []byte // popped but not delivered when the link died
	failures := 0
	var lastReset time.Time

	for {
		name := c.port
		if name == "" {
			var err error
			if name, err = FindPort(); err != nil {
				failures++
				log.Printf("%v; retrying (%d)", err, failures)
				if maybeResetBoard(ctx, c, &lastReset, failures,
					fmt.Errorf("cannot find board: %w", err), false) {
					failures = 0
					if sleepCtx(ctx, c.resetWait) != nil {
						return ctx.Err()
					}
				} else if sleepCtx(ctx, 2*time.Second) != nil {
					return ctx.Err()
				}
				continue
			}
		}
		link, err := OpenLink(name)
		if err != nil {
			failures++
			log.Printf("open %s: %v; retrying (%d)", name, err, failures)
			if maybeResetBoard(ctx, c, &lastReset, failures,
				fmt.Errorf("cannot open board: %w", err), false) {
				failures = 0
				if sleepCtx(ctx, c.resetWait) != nil {
					return ctx.Err()
				}
			} else if sleepCtx(ctx, 2*time.Second) != nil {
				return ctx.Err()
			}
			continue
		}

		cur.Store(link)
		sessionStart := time.Now()
		err = stream(ctx, c, link, q, st, &pending)
		cur.Store(nil)
		if ctx.Err() != nil {
			if c.standbyOnExit {
				_ = link.Standby()
			} else {
				_ = link.Stop() // keep the last picture, stop playing
			}
			time.Sleep(100 * time.Millisecond)
			link.Close()
			return ctx.Err()
		}
		link.Close()
		if err == nil {
			return nil // input finished and the board played everything
		}

		// A long healthy session should not count toward startup failures.
		if time.Since(sessionStart) > 30*time.Second {
			failures = 0
		}
		failures++
		log.Printf("link to %s lost: %v; reconnecting (%d)", name, err, failures)

		immediate := errors.Is(err, errBoardStalled)
		if maybeResetBoard(ctx, c, &lastReset, failures, err, immediate) {
			failures = 0
			if sleepCtx(ctx, c.resetWait) != nil {
				return ctx.Err()
			}
			continue
		}
		if sleepCtx(ctx, time.Second) != nil {
			return ctx.Err()
		}
	}
}

// maybeResetBoard runs the configured reset command after a board stall (or
// three consecutive link failures).  A 30 s cooldown prevents a reboot loop
// if the board never comes back.
func maybeResetBoard(ctx context.Context, c config, lastReset *time.Time, failures int, reason error, immediate bool) bool {
	if c.resetCmd == "" {
		if immediate {
			log.Printf("board watchdog: %v; set -reset-cmd to enable automatic recovery", reason)
		}
		return false
	}
	if !immediate && failures < 3 {
		return false
	}
	if time.Since(*lastReset) < 30*time.Second {
		return false
	}
	*lastReset = time.Now()
	log.Printf("board watchdog: %v; running reset command", reason)
	if err := runResetCommand(ctx, c.resetCmd); err != nil {
		log.Printf("reset command failed: %v", err)
		return false
	}
	return true
}

func stream(ctx context.Context, c config, link *Link, q *FrameQueue, st *Stats, pending *[]byte) error {
	interval := time.Second / time.Duration(c.video.FPS)
	if err := link.StartStream(ctx, interval, c.prebuffer, uint16(time.Now().UnixNano())); err != nil {
		return err
	}
	slots, slotBytes := link.Geometry()
	log.Printf("board ready: %d slots x %d KB, prebuffer %d frames", slots, slotBytes/1024, c.prebuffer)

	done := make(chan struct{})
	go func() { // board events
		for {
			select {
			case ev := <-link.Events():
				switch {
				case strings.HasPrefix(ev, "EVT sstats"):
					// shown by the periodic report
				case strings.HasPrefix(ev, "EVT stream_done"):
					close(done)
					return
				default:
					log.Printf("board: %s", ev)
				}
			case <-link.Dead():
				return
			}
		}
	}()

	var sent uint32
	for {
		f := *pending
		*pending = nil
		if f == nil {
			var ok bool
			if f, ok = q.Pop(); !ok {
				return finish(ctx, link, uint16(sent), done, c, interval)
			}
		}
		if uint32(len(f)) > slotBytes {
			if st.tooBig.Add(1) == 1 {
				log.Printf("frame of %d KB exceeds the board's %d KB slot, dropped (raise -q)", len(f)/1024, slotBytes/1024)
			}
			continue
		}
		if err := link.WaitCredit(ctx, sent, c.boardStall); err != nil {
			*pending = f
			return err
		}
		if err := link.SendFrame(uint16(sent), f); err != nil {
			*pending = f
			return err
		}
		sent++
		st.AddSent(len(f))
	}
}

// finish ends a file stream: STREAM_END, then wait until the board played it.
func finish(ctx context.Context, link *Link, seq uint16, done chan struct{}, c config, interval time.Duration) error {
	if err := link.EndStream(seq); err != nil {
		return err
	}
	slots, _ := link.Geometry()
	limit := time.Duration(slots)*interval + 10*time.Second
	log.Printf("input done, waiting for the board to play its buffer")
	select {
	case <-done:
		log.Printf("board finished playing")
		return nil
	case <-link.Dead():
		return errLinkClosed
	case <-ctx.Done():
		return ctx.Err()
	case <-time.After(limit):
		return fmt.Errorf("board did not report stream_done within %s", limit)
	}
}

func report(ctx context.Context, every time.Duration, q *FrameQueue, st *Stats, cur *atomic.Pointer[Link]) {
	t := time.NewTicker(every)
	defer t.Stop()
	lastIn, lastSent, lastBytes := st.inFrames.Load(), st.sentFrames.Load(), st.sentBytes.Load()
	for {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
		in, sent, bytes := st.inFrames.Load(), st.sentFrames.Load(), st.sentBytes.Load()
		sec := every.Seconds()
		avgKB := 0.0
		if sent > lastSent {
			avgKB = float64(bytes-lastBytes) / float64(sent-lastSent) / 1024
		}
		board := "not connected"
		if l := cur.Load(); l != nil {
			if board = l.LastStats(); board == "" {
				board = "-"
			}
		}
		log.Printf("in %.1f fps | sent %.1f fps %.2f MB/s avg %.0f KB | queue %d dropped %d toobig %d | board: %s",
			float64(in-lastIn)/sec, float64(sent-lastSent)/sec, float64(bytes-lastBytes)/sec/1e6, avgKB,
			q.Len(), q.Dropped(), st.tooBig.Load(), board)
		lastIn, lastSent, lastBytes = in, sent, bytes
	}
}

func sleepCtx(ctx context.Context, d time.Duration) error {
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-time.After(d):
		return nil
	}
}

func quoteArgs(a []string) string {
	out := make([]string, len(a))
	for i, s := range a {
		if strings.ContainsAny(s, " \"'()=,:") {
			out[i] = "'" + strings.ReplaceAll(s, "'", `'\''`) + "'"
		} else {
			out[i] = s
		}
	}
	return strings.Join(out, " ")
}
