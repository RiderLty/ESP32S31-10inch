package main

import (
	"sync"
	"sync/atomic"
)

// FrameQueue sits between ffmpeg and the board.
//
// Live mode (dropOldest): Push never blocks; when full the oldest frame is
// dropped.  A live source must never be throttled, or ffmpeg's input backs
// up and RTMP/OBS connections break.
// File mode: Push blocks while full, so no frame is ever lost.
type FrameQueue struct {
	mu         sync.Mutex
	notEmpty   *sync.Cond
	notFull    *sync.Cond
	frames     [][]byte
	limit      int
	dropOldest bool
	closed     bool
	dropped    atomic.Uint64
}

func NewFrameQueue(limit int, dropOldest bool) *FrameQueue {
	q := &FrameQueue{limit: limit, dropOldest: dropOldest}
	q.notEmpty = sync.NewCond(&q.mu)
	q.notFull = sync.NewCond(&q.mu)
	return q
}

func (q *FrameQueue) Push(f []byte) {
	q.mu.Lock()
	defer q.mu.Unlock()
	for len(q.frames) >= q.limit && !q.closed {
		if q.dropOldest {
			q.frames[0] = nil
			q.frames = q.frames[1:]
			q.dropped.Add(1)
			break
		}
		q.notFull.Wait()
	}
	if q.closed {
		return
	}
	q.frames = append(q.frames, f)
	q.notEmpty.Signal()
}

// Pop blocks for the next frame; ok is false once the queue is closed and
// drained.
func (q *FrameQueue) Pop() (f []byte, ok bool) {
	q.mu.Lock()
	defer q.mu.Unlock()
	for len(q.frames) == 0 {
		if q.closed {
			return nil, false
		}
		q.notEmpty.Wait()
	}
	f = q.frames[0]
	q.frames[0] = nil
	q.frames = q.frames[1:]
	q.notFull.Signal()
	return f, true
}

// Close wakes everybody; Pop still returns what is queued.
func (q *FrameQueue) Close() {
	q.mu.Lock()
	q.closed = true
	q.mu.Unlock()
	q.notEmpty.Broadcast()
	q.notFull.Broadcast()
}

func (q *FrameQueue) Len() int {
	q.mu.Lock()
	defer q.mu.Unlock()
	return len(q.frames)
}

func (q *FrameQueue) Dropped() uint64 { return q.dropped.Load() }

// Stats are cumulative counters, sampled by the periodic report.
type Stats struct {
	inFrames, inBytes     atomic.Uint64
	sentFrames, sentBytes atomic.Uint64
	tooBig                atomic.Uint64
}

func (s *Stats) AddInput(n int) {
	s.inFrames.Add(1)
	s.inBytes.Add(uint64(n))
}

func (s *Stats) AddSent(n int) {
	s.sentFrames.Add(1)
	s.sentBytes.Add(uint64(n))
}
