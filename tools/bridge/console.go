package main

import (
	"bufio"
	"context"
	"log"
	"os"
	"strings"
	"sync/atomic"
)

// readConsole reads control words from stdin while p4bridge runs:
//
//	standby / off   black the screen and switch the panel off (stream keeps
//	                running underneath, so wake is instant)
//	wake / on       panel back on
//	stop            stop playback, keep the last picture
//	quit / exit / q exit gracefully (same as Ctrl+C, i.e. standby-on-exit)
//
// When stdin is not a terminal (systemd, NSSM, a pipe) EOF simply ends the
// reader; the bridge keeps running.
func readConsole(ctx context.Context, cur *atomic.Pointer[Link], cancel context.CancelFunc) {
	scanner := bufio.NewScanner(os.Stdin)
	for scanner.Scan() {
		if ctx.Err() != nil {
			return
		}
		word := strings.ToLower(strings.TrimSpace(scanner.Text()))
		if word == "" {
			continue
		}

		switch word {
		case "quit", "exit", "q", "byebye":
			cancel()
			return
		default:
		}

		link := cur.Load()
		if link == nil {
			log.Printf("console: no board link yet")
			continue
		}

		switch word {
		case "standby", "off", "sleep":
			if err := link.Standby(); err != nil {
				log.Printf("console: standby failed: %v", err)
			} else {
				log.Printf("console: standby sent")
			}
		case "wake", "on":
			if err := link.Wake(); err != nil {
				log.Printf("console: wake failed: %v", err)
			} else {
				log.Printf("console: wake sent")
			}
		case "stop":
			if err := link.Stop(); err != nil {
				log.Printf("console: stop failed: %v", err)
			} else {
				log.Printf("console: stop sent")
			}
		case "help", "?":
			log.Printf("console: commands: standby | wake | stop | quit")
		default:
			log.Printf("console: unknown command %q (standby | wake | stop | quit)", word)
		}
	}
}
