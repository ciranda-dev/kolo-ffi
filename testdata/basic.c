// Two nodes on 127.0.0.1 connect, and one sends "hello" to the other on a stream, through the C interface only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libkolo.h"

static int fail(const char *what, int rc, char *err) {
	fprintf(stderr, "%s: %d %s\n", what, rc, err ? err : "");
	kolo_free(err);
	exit(1);
}

#define CHECK(what, call) do { char *err = NULL; int rc = (call); if (rc != KOLO_OK) fail(what, rc, err); } while (0)

static void wait_connected(kolo_node n, uint8_t key[32]) {
	for (;;) {
		kolo_event ev;
		CHECK("next", kolo_node_next(n, &ev, &err));
		int kind = ev.kind;
		memcpy(key, ev.public_key, 32);
		kolo_event_clear(&ev);
		if (kind == KOLO_EVENT_CONNECTED) return;
	}
}

int main(void) {
	if (kolo_abi_version() != 1) fail("abi", kolo_abi_version(), NULL);

	kolo_node a, b;
	CHECK("new a", kolo_node_new("127.0.0.1:0", NULL, NULL, &a, &err));
	CHECK("new b", kolo_node_new("127.0.0.1:0", NULL, NULL, &b, &err));

	uint8_t topic[32], bkey[32], key[32];
	memset(topic, 7, sizeof topic);
	CHECK("join a", kolo_node_join(a, topic, 0, 1, 0, &err));
	CHECK("join b", kolo_node_join(b, topic, 0, 1, 0, &err));
	CHECK("public key", kolo_node_public_key(b, bkey));
	char *baddr = kolo_node_addr(b);
	CHECK("connect", kolo_node_connect(a, topic, bkey, baddr, "127.0.0.1", &err));
	kolo_free(baddr);

	wait_connected(a, key);
	if (memcmp(key, bkey, 32) != 0) fail("connected key", 0, NULL);
	uint8_t akey[32];
	wait_connected(b, akey);

	kolo_stream out, in;
	CHECK("open", kolo_node_open_stream(a, bkey, &out, &err));
	CHECK("write", kolo_stream_write(out, "hello", 5, &err));
	CHECK("close write", kolo_stream_close_write(out, &err));
	CHECK("accept", kolo_node_accept_stream(b, akey, &in, &err));

	char buf[64];
	size_t got = 0;
	for (;;) {
		size_t n;
		char *err = NULL;
		int rc = kolo_stream_read(in, buf + got, sizeof buf - got, &n, &err);
		got += n;
		if (rc == KOLO_EOF) break;
		if (rc != KOLO_OK) fail("read", rc, err);
	}
	if (got != 5 || memcmp(buf, "hello", 5) != 0) fail("data", (int)got, NULL);

	if (kolo_stream_free(out) != KOLO_OK || kolo_stream_free(in) != KOLO_OK) fail("stream free", 0, NULL);
	if (kolo_stream_free(in) != KOLO_ERR_CLOSED) fail("double free", 0, NULL);
	if (kolo_node_close(a) != KOLO_OK || kolo_node_close(b) != KOLO_OK) fail("close", 0, NULL);

	char *err = NULL;
	int rc = kolo_node_join(a, topic, 0, 1, 0, &err);
	if (rc != KOLO_ERR_CLOSED || err == NULL) fail("join after close", rc, err);
	kolo_free(err);

	kolo_event ev;
	memset(&ev, 0xab, sizeof ev);
	rc = kolo_node_next(a, &ev, NULL);
	if (rc != KOLO_ERR_CLOSED || ev.addr != NULL || ev.error != NULL) fail("next after close", rc, NULL);
	kolo_event_clear(&ev);
	puts("ok");
	return 0;
}
