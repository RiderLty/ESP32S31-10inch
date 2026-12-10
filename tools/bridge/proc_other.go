//go:build !linux

package main

import "os/exec"

// childAttrs: elsewhere ffmpeg exits on its own once our stdout pipe closes.
func childAttrs(cmd *exec.Cmd) {}
