//go:build linux

package main

import (
	"os/exec"
	"syscall"
)

// childAttrs makes the kernel kill ffmpeg if the bridge dies (even by
// SIGKILL), so a crashed bridge never leaves a capture device busy.
func childAttrs(cmd *exec.Cmd) {
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
}
