package main

import (
	"context"
	"fmt"
	"log"
	"os/exec"
	"runtime"
	"strings"
	"time"
)

// runResetCommand executes the user-supplied board reset command.  It is a
// shell command because the same binary runs on Windows (COM36) and Linux
// (/dev/ttyACM...), and esptool arguments differ slightly between setups.
func runResetCommand(ctx context.Context, command string) error {
	command = strings.TrimSpace(command)
	if command == "" {
		return fmt.Errorf("no reset command configured")
	}

	resetCtx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()

	var cmd *exec.Cmd
	if runtime.GOOS == "windows" {
		cmd = exec.CommandContext(resetCtx, "cmd", "/C", command)
	} else {
		cmd = exec.CommandContext(resetCtx, "sh", "-c", command)
	}

	out, err := cmd.CombinedOutput()
	text := strings.TrimSpace(string(out))
	if len(text) > 2000 {
		text = text[len(text)-2000:]
	}
	if text != "" {
		log.Printf("reset: %s", strings.ReplaceAll(text, "\n", " | "))
	}
	if err != nil {
		return fmt.Errorf("reset command: %w", err)
	}
	return nil
}
