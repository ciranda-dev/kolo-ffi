#define _GNU_SOURCE // dladdr and Dl_info on glibc

#include <node_api.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#endif

#include "libkolo.h"

#define MAX_READ (1 << 20)

typedef struct {
  uint64_t *h;
  size_t len, cap;
} handle_list;

// env is one JavaScript environment (the main thread or a Worker): one threadsafe function for its calls, the nodes
// and streams it opened, and its calls in flight, so its teardown ends them before Node.js deletes the function.
typedef struct {
  napi_threadsafe_function tsfn;
  int active; // calls not yet delivered, on the JavaScript thread: the event loop stays alive while it is above 0
  uv_mutex_t mu;
  uv_cond_t cond;
  int inflight; // calls whose thread has not finished with tsfn
  handle_list nodes, streams;
} addon_env;

enum { OUT_NONE, OUT_NODE, OUT_STREAM };

// An op is one blocking kolo call: run executes it on its own thread, done turns its result into a value on the
// JavaScript thread. A thread per call, not the libuv pool: next, accept and read can wait for ever, and four of them
// would fill the pool.
typedef struct op op;

struct op {
  int (*run)(op *);
  napi_value (*done)(napi_env, op *);
  addon_env *e;
  int out_kind; // what out holds once the call succeeded
  napi_deferred deferred;
  int rc;
  char *err;
  uint64_t h;
  uint8_t topic[32];
  uint8_t key[32];
  char *str[3];
  int num[3];
  uint8_t *buf;
  size_t len;
  size_t n;
  uint64_t out;
  kolo_event ev;
};

static bool
list_add(handle_list *l, uint64_t h) {
  if (l->len == l->cap) {
    size_t cap = l->cap ? l->cap * 2 : 16;
    uint64_t *p = realloc(l->h, cap * sizeof *p);
    if (p == NULL) return false;
    l->h = p;
    l->cap = cap;
  }
  l->h[l->len++] = h;
  return true;
}

static void
list_remove(handle_list *l, uint64_t h) {
  for (size_t i = 0; i < l->len; i++) {
    if (l->h[i] == h) {
      l->h[i] = l->h[--l->len];
      return;
    }
  }
}

static handle_list *
list_of(addon_env *e, int kind) {
  return kind == OUT_NODE ? &e->nodes : kind == OUT_STREAM ? &e->streams : NULL;
}

// release_out closes the node or frees the stream a call opened when nobody will receive it.
static void
release_out(op *o) {
  if (o->rc != KOLO_OK || o->out == 0) return;
  if (o->out_kind == OUT_NODE) kolo_node_close(o->out);
  else if (o->out_kind == OUT_STREAM) kolo_stream_free(o->out);
}

static const char *
code_name(int rc) {
  switch (rc) {
  case KOLO_ERR_INVALID:
    return "KOLO_ERR_INVALID";
  case KOLO_ERR_CLOSED:
    return "KOLO_ERR_CLOSED";
  case KOLO_ERR_NOT_CONNECTED:
    return "KOLO_ERR_NOT_CONNECTED";
  case KOLO_ERR_DUPLICATE:
    return "KOLO_ERR_DUPLICATE";
  case KOLO_ERR_REFUSED:
    return "KOLO_ERR_REFUSED";
  case KOLO_ERR_LOST:
    return "KOLO_ERR_LOST";
  case KOLO_ERR_TIMEOUT:
    return "KOLO_ERR_TIMEOUT";
  default:
    return "KOLO_ERR_OTHER";
  }
}

static napi_value
make_error(napi_env env, int rc, const char *msg) {
  napi_value code, message, err;
  napi_create_string_utf8(env, code_name(rc), NAPI_AUTO_LENGTH, &code);
  napi_create_string_utf8(env, msg ? msg : code_name(rc), NAPI_AUTO_LENGTH, &message);
  napi_create_error(env, code, message, &err);
  return err;
}

static void
throw_kolo(napi_env env, int rc, char *msg) {
  napi_throw(env, make_error(env, rc, msg));
  kolo_free(msg);
}

static void
op_free(op *o) {
  for (int i = 0; i < 3; i++) free(o->str[i]);
  free(o->buf);
  kolo_free(o->err);
  kolo_event_clear(&o->ev);
  free(o);
}

static void
call_js(napi_env env, napi_value cb, void *context, void *data) {
  op *o = data;
  if (env == NULL) {
    release_out(o);
    op_free(o);
    return;
  }
  addon_env *e = context;
  if (--e->active == 0) napi_unref_threadsafe_function(env, e->tsfn);
  if (o->rc < 0) {
    napi_reject_deferred(env, o->deferred, make_error(env, o->rc, o->err));
  } else {
    handle_list *l = list_of(e, o->out_kind);
    if (l != NULL && !list_add(l, o->out)) {
      release_out(o);
      napi_reject_deferred(env, o->deferred, make_error(env, KOLO_ERR_OTHER, "kolo: out of memory"));
      op_free(o);
      return;
    }
    napi_value v;
    if (o->done) v = o->done(env, o);
    else napi_get_undefined(env, &v);
    napi_resolve_deferred(env, o->deferred, v);
  }
  op_free(o);
}

static void *
worker(void *arg) {
  op *o = arg;
  addon_env *e = o->e;
  o->rc = o->run(o);
  if (napi_call_threadsafe_function(e->tsfn, o, napi_tsfn_blocking) != napi_ok) {
    release_out(o);
    op_free(o);
  }
  uv_mutex_lock(&e->mu);
  if (--e->inflight == 0) uv_cond_broadcast(&e->cond);
  uv_mutex_unlock(&e->mu);
  return NULL;
}

// spawn runs worker on a detached thread: libuv's threads must be joined, and these end on their own.
#ifdef _WIN32
static DWORD WINAPI
worker_main(LPVOID arg) {
  worker(arg);
  return 0;
}

static bool
spawn(op *o) {
  HANDLE thread = CreateThread(NULL, 0, worker_main, o, 0, NULL);
  if (thread == NULL) return false;
  CloseHandle(thread);
  return true;
}
#else
static bool
spawn(op *o) {
  pthread_attr_t attr;
  pthread_t thread;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  int err = pthread_create(&thread, &attr, worker, o);
  pthread_attr_destroy(&attr);
  return err == 0;
}
#endif

static napi_value
start(napi_env env, op *o) {
  napi_value promise;
  napi_create_promise(env, &o->deferred, &promise);
  addon_env *e = o->e;
  uv_mutex_lock(&e->mu);
  e->inflight++;
  uv_mutex_unlock(&e->mu);
  if (!spawn(o)) {
    uv_mutex_lock(&e->mu);
    e->inflight--;
    uv_mutex_unlock(&e->mu);
    napi_reject_deferred(env, o->deferred, make_error(env, KOLO_ERR_OTHER, "kolo: no thread"));
    op_free(o);
    return promise;
  }
  if (e->active++ == 0) napi_ref_threadsafe_function(env, e->tsfn);
  return promise;
}

static bool
arg_handle(napi_env env, napi_value v, uint64_t *out) {
  bool lossless;
  if (napi_get_value_bigint_uint64(env, v, out, &lossless) != napi_ok || !lossless) {
    napi_throw_type_error(env, NULL, "handle must be a bigint");
    return false;
  }
  return true;
}

static bool
arg_bytes32(napi_env env, napi_value v, uint8_t out[32], const char *what) {
  bool ok = false;
  napi_typedarray_type type;
  size_t len;
  void *data;
  if (napi_is_typedarray(env, v, &ok) == napi_ok && ok &&
      napi_get_typedarray_info(env, v, &type, &len, &data, NULL, NULL) == napi_ok &&
      type == napi_uint8_array && len == 32) {
    memcpy(out, data, 32);
    return true;
  }
  char msg[64];
  snprintf(msg, sizeof msg, "%s must be 32 bytes", what);
  napi_throw_type_error(env, NULL, msg);
  return false;
}

// arg_string copies a string argument; null and undefined give NULL.
static bool
arg_string(napi_env env, napi_value v, char **out) {
  napi_valuetype t;
  napi_typeof(env, v, &t);
  if (t == napi_null || t == napi_undefined) return true;
  size_t len;
  if (t != napi_string || napi_get_value_string_utf8(env, v, NULL, 0, &len) != napi_ok) {
    napi_throw_type_error(env, NULL, "expected a string");
    return false;
  }
  *out = malloc(len + 1);
  napi_get_value_string_utf8(env, v, *out, len + 1, &len);
  return true;
}

static bool
arg_int(napi_env env, napi_value v, int *out) {
  if (napi_get_value_int32(env, v, out) != napi_ok) {
    napi_throw_type_error(env, NULL, "expected a number");
    return false;
  }
  return true;
}

#define ARGS(n) \
  size_t argc = n; \
  napi_value argv[n]; \
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL); \
  op *o = calloc(1, sizeof(op)); \
  if (o == NULL) { \
    napi_throw_error(env, NULL, "out of memory"); \
    return NULL; \
  } \
  napi_get_instance_data(env, (void **) &o->e);

#define CHECK(call) \
  if (!(call)) { \
    op_free(o); \
    return NULL; \
  }

static napi_value
done_handle(napi_env env, op *o) {
  napi_value v;
  napi_create_bigint_uint64(env, o->out, &v);
  return v;
}

static void
set_prop(napi_env env, napi_value obj, const char *key, napi_value v) {
  napi_set_named_property(env, obj, key, v);
}

static napi_value
buffer(napi_env env, const void *data, size_t len) {
  napi_value v;
  napi_create_buffer_copy(env, len, data, NULL, &v);
  return v;
}

static napi_value
string_or_undefined(napi_env env, const char *s) {
  napi_value v;
  if (s) napi_create_string_utf8(env, s, NAPI_AUTO_LENGTH, &v);
  else napi_get_undefined(env, &v);
  return v;
}

static napi_value
done_event(napi_env env, op *o) {
  static const char *kinds[] = {"unknown", "found", "connected", "unreachable", "lost", "relay-changed"};
  kolo_event *ev = &o->ev;
  napi_value obj, v;
  napi_create_object(env, &obj);
  int k = ev->kind >= 1 && ev->kind <= 5 ? ev->kind : 0;
  napi_create_string_utf8(env, kinds[k], NAPI_AUTO_LENGTH, &v);
  set_prop(env, obj, "kind", v);
  if (k == KOLO_EVENT_FOUND || k == KOLO_EVENT_UNREACHABLE) set_prop(env, obj, "topic", buffer(env, ev->topic, 32));
  set_prop(env, obj, "publicKey", buffer(env, ev->public_key, 32));
  if (ev->addr) set_prop(env, obj, "address", string_or_undefined(env, ev->addr));
  if (ev->error) set_prop(env, obj, "error", string_or_undefined(env, ev->error));
  if (k == KOLO_EVENT_CONNECTED || k == KOLO_EVENT_LOST) {
    napi_get_boolean(env, ev->direct, &v);
    set_prop(env, obj, "direct", v);
    napi_get_boolean(env, ev->outbound, &v);
    set_prop(env, obj, "outbound", v);
  }
  return obj;
}

static napi_value
done_read(napi_env env, op *o) {
  napi_value v;
  if (o->rc == KOLO_EOF && o->n == 0) {
    napi_get_null(env, &v);
    return v;
  }
  return buffer(env, o->buf, o->n);
}

static int
run_node_new(op *o) {
  kolo_node n = 0;
  int rc = kolo_node_new(o->str[0], o->str[1], o->str[2], &n, &o->err);
  o->out = n;
  return rc;
}

// nodeNew(listen, identity, bootstrap): Promise<bigint>
static napi_value
node_new(napi_env env, napi_callback_info info) {
  ARGS(3)
  for (int i = 0; i < 3; i++) CHECK(arg_string(env, argv[i], &o->str[i]))
  o->run = run_node_new;
  o->done = done_handle;
  o->out_kind = OUT_NODE;
  return start(env, o);
}

static int
run_bootstrap(op *o) {
  return kolo_node_bootstrap(o->h, &o->err);
}

static napi_value
node_bootstrap(napi_env env, napi_callback_info info) {
  ARGS(1)
  CHECK(arg_handle(env, argv[0], &o->h))
  o->run = run_bootstrap;
  return start(env, o);
}

static int
run_join(op *o) {
  return kolo_node_join(o->h, o->topic, o->num[0], o->num[1], o->num[2], &o->err);
}

// join(node, topic, announce, lookup, maxPeers): Promise<void>
static napi_value
node_join(napi_env env, napi_callback_info info) {
  ARGS(5)
  CHECK(arg_handle(env, argv[0], &o->h))
  CHECK(arg_bytes32(env, argv[1], o->topic, "topic"))
  for (int i = 0; i < 3; i++) CHECK(arg_int(env, argv[2 + i], &o->num[i]))
  o->run = run_join;
  return start(env, o);
}

static int
run_connect(op *o) {
  return kolo_node_connect(o->h, o->topic, o->key, o->str[0], o->str[1], &o->err);
}

// connect(node, topic, publicKey, address, from): Promise<void>
static napi_value
node_connect(napi_env env, napi_callback_info info) {
  ARGS(5)
  CHECK(arg_handle(env, argv[0], &o->h))
  CHECK(arg_bytes32(env, argv[1], o->topic, "topic"))
  CHECK(arg_bytes32(env, argv[2], o->key, "publicKey"))
  CHECK(arg_string(env, argv[3], &o->str[0]))
  CHECK(arg_string(env, argv[4], &o->str[1]))
  o->run = run_connect;
  return start(env, o);
}

static int
run_next(op *o) {
  return kolo_node_next(o->h, &o->ev, &o->err);
}

// next(node): Promise<event>
static napi_value
node_next(napi_env env, napi_callback_info info) {
  ARGS(1)
  CHECK(arg_handle(env, argv[0], &o->h))
  o->run = run_next;
  o->done = done_event;
  return start(env, o);
}

static int
run_open(op *o) {
  kolo_stream s = 0;
  int rc = kolo_node_open_stream(o->h, o->key, &s, &o->err);
  o->out = s;
  return rc;
}

static int
run_accept(op *o) {
  kolo_stream s = 0;
  int rc = kolo_node_accept_stream(o->h, o->key, &s, &o->err);
  o->out = s;
  return rc;
}

static napi_value
stream_call(napi_env env, napi_callback_info info, int (*run)(op *)) {
  ARGS(2)
  CHECK(arg_handle(env, argv[0], &o->h))
  CHECK(arg_bytes32(env, argv[1], o->key, "publicKey"))
  o->run = run;
  o->done = done_handle;
  o->out_kind = OUT_STREAM;
  return start(env, o);
}

// openStream(node, publicKey): Promise<bigint>
static napi_value
node_open_stream(napi_env env, napi_callback_info info) {
  return stream_call(env, info, run_open);
}

// acceptStream(node, publicKey): Promise<bigint>
static napi_value
node_accept_stream(napi_env env, napi_callback_info info) {
  return stream_call(env, info, run_accept);
}

static int
run_close(op *o) {
  return kolo_node_close(o->h);
}

// close(node): Promise<void>; waits for the node's goroutines, so it runs off the JavaScript thread.
static napi_value
node_close(napi_env env, napi_callback_info info) {
  ARGS(1)
  CHECK(arg_handle(env, argv[0], &o->h))
  list_remove(&o->e->nodes, o->h);
  o->run = run_close;
  return start(env, o);
}

static napi_value
node_public_key(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1];
  uint64_t h;
  uint8_t key[32];
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
  if (!arg_handle(env, argv[0], &h)) return NULL;
  int rc = kolo_node_public_key(h, key);
  if (rc != KOLO_OK) {
    throw_kolo(env, rc, NULL);
    return NULL;
  }
  return buffer(env, key, 32);
}

static napi_value
node_addr(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1], v;
  uint64_t h;
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
  if (!arg_handle(env, argv[0], &h)) return NULL;
  char *addr = kolo_node_addr(h);
  if (addr == NULL) {
    napi_get_null(env, &v);
    return v;
  }
  napi_create_string_utf8(env, addr, NAPI_AUTO_LENGTH, &v);
  kolo_free(addr);
  return v;
}

static napi_value
node_leave(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value argv[2];
  uint64_t h;
  uint8_t topic[32];
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
  if (!arg_handle(env, argv[0], &h) || !arg_bytes32(env, argv[1], topic, "topic")) return NULL;
  int rc = kolo_node_leave(h, topic);
  if (rc != KOLO_OK) throw_kolo(env, rc, NULL);
  return NULL;
}

static int
run_read(op *o) {
  return kolo_stream_read(o->h, o->buf, o->len, &o->n, &o->err);
}

// read(stream, size): Promise<Buffer | null>, null at the end of the stream.
static napi_value
stream_read(napi_env env, napi_callback_info info) {
  ARGS(2)
  int size;
  CHECK(arg_handle(env, argv[0], &o->h))
  CHECK(arg_int(env, argv[1], &size))
  o->len = size < 1 ? 1 : size > MAX_READ ? MAX_READ : (size_t) size;
  o->buf = malloc(o->len);
  if (o->buf == NULL) {
    napi_throw_error(env, NULL, "out of memory");
    op_free(o);
    return NULL;
  }
  o->run = run_read;
  o->done = done_read;
  return start(env, o);
}

static int
run_write(op *o) {
  return kolo_stream_write(o->h, o->buf, o->len, &o->err);
}

// write(stream, data): Promise<void>; data is copied, so the caller may reuse it at once.
static napi_value
stream_write(napi_env env, napi_callback_info info) {
  ARGS(2)
  bool ok = false;
  napi_typedarray_type type;
  void *data;
  CHECK(arg_handle(env, argv[0], &o->h))
  if (napi_is_typedarray(env, argv[1], &ok) != napi_ok || !ok ||
      napi_get_typedarray_info(env, argv[1], &type, &o->len, &data, NULL, NULL) != napi_ok || type != napi_uint8_array) {
    napi_throw_type_error(env, NULL, "data must be a Uint8Array");
    op_free(o);
    return NULL;
  }
  o->buf = malloc(o->len ? o->len : 1);
  if (o->buf == NULL) {
    napi_throw_error(env, NULL, "out of memory");
    op_free(o);
    return NULL;
  }
  memcpy(o->buf, data, o->len);
  o->run = run_write;
  return start(env, o);
}

static int
run_close_write(op *o) {
  return kolo_stream_close_write(o->h, &o->err);
}

// closeWrite(stream): Promise<void>
static napi_value
stream_close_write(napi_env env, napi_callback_info info) {
  ARGS(1)
  CHECK(arg_handle(env, argv[0], &o->h))
  o->run = run_close_write;
  return start(env, o);
}

// free(stream): stops the stream and frees it; pending reads and writes reject.
static napi_value
stream_free(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1];
  uint64_t h;
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
  if (!arg_handle(env, argv[0], &h)) return NULL;
  addon_env *e;
  napi_get_instance_data(env, (void **) &e);
  list_remove(&e->streams, h);
  kolo_stream_free(h);
  return NULL;
}

static napi_value
abi_version(napi_env env, napi_callback_info info) {
  napi_value v;
  napi_create_int32(env, kolo_abi_version(), &v);
  return v;
}

// Go's runtime re-installs the process's SIGINT and SIGTERM handlers with SA_ONSTACK, and macOS does not report
// SA_RESETHAND, so it is lost: Node's exit handler, which re-raises the signal, then runs for ever and Ctrl-C does not
// exit. Node's handler is the one without SA_RESTART (libuv's, for process.on listeners, has it), so it gets it back.
static void
restore_exit_handlers(void) {
#ifdef __APPLE__
  int sigs[] = {SIGINT, SIGTERM};
  for (int i = 0; i < 2; i++) {
    struct sigaction sa;
    if (sigaction(sigs[i], NULL, &sa) != 0) continue;
    if (sa.sa_handler == SIG_DFL || sa.sa_handler == SIG_IGN || sa.sa_flags & SA_RESTART) continue;
    sa.sa_flags |= SA_RESETHAND;
    sigaction(sigs[i], &sa, NULL);
  }
#endif
}

// teardown runs when the environment ends (a Worker terminated, a renderer reloaded, the process exiting). Closing its
// nodes and streams ends every waiting call, and it waits for their threads, so none touches the threadsafe function
// after Node.js deletes it: cleanup hooks run newest first, and this one was added after the function was created.
static void
teardown(void *arg) {
  addon_env *e = arg;
  for (size_t i = 0; i < e->streams.len; i++) kolo_stream_free(e->streams.h[i]);
  for (size_t i = 0; i < e->nodes.len; i++) kolo_node_close(e->nodes.h[i]);
  e->streams.len = e->nodes.len = 0;
  uv_mutex_lock(&e->mu);
  while (e->inflight > 0) uv_cond_wait(&e->cond, &e->mu);
  uv_mutex_unlock(&e->mu);
}

static void
env_free(napi_env env, void *data, void *hint) {
  addon_env *e = data;
  uv_mutex_destroy(&e->mu);
  uv_cond_destroy(&e->cond);
  free(e->nodes.h);
  free(e->streams.h);
  free(e);
}

// Node.js unloads an addon when the last Worker that loaded it ends, and the Go runtime cannot be unloaded: its
// threads and signal handlers would run unmapped code. Opening the addon once more with RTLD_NODELETE (pinning it, on
// Windows) keeps it.
static void
keep_loaded(void) {
#ifdef _WIN32
  HMODULE self;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR) keep_loaded, &self);
#else
  Dl_info info;
  if (dladdr((void *) keep_loaded, &info) != 0 && info.dli_fname != NULL) dlopen(info.dli_fname, RTLD_LAZY | RTLD_NODELETE);
#endif
}

#ifdef _WIN32
// cmake-napi's delay-load hook looks for libkolo.dll through an ANSI path of at most MAX_PATH characters, and the
// process dies when the DLL cannot be loaded. Loading it here first, from the wide path, lets the delay load find it
// by name, and turns a missing DLL into a JavaScript error.
static DWORD
load_libkolo(void) {
  enum { size = 32768 };
  HMODULE self;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR) load_libkolo, &self)) return GetLastError();
  WCHAR *path = malloc(size * sizeof *path);
  if (path == NULL) return ERROR_OUTOFMEMORY;
  const WCHAR name[] = L"\\libkolo.dll";
  DWORD len = GetModuleFileNameW(self, path, size);
  DWORD err = 0;
  if (len == 0 || len >= size - sizeof name / sizeof *name) {
    err = len == 0 ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
  } else {
    // The DLL is in the folder named after the addon, as cmake-napi installs it: x.node next to x\libkolo.dll.
    if (len > 5 && _wcsicmp(path + len - 5, L".node") == 0) {
      path[len - 5] = L'\0';
    } else {
      WCHAR *sep = wcsrchr(path, L'\\');
      if (sep != NULL) *sep = L'\0';
    }
    memcpy(path + wcslen(path), name, sizeof name);
    if (LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) == NULL) err = GetLastError();
  }
  free(path);
  return err;
}
#endif

NAPI_MODULE_INIT() {
#ifdef _WIN32
  DWORD err = load_libkolo();
  if (err != 0) {
    char msg[96];
    snprintf(msg, sizeof msg, "kolo: cannot load libkolo.dll from the addon's folder (Windows error %lu)", err);
    napi_throw_error(env, NULL, msg);
    return NULL;
  }
#endif
  kolo_abi_version(); // waits for the Go runtime to start
  keep_loaded();
  restore_exit_handlers();
  addon_env *e = calloc(1, sizeof *e);
  napi_value name;
  napi_create_string_utf8(env, "kolo", NAPI_AUTO_LENGTH, &name);
  if (e == NULL || napi_create_threadsafe_function(env, NULL, NULL, name, 0, 1, NULL, NULL, e, call_js, &e->tsfn) != napi_ok) {
    free(e);
    napi_throw_error(env, NULL, "kolo: cannot set up the addon");
    return NULL;
  }
  napi_unref_threadsafe_function(env, e->tsfn);
  uv_mutex_init(&e->mu);
  uv_cond_init(&e->cond);
  napi_set_instance_data(env, e, env_free, NULL);
  napi_add_env_cleanup_hook(env, teardown, e);
  napi_property_descriptor props[] = {
    {"abiVersion", NULL, abi_version, NULL, NULL, NULL, napi_default, NULL},
    {"nodeNew", NULL, node_new, NULL, NULL, NULL, napi_default, NULL},
    {"nodeBootstrap", NULL, node_bootstrap, NULL, NULL, NULL, napi_default, NULL},
    {"nodePublicKey", NULL, node_public_key, NULL, NULL, NULL, napi_default, NULL},
    {"nodeAddr", NULL, node_addr, NULL, NULL, NULL, napi_default, NULL},
    {"nodeJoin", NULL, node_join, NULL, NULL, NULL, napi_default, NULL},
    {"nodeLeave", NULL, node_leave, NULL, NULL, NULL, napi_default, NULL},
    {"nodeConnect", NULL, node_connect, NULL, NULL, NULL, napi_default, NULL},
    {"nodeNext", NULL, node_next, NULL, NULL, NULL, napi_default, NULL},
    {"nodeOpenStream", NULL, node_open_stream, NULL, NULL, NULL, napi_default, NULL},
    {"nodeAcceptStream", NULL, node_accept_stream, NULL, NULL, NULL, napi_default, NULL},
    {"nodeClose", NULL, node_close, NULL, NULL, NULL, napi_default, NULL},
    {"streamRead", NULL, stream_read, NULL, NULL, NULL, napi_default, NULL},
    {"streamWrite", NULL, stream_write, NULL, NULL, NULL, napi_default, NULL},
    {"streamCloseWrite", NULL, stream_close_write, NULL, NULL, NULL, napi_default, NULL},
    {"streamFree", NULL, stream_free, NULL, NULL, NULL, napi_default, NULL},
  };
  napi_define_properties(env, exports, sizeof props / sizeof props[0], props);
  return exports;
}
