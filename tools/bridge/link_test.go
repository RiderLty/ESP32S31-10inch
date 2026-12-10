package main

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestWaitCreditStall(t *testing.T) {
	l := &Link{
		credit: make(chan struct{}, 1),
		dead:   make(chan struct{}),
		slots:  4,
	}
	start := time.Now()
	err := l.WaitCredit(context.Background(), 4, 80*time.Millisecond)
	if !errors.Is(err, errBoardStalled) {
		t.Fatalf("want errBoardStalled, got %v", err)
	}
	if elapsed := time.Since(start); elapsed < 70*time.Millisecond {
		t.Fatalf("returned too early: %s", elapsed)
	}
}

func TestWaitCreditDoesNotStallWhenCreditArrives(t *testing.T) {
	l := &Link{
		credit: make(chan struct{}, 1),
		dead:   make(chan struct{}),
		slots:  4,
	}
	go func() {
		time.Sleep(20 * time.Millisecond)
		l.mu.Lock()
		l.consumed = 1
		l.mu.Unlock()
		poke(l.credit)
	}()

	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	if err := l.WaitCredit(ctx, 4, 200*time.Millisecond); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
}
