package main

import (
	"context"
	"crypto/ed25519"
	"errors"
	"io/fs"
	"net/netip"
	"sync"
	"time"

	koloid "github.com/ciranda-dev/kolo-id"
	koloswarm "github.com/ciranda-dev/kolo-swarm"
	kolotransport "github.com/ciranda-dev/kolo-transport"
)

// errNotConnected means no connected peer has the key, or its Connected event was not read yet.
var errNotConnected = errors.New("kolo: no connected peer with that key")

// node is a swarm and the peers whose Connected event next returned, so streams can be opened by key.
type node struct {
	swarm  *koloswarm.Swarm
	ctx    context.Context
	cancel context.CancelFunc

	mu    sync.Mutex
	peers map[string]*koloswarm.Peer
}

// newNode opens a swarm on listen as the identity in identityPath, created when missing, or as a new identity
// when identityPath is empty. bootstrap lists entry nodes as in koloswarm.ParseNodes; empty means the public network.
func newNode(listen, identityPath, bootstrap string) (*node, error) {
	id, err := loadIdentity(identityPath)
	if err != nil {
		return nil, err
	}
	nodes, err := koloswarm.ParseNodes(bootstrap)
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(context.Background())
	sw, err := koloswarm.New(ctx, listen, id, &koloswarm.Config{BootstrapNodes: nodes})
	if err != nil {
		cancel()
		return nil, err
	}
	return &node{swarm: sw, ctx: ctx, cancel: cancel, peers: make(map[string]*koloswarm.Peer)}, nil
}

func loadIdentity(path string) (*koloid.Identity, error) {
	if path == "" {
		return koloid.Generate()
	}
	id, err := koloid.Load(path)
	if !errors.Is(err, fs.ErrNotExist) {
		return id, err
	}
	if id, err = koloid.Generate(); err != nil {
		return nil, err
	}
	return id, id.SaveNew(path)
}

func (n *node) bootstrap() error {
	ctx, cancel := context.WithTimeout(n.ctx, 30*time.Second)
	defer cancel()
	return n.swarm.Bootstrap(ctx, nil)
}

func (n *node) join(topic koloswarm.Topic, opts *koloswarm.JoinOptions) error {
	return n.swarm.Join(n.ctx, topic, opts)
}

func (n *node) connect(topic koloswarm.Topic, key ed25519.PublicKey, addr netip.AddrPort, from netip.Addr) error {
	return n.swarm.Connect(n.ctx, topic, key, addr, from)
}

// next returns the swarm's next event and keeps track of the connected peers.
func (n *node) next() (koloswarm.Event, error) {
	ev, err := n.swarm.Next(n.ctx)
	if err != nil {
		return ev, err
	}
	if ev.Peer != nil {
		key := string(ev.Peer.PublicKey())
		n.mu.Lock()
		switch ev.Kind {
		case koloswarm.Connected:
			n.peers[key] = ev.Peer
		case koloswarm.Lost:
			if n.peers[key] == ev.Peer {
				delete(n.peers, key)
			}
		}
		n.mu.Unlock()
	}
	return ev, nil
}

func (n *node) peer(key []byte) (*koloswarm.Peer, error) {
	n.mu.Lock()
	defer n.mu.Unlock()
	if p := n.peers[string(key)]; p != nil {
		return p, nil
	}
	return nil, errNotConnected
}

func (n *node) openStream(key []byte) (*kolotransport.Stream, error) {
	p, err := n.peer(key)
	if err != nil {
		return nil, err
	}
	return p.Conn().OpenStream(n.ctx)
}

// acceptStream waits for the next stream the peer opens, until the peer is lost or the node closes.
func (n *node) acceptStream(key []byte) (*kolotransport.Stream, error) {
	p, err := n.peer(key)
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(n.ctx)
	defer cancel()
	stop := context.AfterFunc(p.Conn().Context(), cancel)
	defer stop()
	st, err := p.Conn().AcceptStream(ctx)
	if err != nil && n.ctx.Err() == nil && ctx.Err() != nil {
		return nil, koloswarm.ErrLost
	}
	return st, err
}

func (n *node) close() error {
	n.cancel()
	return n.swarm.Close()
}

// stream is a peer stream; closed records that its send side ended cleanly, so free does not reset it.
type stream struct {
	st     *kolotransport.Stream
	mu     sync.Mutex
	closed bool
}

func (s *stream) closeWrite() error {
	s.mu.Lock()
	s.closed = true
	s.mu.Unlock()
	return s.st.Close()
}

// free stops reading and, unless closeWrite ran, resets the send side, so blocked calls on the stream return.
func (s *stream) free() {
	s.st.CancelRead(0)
	s.mu.Lock()
	closed := s.closed
	s.mu.Unlock()
	if !closed {
		s.st.CancelWrite(0)
	}
}
