package main

import "sync"

// handles maps the numbers C holds to Go values. A number is never reused and 0 is never given, so a stale or
// zero handle is reported as closed instead of reaching another value.
type handles struct {
	mu   sync.Mutex
	last uint64
	m    map[uint64]any
}

var objects = &handles{m: make(map[uint64]any)}

func (h *handles) add(v any) uint64 {
	h.mu.Lock()
	defer h.mu.Unlock()
	h.last++
	h.m[h.last] = v
	return h.last
}

func lookup[T any](h *handles, id uint64) (T, bool) {
	h.mu.Lock()
	defer h.mu.Unlock()
	v, ok := h.m[id].(T)
	return v, ok
}

func take[T any](h *handles, id uint64) (T, bool) {
	h.mu.Lock()
	defer h.mu.Unlock()
	v, ok := h.m[id].(T)
	if ok {
		delete(h.m, id)
	}
	return v, ok
}
