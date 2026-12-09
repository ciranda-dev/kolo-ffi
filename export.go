// Command kolo-ffi is the C interface of Kolo, built as a library: go build -buildmode=c-archive or c-shared.
// Every function returns KOLO_OK, KOLO_EOF or a negative KOLO_ERR_ code; when err is not NULL, a failed call sets
// *err to a message the caller frees with kolo_free. Calls that wait (bootstrap, join, connect, next, open and accept
// a stream, read and write) block the calling thread; kolo_node_close and kolo_stream_free end them.
package main

/*
#include <stdint.h>
#include <stdlib.h>

typedef uint64_t kolo_node;
typedef uint64_t kolo_stream;

enum {
	KOLO_OK = 0,
	KOLO_EOF = 1,
	KOLO_ERR_INVALID = -1,
	KOLO_ERR_CLOSED = -2,
	KOLO_ERR_NOT_CONNECTED = -3,
	KOLO_ERR_DUPLICATE = -4,
	KOLO_ERR_REFUSED = -5,
	KOLO_ERR_LOST = -6,
	KOLO_ERR_TIMEOUT = -7,
	KOLO_ERR_OTHER = -8,
};

enum {
	KOLO_EVENT_FOUND = 1,
	KOLO_EVENT_CONNECTED = 2,
	KOLO_EVENT_UNREACHABLE = 3,
	KOLO_EVENT_LOST = 4,
	KOLO_EVENT_RELAY_CHANGED = 5,
};

typedef struct {
	int kind;
	uint8_t topic[32];
	uint8_t public_key[32];
	char *addr;
	char *error;
	int direct;
	int outbound;
} kolo_event;
*/
import "C"

import (
	"context"
	"crypto/ed25519"
	"errors"
	"fmt"
	"io"
	"math"
	"net/netip"
	"unsafe"

	koloid "github.com/ciranda-dev/kolo-id"
	koloswarm "github.com/ciranda-dev/kolo-swarm"
	kolotransport "github.com/ciranda-dev/kolo-transport"
)

// abiVersion changes when a function or a type of this interface changes.
const abiVersion = 1

func main() {}

var errInvalid = errors.New("kolo: invalid argument")

func code(err error) C.int {
	switch {
	case err == nil:
		return C.KOLO_OK
	case errors.Is(err, errInvalid), errors.Is(err, koloswarm.ErrInvalidArgument), errors.Is(err, koloswarm.ErrInvalidConfig),
		errors.Is(err, koloid.ErrInvalidArgument), errors.Is(err, koloid.ErrInvalidKeyFile):
		return C.KOLO_ERR_INVALID
	case errors.Is(err, errClosed), errors.Is(err, koloswarm.ErrClosed), errors.Is(err, context.Canceled):
		return C.KOLO_ERR_CLOSED
	case errors.Is(err, errNotConnected):
		return C.KOLO_ERR_NOT_CONNECTED
	case errors.Is(err, koloswarm.ErrDuplicate):
		return C.KOLO_ERR_DUPLICATE
	case errors.Is(err, koloswarm.ErrRefused):
		return C.KOLO_ERR_REFUSED
	case errors.Is(err, koloswarm.ErrLost):
		return C.KOLO_ERR_LOST
	case errors.Is(err, context.DeadlineExceeded):
		return C.KOLO_ERR_TIMEOUT
	}
	return C.KOLO_ERR_OTHER
}

var errClosed = errors.New("kolo: closed")

func result(errp **C.char, err error) C.int {
	c := code(err)
	if err != nil && errp != nil {
		*errp = C.CString(err.Error())
	}
	return c
}

func bytes32(p *C.uint8_t) ([]byte, error) {
	if p == nil {
		return nil, fmt.Errorf("%w: NULL key or topic", errInvalid)
	}
	return unsafe.Slice((*byte)(unsafe.Pointer(p)), 32), nil
}

func topicOf(p *C.uint8_t) (koloswarm.Topic, error) {
	var t koloswarm.Topic
	b, err := bytes32(p)
	copy(t[:], b)
	return t, err
}

func goString(s *C.char) string {
	if s == nil {
		return ""
	}
	return C.GoString(s)
}

func nodeOf(h C.kolo_node) (*node, error) {
	if n, ok := lookup[*node](objects, uint64(h)); ok {
		return n, nil
	}
	return nil, errClosed
}

func streamOf(h C.kolo_stream) (*stream, error) {
	if s, ok := lookup[*stream](objects, uint64(h)); ok {
		return s, nil
	}
	return nil, errClosed
}

//export kolo_abi_version
func kolo_abi_version() C.int { return abiVersion }

//export kolo_free
func kolo_free(p unsafe.Pointer) { C.free(p) }

// kolo_node_new opens a node on listen ("127.0.0.1:0", ":4000"; NULL is "0.0.0.0:0") as the key in identity, a file
// created when missing (NULL: a new key for this run). bootstrap lists entry nodes "host:port,..."; NULL or ""
// means the public network once kolo_node_bootstrap runs.
//
//export kolo_node_new
func kolo_node_new(listen, identity, bootstrap *C.char, out *C.kolo_node, errp **C.char) C.int {
	if out == nil {
		return result(errp, fmt.Errorf("%w: NULL out", errInvalid))
	}
	addr := goString(listen)
	if addr == "" {
		addr = "0.0.0.0:0"
	}
	n, err := newNode(addr, goString(identity), goString(bootstrap))
	if err != nil {
		return result(errp, err)
	}
	*out = C.kolo_node(objects.add(n))
	return C.KOLO_OK
}

// kolo_node_bootstrap joins the network of the node's entry nodes, within 30 seconds.
//
//export kolo_node_bootstrap
func kolo_node_bootstrap(h C.kolo_node, errp **C.char) C.int {
	n, err := nodeOf(h)
	if err == nil {
		err = n.bootstrap()
	}
	return result(errp, err)
}

// kolo_node_public_key copies the node's 32-byte public key to out.
//
//export kolo_node_public_key
func kolo_node_public_key(h C.kolo_node, out *C.uint8_t) C.int {
	n, err := nodeOf(h)
	if err != nil {
		return code(err)
	}
	b, err := bytes32(out)
	if err != nil {
		return code(err)
	}
	copy(b, n.swarm.PublicKey())
	return C.KOLO_OK
}

// kolo_node_addr returns the node's UDP address, to free with kolo_free, or NULL for a closed node.
//
//export kolo_node_addr
func kolo_node_addr(h C.kolo_node) *C.char {
	n, err := nodeOf(h)
	if err != nil {
		return nil
	}
	return C.CString(n.swarm.Addr().String())
}

// kolo_node_join announces the 32-byte topic, looks it up, or both, and connects to the peers found; max_peers 0 is
// no cap of the topic's own.
//
//export kolo_node_join
func kolo_node_join(h C.kolo_node, topic *C.uint8_t, announce, lookup, maxPeers C.int, errp **C.char) C.int {
	n, err := nodeOf(h)
	if err != nil {
		return result(errp, err)
	}
	t, err := topicOf(topic)
	if err != nil {
		return result(errp, err)
	}
	opts := &koloswarm.JoinOptions{Announce: announce != 0, Lookup: lookup != 0, MaxPeers: int(maxPeers)}
	return result(errp, n.join(t, opts))
}

// kolo_node_leave stops announcing and looking up the topic and closes the peers that share only it.
//
//export kolo_node_leave
func kolo_node_leave(h C.kolo_node, topic *C.uint8_t) C.int {
	n, err := nodeOf(h)
	if err != nil {
		return code(err)
	}
	t, err := topicOf(topic)
	if err != nil {
		return code(err)
	}
	n.swarm.Leave(t)
	return C.KOLO_OK
}

// kolo_node_connect dials the 32-byte key at addr ("a.b.c.d:port") for topic and returns once it is connected. from
// is the address of the peer that supplied addr (NULL: unknown, so only global addresses are dialed).
//
//export kolo_node_connect
func kolo_node_connect(h C.kolo_node, topic, key *C.uint8_t, addr, from *C.char, errp **C.char) C.int {
	n, err := nodeOf(h)
	if err != nil {
		return result(errp, err)
	}
	t, err := topicOf(topic)
	if err != nil {
		return result(errp, err)
	}
	k, err := bytes32(key)
	if err != nil {
		return result(errp, err)
	}
	ap, err := netip.ParseAddrPort(goString(addr))
	if err != nil {
		return result(errp, fmt.Errorf("%w: addr: %v", errInvalid, err))
	}
	var fa netip.Addr
	if s := goString(from); s != "" {
		if fa, err = netip.ParseAddr(s); err != nil {
			return result(errp, fmt.Errorf("%w: from: %v", errInvalid, err))
		}
	}
	return result(errp, n.connect(t, ed25519.PublicKey(k), ap, fa))
}

// kolo_node_next waits for the node's next event and fills ev, whose strings kolo_event_clear frees; ev is zeroed
// first, so kolo_event_clear is safe after a failure too. A peer's streams can be opened and accepted once its
// KOLO_EVENT_CONNECTED was returned here.
//
//export kolo_node_next
func kolo_node_next(h C.kolo_node, ev *C.kolo_event, errp **C.char) C.int {
	if ev == nil {
		return result(errp, fmt.Errorf("%w: NULL event", errInvalid))
	}
	*ev = C.kolo_event{}
	n, err := nodeOf(h)
	if err != nil {
		return result(errp, err)
	}
	e, err := n.next()
	if err != nil {
		return result(errp, err)
	}
	ev.kind = C.int(e.Kind)
	copy(unsafe.Slice((*byte)(unsafe.Pointer(&ev.topic[0])), 32), e.Topic[:])
	key, addr := e.PublicKey, e.Addr
	if e.Peer != nil {
		key, addr = e.Peer.PublicKey(), e.Peer.Addr()
		ev.direct, ev.outbound = cbool(e.Peer.Direct()), cbool(e.Peer.Outbound())
	}
	copy(unsafe.Slice((*byte)(unsafe.Pointer(&ev.public_key[0])), 32), key)
	if addr.IsValid() {
		ev.addr = C.CString(addr.String())
	}
	if e.Err != nil {
		ev.error = C.CString(e.Err.Error())
	}
	return C.KOLO_OK
}

func cbool(b bool) C.int {
	if b {
		return 1
	}
	return 0
}

// kolo_event_clear frees the strings of ev and sets them to NULL.
//
//export kolo_event_clear
func kolo_event_clear(ev *C.kolo_event) {
	if ev == nil {
		return
	}
	C.free(unsafe.Pointer(ev.addr))
	C.free(unsafe.Pointer(ev.error))
	ev.addr, ev.error = nil, nil
}

// kolo_node_open_stream opens a stream to the connected peer with the 32-byte key.
//
//export kolo_node_open_stream
func kolo_node_open_stream(h C.kolo_node, key *C.uint8_t, out *C.kolo_stream, errp **C.char) C.int {
	return newStream(h, key, out, errp, (*node).openStream)
}

// kolo_node_accept_stream waits for the next stream the connected peer with the 32-byte key opens.
//
//export kolo_node_accept_stream
func kolo_node_accept_stream(h C.kolo_node, key *C.uint8_t, out *C.kolo_stream, errp **C.char) C.int {
	return newStream(h, key, out, errp, (*node).acceptStream)
}

func newStream(h C.kolo_node, key *C.uint8_t, out *C.kolo_stream, errp **C.char, get func(*node, []byte) (*kolotransport.Stream, error)) C.int {
	if out == nil {
		return result(errp, fmt.Errorf("%w: NULL out", errInvalid))
	}
	n, err := nodeOf(h)
	if err != nil {
		return result(errp, err)
	}
	k, err := bytes32(key)
	if err != nil {
		return result(errp, err)
	}
	st, err := get(n, k)
	if err != nil {
		return result(errp, err)
	}
	*out = C.kolo_stream(objects.add(&stream{st: st}))
	return C.KOLO_OK
}

// kolo_node_close closes the node and its connections and frees the handle; calls waiting on it return
// KOLO_ERR_CLOSED. Its streams still need kolo_stream_free.
//
//export kolo_node_close
func kolo_node_close(h C.kolo_node) C.int {
	n, ok := take[*node](objects, uint64(h))
	if !ok {
		return C.KOLO_ERR_CLOSED
	}
	return code(n.close())
}

// kolo_stream_read reads at most len bytes into buf and sets *n; it returns KOLO_EOF once the peer ended its side.
//
//export kolo_stream_read
func kolo_stream_read(h C.kolo_stream, buf unsafe.Pointer, size C.size_t, n *C.size_t, errp **C.char) C.int {
	if n == nil || (buf == nil && size > 0) || uint64(size) > math.MaxInt {
		return result(errp, fmt.Errorf("%w: NULL buffer or size too large", errInvalid))
	}
	*n = 0
	s, err := streamOf(h)
	if err != nil {
		return result(errp, err)
	}
	if size == 0 {
		return C.KOLO_OK
	}
	m, err := s.st.Read(unsafe.Slice((*byte)(buf), int(size)))
	*n = C.size_t(m)
	if err == io.EOF {
		return C.KOLO_EOF
	}
	return result(errp, streamError(err))
}

// kolo_stream_write writes the len bytes of buf, blocking while the peer is not reading.
//
//export kolo_stream_write
func kolo_stream_write(h C.kolo_stream, buf unsafe.Pointer, size C.size_t, errp **C.char) C.int {
	if (buf == nil && size > 0) || uint64(size) > math.MaxInt {
		return result(errp, fmt.Errorf("%w: NULL buffer or size too large", errInvalid))
	}
	s, err := streamOf(h)
	if err != nil {
		return result(errp, err)
	}
	if size == 0 {
		return C.KOLO_OK
	}
	_, err = s.st.Write(unsafe.Slice((*byte)(buf), int(size)))
	return result(errp, streamError(err))
}

// kolo_stream_close_write ends the stream's send side; the peer reads KOLO_EOF after the data sent.
//
//export kolo_stream_close_write
func kolo_stream_close_write(h C.kolo_stream, errp **C.char) C.int {
	s, err := streamOf(h)
	if err == nil {
		err = streamError(s.closeWrite())
	}
	return result(errp, err)
}

// kolo_stream_free stops the stream, resetting its send side unless kolo_stream_close_write ended it, and frees the
// handle; calls waiting on it return an error.
//
//export kolo_stream_free
func kolo_stream_free(h C.kolo_stream) C.int {
	s, ok := take[*stream](objects, uint64(h))
	if !ok {
		return C.KOLO_ERR_CLOSED
	}
	s.free()
	return C.KOLO_OK
}

// streamError reports a stream that failed as lost, keeping its message.
func streamError(err error) error {
	if err == nil || code(err) != C.KOLO_ERR_OTHER {
		return err
	}
	return fmt.Errorf("%w: %v", koloswarm.ErrLost, err)
}
