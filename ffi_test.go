package main

import (
	"bytes"
	"errors"
	"io"
	"net/netip"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	koloswarm "github.com/ciranda-dev/kolo-swarm"
)

// TestC builds the library as a C archive and as a shared library and runs testdata/basic.c against each.
func TestC(t *testing.T) {
	if testing.Short() {
		t.Skip("builds the C libraries")
	}
	out, err := exec.Command("go", "env", "CC").Output()
	if err != nil {
		t.Fatal(err)
	}
	ccArgs := strings.Fields(string(out)) // CC may carry arguments, such as "zig cc"
	if len(ccArgs) == 0 {
		t.Skip("no C compiler")
	}
	cc, err := exec.LookPath(ccArgs[0])
	if err != nil {
		t.Skip("no C compiler")
	}
	for _, mode := range []string{"c-archive", "c-shared"} {
		t.Run(mode, func(t *testing.T) {
			dir := t.TempDir()
			lib, link, ldflags := filepath.Join(dir, "libkolo.a"), "", ""
			if mode == "c-shared" {
				switch runtime.GOOS {
				case "darwin":
					lib = filepath.Join(dir, "libkolo.dylib")
					ldflags = "-extldflags=-Wl,-install_name,@rpath/libkolo.dylib"
				case "windows":
					lib, link = filepath.Join(dir, "libkolo.dll"), filepath.Join(dir, "libkolo.dll.a")
					// Quoted for the go command and again for the linker, so a folder with spaces stays one argument.
					ldflags = `-extldflags "'-Wl,--out-implib,` + link + `'"`
				default:
					lib = filepath.Join(dir, "libkolo.so")
				}
			}
			if link == "" {
				link = lib
			}
			build := exec.Command("go", "build", "-buildmode="+mode, "-ldflags="+ldflags, "-o", lib, ".")
			if out, err := build.CombinedOutput(); err != nil {
				t.Fatalf("go build: %v\n%s", err, out)
			}
			exe := filepath.Join(dir, "basic")
			if runtime.GOOS == "windows" {
				exe += ".exe"
			}
			args := append(ccArgs[1:len(ccArgs):len(ccArgs)], "-Wall", "-Wextra", "-Werror", "-I", dir, "-o", exe, "testdata/basic.c", link)
			switch {
			case runtime.GOOS == "windows":
				// The program finds the DLL in its own folder.
			case mode == "c-shared":
				args = append(args, "-Wl,-rpath,"+dir)
			case runtime.GOOS == "darwin":
				args = append(args, "-framework", "CoreFoundation", "-framework", "Security")
			case runtime.GOOS == "linux":
				args = append(args, "-lpthread")
			}
			if out, err := exec.Command(cc, args...).CombinedOutput(); err != nil {
				t.Fatalf("cc: %v\n%s", err, out)
			}
			// stdout alone: quic-go logs to stderr when Linux caps its UDP buffers.
			var stderr bytes.Buffer
			basic := exec.Command(exe)
			basic.Stderr = &stderr
			out, err := basic.Output()
			if err != nil || strings.TrimSpace(string(out)) != "ok" {
				t.Fatalf("basic: %v\n%s%s", err, out, stderr.Bytes())
			}
		})
	}
}

func testNode(t *testing.T) *node {
	t.Helper()
	n, err := newNode("127.0.0.1:0", "", "")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { n.close() })
	return n
}

func waitConnected(t *testing.T, n *node) []byte {
	t.Helper()
	for {
		ev, err := n.next()
		if err != nil {
			t.Fatal(err)
		}
		if ev.Kind == koloswarm.Connected {
			return ev.Peer.PublicKey()
		}
	}
}

// pair connects a to b and returns each one's key for the other.
func pair(t *testing.T) (a, b *node, bKey, aKey []byte) {
	t.Helper()
	a, b = testNode(t), testNode(t)
	topic := koloswarm.Topic{7}
	for _, n := range []*node{a, b} {
		if err := n.join(topic, &koloswarm.JoinOptions{Lookup: true}); err != nil {
			t.Fatal(err)
		}
	}
	addr := netip.MustParseAddrPort(b.swarm.Addr().String())
	if err := a.connect(topic, b.swarm.PublicKey(), addr, netip.MustParseAddr("127.0.0.1")); err != nil {
		t.Fatal(err)
	}
	return a, b, waitConnected(t, a), waitConnected(t, b)
}

func TestNodeStreams(t *testing.T) {
	a, b, bKey, aKey := pair(t)
	if !bytes.Equal(bKey, b.swarm.PublicKey()) || !bytes.Equal(aKey, a.swarm.PublicKey()) {
		t.Fatal("connected keys do not match")
	}
	st, err := a.openStream(bKey)
	if err != nil {
		t.Fatal(err)
	}
	out := &stream{st: st}
	if _, err := st.Write([]byte("hello")); err != nil {
		t.Fatal(err)
	}
	if err := out.closeWrite(); err != nil {
		t.Fatal(err)
	}
	in, err := b.acceptStream(aKey)
	if err != nil {
		t.Fatal(err)
	}
	got, err := io.ReadAll(in)
	if err != nil || string(got) != "hello" {
		t.Fatalf("read %q, %v", got, err)
	}
}

func TestNotConnected(t *testing.T) {
	n := testNode(t)
	if _, err := n.openStream(make([]byte, 32)); code(err) != -3 {
		t.Fatalf("openStream: %v", err)
	}
	if _, err := n.acceptStream(make([]byte, 32)); code(err) != -3 {
		t.Fatalf("acceptStream: %v", err)
	}
}

// TestUnblock checks that closing a node ends its waiting calls, and freeing a stream ends a waiting read.
func TestUnblock(t *testing.T) {
	a, b, bKey, aKey := pair(t)
	st, err := a.openStream(bKey)
	if err != nil {
		t.Fatal(err)
	}
	s := &stream{st: st}
	read := make(chan error, 1)
	go func() {
		_, err := st.Read(make([]byte, 8))
		read <- err
	}()
	accept := make(chan error, 1)
	go func() {
		_, err := b.acceptStream(aKey)
		accept <- err
	}()
	next := make(chan error, 1)
	go func() {
		_, err := b.next()
		next <- err
	}()
	time.Sleep(100 * time.Millisecond)

	s.free()
	if err := wait(t, read); err == nil || errors.Is(err, io.EOF) {
		t.Fatalf("read after free: %v", err)
	}
	b.close()
	if err := wait(t, accept); code(err) != -2 {
		t.Fatalf("accept after close: %v", err)
	}
	if err := wait(t, next); code(err) != -2 {
		t.Fatalf("next after close: %v", err)
	}
}

func wait(t *testing.T, c chan error) error {
	t.Helper()
	select {
	case err := <-c:
		return err
	case <-time.After(5 * time.Second):
		t.Fatal("call did not return")
		return nil
	}
}

func TestIdentityFile(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "keys")
	if err := os.Mkdir(dir, 0o700); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, "node.key")
	n1, err := newNode("127.0.0.1:0", path, "")
	if err != nil {
		t.Fatal(err)
	}
	n1.close()
	// On Windows the file takes its folder's access rules, as kolo-id documents.
	if fi, err := os.Stat(path); err != nil || runtime.GOOS != "windows" && fi.Mode().Perm() != 0o600 {
		t.Fatalf("key file: %v %v", fi, err)
	}
	n2, err := newNode("127.0.0.1:0", path, "")
	if err != nil {
		t.Fatal(err)
	}
	defer n2.close()
	if !bytes.Equal(n1.swarm.PublicKey(), n2.swarm.PublicKey()) {
		t.Fatal("the key file gave another key")
	}
}

func TestInvalid(t *testing.T) {
	if _, err := newNode("[::1]:0", "", ""); code(err) != -1 {
		t.Fatalf("IPv6 listen: %v", err)
	}
	if _, err := newNode("127.0.0.1:0", "", "not a node"); code(err) != -1 {
		t.Fatalf("bad bootstrap: %v", err)
	}
}

func TestHandles(t *testing.T) {
	h := &handles{m: make(map[uint64]any)}
	id := h.add(&stream{})
	if id == 0 {
		t.Fatal("handle 0")
	}
	if _, ok := lookup[*node](h, id); ok {
		t.Fatal("a stream handle looked up as a node")
	}
	if _, ok := take[*stream](h, id); !ok {
		t.Fatal("take")
	}
	if _, ok := lookup[*stream](h, id); ok {
		t.Fatal("handle still there after take")
	}
	if next := h.add(1); next == id {
		t.Fatal("handle reused")
	}
}
