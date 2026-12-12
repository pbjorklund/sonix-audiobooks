#define _GNU_SOURCE 1

#include "http.h"
#include "network_ready.h"
#include "src/system/net/tls.h"
#include "src/system/core/lang.h"

#include <stdarg.h>

#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <pthread.h>
#include <resolv.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

// ---------------------------------------------------------------------------
// The last failure, for the caller to show
// ---------------------------------------------------------------------------
//
// Per thread, because there are two independent users: the radio's directory
// worker and its playback thread, and one must not overwrite the other's
// reason. Only failures that a person could act on are recorded -- a wrong
// clock, a missing certificate bundle -- because the point is a message worth
// putting on the screen, not a log line.

static __thread char last_error[192];

// URL of the last hop of this thread's last successful request; see
// http_last_final_url() in http.h.
static __thread char last_final_url[2600];

const char *http_last_final_url(void) { return last_final_url; }

// HTTP Date from the latest response on this thread, in UTC milliseconds (0 if absent).
static __thread long long last_server_time_ms;

long long http_last_server_time_ms(void) { return last_server_time_ms; }

// Whether this thread's last response was cut at the caller's body limit; see
// http_last_truncated() in http.h.
static __thread bool last_truncated;

bool http_last_truncated(void) { return last_truncated; }

static void clear_last_error(void) {
	last_error[0] = '\0';
}

static void set_last_error(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(last_error, sizeof(last_error), fmt, ap);
	va_end(ap);
}

const char *http_last_error(void) {
	return last_error[0] ? last_error : NULL;
}

// One checked conversion for every Content-Length the client consumes (§8.4):
// spaces are tolerated, digits are required, and a value that would not fit a
// signed 64-bit counter is a malformed response, not a size. The stream path
// refuses to open on it; the buffered path refuses the body -- accepting a
// wrapped 32-bit reading would deliver a wrong "complete" file.
static bool checked_content_length(const char *text, long long *out) {
	while (*text == ' ' || *text == '\t') {
		text++;
	}
	if (!*text) {
		return false;
	}
	long long value = 0;
	for (const char *p = text; *p; p++) {
		if (*p < '0' || *p > '9') {
			return false;
		}
		int digit = *p - '0';
		if (value > (LLONG_MAX - digit) / 10) {
			return false;
		}
		value = value * 10 + digit;
	}
	*out = value;
	return true;
}

// ---------------------------------------------------------------------------
// URL handling
// ---------------------------------------------------------------------------

typedef struct {
	char host[256];
	char path[2048]; // always starts with '/'
	int port;
	bool secure; // https://
} url_t;

static bool url_parse(const char *url, url_t *out) {
	if (!url) {
		return false;
	}

	const char *p;
	if (strncasecmp(url, "http://", 7) == 0) {
		out->secure = false;
		out->port = 80;
		p = url + 7;
	} else if (strncasecmp(url, "https://", 8) == 0) {
		out->secure = true;
		out->port = 443;
		p = url + 8;
	} else {
		return false;
	}

	const char *slash = strchr(p, '/');
	const char *hostend = slash ? slash : p + strlen(p);

	// An authority may carry user:pass@ -- radio stations occasionally do.
	const char *at = memchr(p, '@', (size_t)(hostend - p));
	if (at) {
		p = at + 1;
	}

	const char *colon = memchr(p, ':', (size_t)(hostend - p));
	size_t host_len = (size_t)((colon ? colon : hostend) - p);
	if (host_len == 0 || host_len >= sizeof(out->host)) {
		return false;
	}
	memcpy(out->host, p, host_len);
	out->host[host_len] = '\0';

	if (colon) {
		out->port = atoi(colon + 1);
		if (out->port <= 0 || out->port > 65535) {
			return false;
		}
	}

	// Never request a truncated path. Tidal segment URLs carry a signed query
	// (Policy, Signature, Key-Pair-Id) well past five hundred characters, and
	// cutting the tail yields a URL the CDN rejects with 403 -- a failure that
	// looks like a subscription problem from outside rather than a short
	// buffer. Fail loudly instead.
	const char *path = slash ? slash : "/";
	if (strlen(path) >= sizeof(out->path)) {
		fprintf(stderr, "http: address too long (%zu characters of path)\n", strlen(path));
		return false;
	}
	snprintf(out->path, sizeof(out->path), "%s", path);
	return true;
}

static bool url_same_origin(const char *left, const char *right) {
	url_t a, b;
	return url_parse(left, &a) && url_parse(right, &b) && a.secure == b.secure && a.port == b.port &&
			 strcasecmp(a.host, b.host) == 0;
}

char *http_url_encode(const char *in, char *out, size_t out_size) {
	static const char HEX[] = "0123456789ABCDEF";
	size_t o = 0;
	for (size_t i = 0; in && in[i] && o + 4 < out_size; i++) {
		unsigned char c = (unsigned char)in[i];
		bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
					c == '_' || c == '.' || c == '~';
		if (safe) {
			out[o++] = (char)c;
		} else {
			out[o++] = '%';
			out[o++] = HEX[c >> 4];
			out[o++] = HEX[c & 0x0f];
		}
	}
	if (out_size > 0) {
		out[o < out_size ? o : out_size - 1] = '\0';
	}
	return out;
}

// ---------------------------------------------------------------------------
// connecting
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// The resolver and a network that arrives late
//
// glibc reads /etc/resolv.conf once, on the process's first lookup, and keeps
// what it found for the life of the process. This one is 2.22, which predates
// the version that re-reads the file when its timestamp moves.
//
// The DHCP client writes that file when Wi-Fi associates, so any lookup made
// before the radio is up caches "no nameservers" permanently, and every later
// request fails to resolve. Watching the file closes that: when its timestamp
// or size has moved, res_init() drops the cached configuration and the next
// getaddrinfo() reads it again.
static void dns_follow_resolv_conf(void) {
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static time_t seen_mtime;
	static off_t seen_size;
	static bool seen;

	struct stat st;
	if (stat("/etc/resolv.conf", &st) != 0) {
		return; // no file to follow; nothing cached from it either
	}

	pthread_mutex_lock(&lock);
	bool changed = !seen || st.st_mtime != seen_mtime || st.st_size != seen_size;
	if (changed) {
		seen = true;
		seen_mtime = st.st_mtime;
		seen_size = st.st_size;
	}
	pthread_mutex_unlock(&lock);

	if (changed) {
		// The first sight counts too: something else in the player -- the clock,
		// a service check -- may have resolved a name before this function ever
		// ran, and it is that lookup which pins the wrong configuration.
		res_init();
		fprintf(stderr, "http: /etc/resolv.conf has moved; the resolver reads it again\n");
	}
}

// A socket with both directions bounded by `timeout_secs`. The receive timeout
// is what keeps a station that goes quiet from holding the radio thread: the
// read comes back EAGAIN and the caller can give up.
//
// With an active-operation slot, two more things hold (§8.2 line 463 / §8.5
// line 1028): the socket fd is published from just after creation so a wake
// aborts connect() and the TLS handshake, and a cancel that arrived during the
// (necessarily uninterruptible) resolver wait stops here -- BEFORE any
// connect attempt -- which is the documented "wakes before connect" bound.
// The fd is un-published immediately before it is closed, so a wake can never
// shut down an fd that has been closed and possibly re-opened elsewhere.
static int connect_to(const char *host, int port, int timeout_secs, http_op_t *op, bool *published_out) {
	char service[16];
	snprintf(service, sizeof(service), "%d", port);

	*published_out = false;

	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET; // the player has no IPv6 route in practice
	hints.ai_socktype = SOCK_STREAM;

	dns_follow_resolv_conf();

	struct addrinfo *list = NULL;
	if (getaddrinfo(host, service, &hints, &list) != 0 || !list) {
		// Every failure path here records a host and a reason, so that broken
		// DNS, a downed network and a dead server do not all reach the caller
		// as the same generic "cannot reach X".
		set_last_error(tr("http_dns_failed"), host);
		return -1;
	}

	// The resolver could not be interrupted; the bounded timeout has returned
	// us here. A cancel waiting since before the lookup stops now, without a
	// single connect attempt (§8.2 line 463).
	if (http_op_cancelled(op)) {
		freeaddrinfo(list);
		return -1;
	}

	int fd = -1;
	for (struct addrinfo *a = list; a; a = a->ai_next) {
		if (http_op_cancelled(op)) {
			break;
		}
		fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
		if (fd < 0) {
			continue;
		}

		struct timeval tv = {.tv_sec = timeout_secs, .tv_usec = 0};
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

		// Publish before connect(): a wake during the connect wait shuts the
		// socket down, and the fd is un-published before every close below.
		http_op_publish_fd(op, fd);
		*published_out = true;

		if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
			break;
		}
		http_op_unpublish(op);
		*published_out = false;
		close(fd);
		fd = -1;
	}

	freeaddrinfo(list);
	if (fd < 0) {
		// The address resolved but the connection did not: a different fault
		// from DNS, and worth its own message. A cancelled stop lands here
		// too, silently: the caller reads the cancellation from the op.
		if (!http_op_cancelled(op)) {
			set_last_error(tr("http_connect_failed"), host, port);
		}
	}
	return fd;
}

// ---------------------------------------------------------------------------
// One connection, plain or wrapped
// ---------------------------------------------------------------------------
//
// Everything below reads and writes through this instead of recv()/send()
// directly, so that the framing code (chunked, content-length, close-delimited,
// ICY) exists once and serves plain and TLS connections alike.

typedef struct {
	int fd;
	tls_conn_t *tls; // NULL on a plain http:// connection
} conn_t;

static int conn_read(conn_t *c, void *buf, size_t len) {
	if (c->tls) {
		return tls_read(c->tls, buf, (int)len);
	}
	ssize_t n = recv(c->fd, buf, len, 0);
	return n < 0 ? -1 : (int)n;
}

static bool conn_write_all(conn_t *c, const char *data, size_t len) {
	size_t sent = 0;
	while (sent < len) {
		int n;
		if (c->tls) {
			n = tls_write(c->tls, data + sent, (int)(len - sent));
		} else {
			ssize_t r = send(c->fd, data + sent, len - sent, MSG_NOSIGNAL);
			n = r <= 0 ? -1 : (int)r;
		}
		if (n <= 0) {
			return false;
		}
		sent += (size_t)n;
	}
	return true;
}

static void conn_close(conn_t *c) {
	if (c->tls) {
		tls_free(c->tls);
		c->tls = NULL;
	}
	if (c->fd >= 0) {
		close(c->fd);
		c->fd = -1;
	}
}

// Close with an active-operation slot: the fd must be un-published BEFORE it
// can be closed, so a wake can never capture a dead fd number (§8.5 line
// 1157: wake-safe publication). Every op-aware close path goes through this.
static void conn_close_op(conn_t *c, http_op_t *op) {
	http_op_unpublish(op);
	conn_close(c);
}

// One blocking read under the op window: never start one a cancel already
// asked to skip; wake a blocked one through the published fd. The mutex is
// held for the two pointer writes only (§8.5 line 1028).
static int conn_read_op(conn_t *c, void *buf, size_t len, http_op_t *op) {
	if (http_op_cancelled(op)) {
		return -1; // the stop predates this read; do not touch the network
	}
	if (op) {
		http_op_publish_fd(op, c->fd);
	}
	int n = conn_read(c, buf, len);
	if (op) {
		http_op_unpublish(op);
	}
	return n;
}

// The write side of the same window: the request write can also sit in a
// stalled send, and shutdown() ends that too.
static bool conn_write_all_op(conn_t *c, const char *data, size_t len, http_op_t *op) {
	if (http_op_cancelled(op)) {
		return false;
	}
	if (op) {
		http_op_publish_fd(op, c->fd);
	}
	bool ok = conn_write_all(c, data, len);
	if (op) {
		http_op_unpublish(op);
	}
	return ok;
}

// Connects and, for an https:// URL, completes the TLS handshake. `err` gets
// the reason a handshake failed, which is worth carrying up: "expired
// certificate" almost always means the device clock is wrong, and that is
// something the user can fix.
//
// With an op, the fd stays published from connect() through the handshake, so
// a wake aborts either; it is un-published before returning (success leaves no
// window open -- phase publication is per blocking phase, per §8.5 line 1157).
static bool conn_open(conn_t *c, const url_t *u, int timeout_secs, char *err, size_t err_size, http_op_t *op) {
	c->fd = -1;
	c->tls = NULL;
	if (err && err_size) err[0] = 0;
	if (!network_ready()) { set_last_error("%s", tr("enable_wi_fi_first")); return false; }
	bool published = false;
	c->fd = connect_to(u->host, u->port, timeout_secs, op, &published);
	if (c->fd < 0) {
		// A cancelled stop is not a network fault worth logging against the
		// server address; the op carries the outcome to the caller.
		if (!http_op_cancelled(op)) {
			fprintf(stderr, "http: cannot reach %s:%d (%s)\n", u->host, u->port,
					http_last_error() ? http_last_error() : "?");
		}
		return false;
	}

	if (!u->secure) {
		http_op_unpublish(op);
		return true;
	}

	c->tls = tls_client(c->fd, u->host, err, err_size);
	http_op_unpublish(op);
	if (!c->tls) {
		fprintf(stderr, "http: TLS to %s failed: %s\n", u->host, (err && err[0]) ? err : "?");
		if (err && err[0]) {
			set_last_error("%s", err);
		}
		close(c->fd);
		c->fd = -1;
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// response headers
// ---------------------------------------------------------------------------

// Reads until the blank line that ends the headers. Anything read past it is
// body and is handed back in `body`/`body_len` -- with a stream there is no
// way to put it back on the socket.
//
// Returns the status code, or -1. Each blocking read inside runs in the op's
// publish window (`op` may be NULL: the historical non-wakeable behavior).
static int read_headers(conn_t *c, char *headers, size_t headers_size, char *body, size_t body_size,
						int *body_len, http_op_t *op) {
	size_t used = 0;
	*body_len = 0;

	while (used + 1 < headers_size) {
		int n = conn_read_op(c, headers + used, headers_size - used - 1, op);
		if (n <= 0) {
			return -1;
		}
		used += (size_t)n;
		headers[used] = '\0';

		char *end = strstr(headers, "\r\n\r\n");
		size_t skip = 4;
		if (!end) {
			// Some shoutcast servers separate with bare newlines.
			end = strstr(headers, "\n\n");
			skip = 2;
		}
		if (!end) {
			continue;
		}

		size_t header_len = (size_t)(end - headers) + skip;
		size_t extra = used - header_len;
		if (extra > body_size) {
			// Silently dropping these would desynchronise everything that
			// follows. The caller's buffer is sized so this cannot happen;
			// if it ever does, say so rather than corrupt the stream.
			return -1;
		}
		memcpy(body, headers + header_len, extra);
		*body_len = (int)extra;
		headers[header_len] = '\0';
		break;
	}

	// "HTTP/1.1 200 OK", or shoutcast's own "ICY 200 OK".
	const char *space = strchr(headers, ' ');
	if (!space) {
		return -1;
	}
	return atoi(space + 1);
}

// Copies the value of `name` (case-insensitive, without the trailing CR) out
// of a header block. Returns false when the header is not there.
static bool header_value(const char *headers, const char *name, char *out, size_t out_size) {
	size_t name_len = strlen(name);
	const char *line = headers;

	while (line && *line) {
		if (strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
			const char *v = line + name_len + 1;
			while (*v == ' ' || *v == '\t') {
				v++;
			}
			size_t len = strcspn(v, "\r\n");
			if (len >= out_size) {
				len = out_size - 1;
			}
			memcpy(out, v, len);
			out[len] = '\0';
			return true;
		}
		line = strchr(line, '\n');
		if (line) {
			line++;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
// http_get
// ---------------------------------------------------------------------------

// A growing byte buffer for the response body.
typedef struct {
	char *data;
	size_t used;
	size_t cap;
	size_t limit;
	bool truncated; // the caller's limit cut a body that had more coming
} body_t;

static bool body_reserve(body_t *b, size_t extra) {
	if (b->used + extra + 1 <= b->cap) {
		return true;
	}
	if (b->cap >= b->limit) {
		b->truncated = true; // at the ceiling, with more of the body arriving
		return false;        // truncate rather than eat the heap
	}

	size_t want = b->cap ? b->cap : 16 * 1024;
	while (want < b->used + extra + 1) {
		want *= 2;
		if (want >= b->limit) {
			want = b->limit;
			break;
		}
	}

	char *grown = realloc(b->data, want + 1);
	if (!grown) {
		return false;
	}
	b->data = grown;
	b->cap = want;
	return true;
}

static bool body_append(body_t *b, const char *data, size_t len) {
	if (!body_reserve(b, len)) {
		return false;
	}
	size_t room = b->cap - b->used;
	if (len > room) {
		len = room;
	}
	memcpy(b->data + b->used, data, len);
	b->used += len;
	return true;
}

// Reads the rest of the body when the server framed it by closing the
// connection (HTTP/1.0, or Connection: close with no length).
static void read_until_close(conn_t *c, body_t *b, http_op_t *op) {
	char buf[8192];
	for (;;) {
		int got = conn_read_op(c, buf, sizeof(buf), op);
		if (got <= 0) {
			return;
		}
		if (!body_append(b, buf, (size_t)got)) {
			return;
		}
		if (http_op_cancelled(op)) {
			return; // stop between this chunk and the next blocked read
		}
	}
}

// The same, for a body of a known length.
//
// Returns false when less arrived than the server promised. The distinction
// matters: a Tidal segment cut in half by a Wi-Fi hiccup and accepted as good
// becomes a gap mid-track, inside a file then marked complete and never
// re-downloaded.
static bool read_length(conn_t *c, body_t *b, size_t content_length, http_op_t *op) {
	char buf[8192];
	while (b->used < content_length) {
		size_t want = content_length - b->used;
		if (want > sizeof(buf)) {
			want = sizeof(buf);
		}
		int got = conn_read_op(c, buf, want, op);
		if (got <= 0) {
			return false;
		}
		if (!body_append(b, buf, (size_t)got)) {
			// Not a failure: body_append refuses once the caller's own limit
			// is reached, which is deliberate truncation, not a broken
			// response. The radio relies on it -- a playlist larger than its
			// limit is still usable because the URL it wants is at the top.
			// Only the case above is a failure: the server stopped short of
			// what it promised.
			return true;
		}
		if (http_op_cancelled(op)) {
			return false;
		}
	}
	return true;
}

// A tiny reader over "whatever is already in the buffer, then the socket",
// used to unpack a chunked body without a second copy of the framing logic.
typedef struct {
	conn_t *conn;
	const char *lead;
	size_t lead_len;
	size_t lead_pos;
	http_op_t *op; // publication window around every socket read; may be NULL
} source_t;

static int source_read(source_t *src, char *out, size_t len) {
	if (src->lead_pos < src->lead_len) {
		size_t take = src->lead_len - src->lead_pos;
		if (take > len) {
			take = len;
		}
		memcpy(out, src->lead + src->lead_pos, take);
		src->lead_pos += take;
		return (int)take;
	}
	int got = conn_read_op(src->conn, out, len, src->op);
	return got <= 0 ? 0 : got;
}

static bool source_read_exact(source_t *src, char *out, size_t len) {
	size_t got = 0;
	while (got < len) {
		int n = source_read(src, out + got, len - got);
		if (n <= 0) {
			return false;
		}
		got += (size_t)n;
	}
	return true;
}

// Reads one CRLF-terminated line (without the terminator) into `out`.
static bool source_read_line(source_t *src, char *out, size_t out_size) {
	size_t n = 0;
	for (;;) {
		char c;
		if (!source_read_exact(src, &c, 1)) {
			return false;
		}
		if (c == '\n') {
			while (n > 0 && (out[n - 1] == '\r')) {
				n--;
			}
			out[n] = '\0';
			return true;
		}
		if (n + 1 < out_size) {
			out[n++] = c;
		}
	}
}

// Transfer-Encoding: chunked. Each chunk is a hex length, CRLF, that many
// bytes, CRLF; a zero length ends the body.
//
// The API's own answers are not chunked, but a proxy in front of one of the
// mirrors may chunk a long reply -- and a long reply is exactly what a list of
// stations is.
static void read_chunked(source_t *src, body_t *b) {
	char line[64];
	for (;;) {
		if (!source_read_line(src, line, sizeof(line))) {
			return;
		}

		// The length may carry chunk extensions after a ';'.
		char *semi = strchr(line, ';');
		if (semi) {
			*semi = '\0';
		}
		long len = strtol(line, NULL, 16);
		if (len <= 0) {
			return; // the last chunk (trailers, if any, are of no interest)
		}

		char buf[8192];
		size_t left = (size_t)len;
		while (left > 0) {
			size_t want = left > sizeof(buf) ? sizeof(buf) : left;
			if (!source_read_exact(src, buf, want)) {
				return;
			}
			if (!body_append(b, buf, want)) {
				return;
			}
			left -= want;
		}

		char crlf[2];
		if (!source_read_exact(src, crlf, 2)) {
			return;
		}
	}
}

// The Host header must carry the port when it is not the scheme's default
// (RFC 7230 5.4). Without it a server on a non-standard port does not know
// which address it answers for, and anything that builds a URL from Host (an
// API returning a file link, an absolute redirect) builds it on port 80, where
// it is not listening.
static void host_header_value(const url_t *u, char *out, size_t size) {
	bool standard = (u->secure && u->port == 443) || (!u->secure && u->port == 80);
	if (standard) {
		snprintf(out, size, "%s", u->host);
	} else {
		snprintf(out, size, "%s:%d", u->host, u->port);
	}
}

// One request/response, no redirect handling. `location` is filled when the
// status is a redirect. `op`, when present, wraps every blocking phase in the
// active-operation publication window (§8.5 line 1157) and stops the request
// at once when the op is cancelled.
static bool get_once(const url_t *u, const http_req_t *req, char **out, size_t *out_len, size_t limit,
					 int timeout_secs, int *status_out, char *location, size_t location_size, char *err,
					 size_t err_size, http_op_t *op) {
	const char *method = req->method && req->method[0] ? req->method : "GET";
	const char *extra_headers = req->extra_headers;
	bool want_error_body = req->want_error_body;

	size_t body_len = 0;
	if (req->body) {
		body_len = req->body_len ? req->body_len : strlen(req->body);
	}

	conn_t conn;
	if (!conn_open(&conn, u, timeout_secs, err, err_size, op)) {
		return false;
	}

	// HTTP/1.0: a 1.0 request may not be answered with a chunked body, so the
	// common case stays simple. Chunked is handled below anyway, because
	// "may not" and "does not" are different things once a proxy is involved.
	// The extra headers are for Qobuz, which wants the app credentials there.
	// They arrive already CRLF-terminated, one per line.
	char host_header[300];
	host_header_value(u, host_header, sizeof(host_header));

	// A body needs two more headers. Content-Length always, even at zero:
	// without it a server expecting a body waits until its own timeout, and
	// this is HTTP/1.0 where there is no other way to say where the body ends.
	char body_headers[128];
	body_headers[0] = '\0';
	if (req->body) {
		snprintf(body_headers, sizeof(body_headers), "Content-Type: %s\r\nContent-Length: %zu\r\n",
				 req->content_type && req->content_type[0] ? req->content_type
														   : "application/x-www-form-urlencoded",
				 body_len);
	}

	char request[4096];
	int n = snprintf(request, sizeof(request),
					 "%s %s HTTP/1.0\r\n"
					 "Host: %s\r\n"
					 "User-Agent: " HTTP_USER_AGENT "\r\n"
					 "Accept: %s\r\n"
					 "Accept-Encoding: identity\r\n"
					 "Connection: close\r\n"
					 "%s"
					 "%s"
					 "\r\n",
					 method, u->path, host_header, req->accept ? req->accept : "*/*", body_headers, extra_headers ? extra_headers : "");
	// Compare the length against the buffer, not just against zero: snprintf
	// truncates but returns what it would have written, so an over-long
	// request would put bytes from past the end of the stack on the wire. It
	// fits with room today; this check keeps it fitting when someone adds a
	// longer header.
	if (n <= 0 || (size_t)n >= sizeof(request) ||
		!conn_write_all_op(&conn, request, (size_t)n, op)) {
		conn_close_op(&conn, op);
		return false;
	}

	// The body goes out as a separate write rather than concatenated into
	// `request`: a long body would overflow that buffer silently, and snprintf
	// would truncate a request that has already declared its length.
	if (body_len > 0 && !conn_write_all_op(&conn, req->body, body_len, op)) {
		conn_close_op(&conn, op);
		return false;
	}

	char headers[HTTP_HEADER_BUFFER];
	char lead[HTTP_HEADER_BUFFER];
	int lead_len = 0;
	int status = read_headers(&conn, headers, sizeof(headers), lead, sizeof(lead), &lead_len, op);
	*status_out = status;
	last_server_time_ms = 0;
	char date[80];
	struct tm utc = {0};
	if (header_value(headers, "Date", date, sizeof(date)) &&
		strptime(date, "%a, %d %b %Y %H:%M:%S GMT", &utc)) {
		time_t epoch = timegm(&utc);
		if (epoch > 0) last_server_time_ms = (long long)epoch * 1000;
	}

	if (status >= 300 && status < 400) {
		location[0] = '\0';
		header_value(headers, "Location", location, location_size);
		conn_close_op(&conn, op);
		return false; // the caller decides whether to follow
	}
	// An API's 4xx is not silence: the body carries the reason, and that is
	// what to show instead of "it did not work". Callers opt in.
	// Any 2xx is fine for callers that allow a missing body: a DELETE's
	// success is read from the status code, and that code is 204.
	bool ok_status = status == 200 || (req->allow_empty_body && status >= 200 && status < 300);
	if (!ok_status && !(want_error_body && status >= 400 && status < 500)) {
		fprintf(stderr, "http: %s%s -> status %d\n", u->host, u->path, status);
		// The status goes into last_error as well as the log, so that a server
		// that answered by saying no is not reported to the caller as silence.
		if (!last_error[0]) {
			set_last_error(tr("http_server_answered"), status);
		}
		conn_close_op(&conn, op);
		return false;
	}

	body_t body = {.limit = limit};

	char encoding[64];
	bool chunked = header_value(headers, "Transfer-Encoding", encoding, sizeof(encoding)) &&
				   strcasestr(encoding, "chunked") != NULL;

	if (chunked) {
		source_t src = {.conn = &conn, .lead = lead, .lead_len = (size_t)lead_len, .lead_pos = 0, .op = op};
		read_chunked(&src, &body);
	} else {
		if (lead_len > 0 && !body_append(&body, lead, (size_t)lead_len)) {
			conn_close_op(&conn, op);
			free(body.data);
			return false;
		}

		char length_text[32];
		if (header_value(headers, "Content-Length", length_text, sizeof(length_text))) {
			long long claimed = 0;
			if (!checked_content_length(length_text, &claimed)) {
				// A non-numeric or overflowing length frames nothing: no body
				// is delivered from it (§8.4, reject before reading).
				fprintf(stderr, "http: %s%s -> malformed Content-Length\n", u->host, u->path);
				conn_close_op(&conn, op);
				free(body.data);
				return false;
			}
			// Beyond the caller's limit every reading is the deliberate
			// truncation case below, so clamping the claim there is
			// behavior-identical and keeps the loop counters in size_t.
			// A claim over the limit is itself the truncation signal: the
			// framing can never deliver what the header promised, whatever
			// the socket then carries (this parse is long long end to end,
			// so a 3000000000-byte claim stays 3000000000 on a 32-bit long).
			size_t content_length =
				claimed >= (long long)body.limit ? (size_t)body.limit : (size_t)claimed;
			if (claimed > (long long)body.limit) {
				body.truncated = true;
			}
			if (!read_length(&conn, &body, content_length, op)) {
				// Less than promised: the response is broken, not short.
				// Delivering it anyway means half a JPEG or, worse, an audio
				// segment with a hole in it, accepted as good and cached.
				// A wake that ended this read is the caller's deliberate
				// stop, not a broken response -- and its log stays quiet.
				if (!http_op_woken_current(op)) {
					fprintf(stderr, "http: %s%s -> body cut short\n", u->host, u->path);
				}
				conn_close_op(&conn, op);
				free(body.data);
				return false;
			}
		} else {
			read_until_close(&conn, &body, op);
		}
	}

	conn_close_op(&conn, op);

	// Publish this hop's truncation outcome before anything else inspects the
	// body: a redirect hop overwrites it with the next hop's, and a failed hop
	// leaves the reset value from http_request(). Callers only consult it
	// after a success, so the exact state after a failure is not a contract.
	last_truncated = body.truncated;

	if (!body.data) {
		// An empty 200 is not an answer to anything asked here, except for
		// callers that allow it: those get an allocated empty string rather
		// than NULL, so the caller always free()s exactly once.
		if (req->allow_empty_body) {
			body.data = calloc(1, 1);
			if (!body.data) {
				return false;
			}
			body.used = 0;
		} else {
			fprintf(stderr, "http: %s%s -> %d with no body\n", u->host, u->path, status);
			return false;
		}
	}
	body.data[body.used] = '\0';

	*out = body.data;
	if (out_len) {
		*out_len = body.used;
	}
	return true;
}

bool http_get(const char *url, char **out, size_t *out_len, size_t limit, int timeout_secs) {
	return http_get_ex(url, NULL, false, out, out_len, limit, timeout_secs, NULL);
}

bool http_get_ex(const char *url, const char *extra_headers, bool want_error_body, char **out, size_t *out_len,
				 size_t limit, int timeout_secs, int *status_out) {
	http_req_t req = {.extra_headers = extra_headers, .want_error_body = want_error_body};
	return http_request(url, &req, out, out_len, limit, timeout_secs, status_out);
}

bool http_request(const char *url, const http_req_t *req, char **out, size_t *out_len, size_t limit, int timeout_secs,
				  int *status_out) {
	static const http_req_t plain_get;
	if (!req) {
		req = &plain_get;
	}
	if (!url || !out) {
		return false;
	}
	if (status_out) {
		*status_out = 0;
	}
	if (req->op) {
		http_op_begin(req->op); // wakes from here on belong to this request
	}

	clear_last_error();
	// The truncation signal is per request, like last_error: get_once()
	// publishes its hop's outcome, and a new request starts from "not cut".
	last_truncated = false;

	char current[2600];
	snprintf(current, sizeof(current), "%s", url);

	// The request changes hop by hop: after a redirect that changes the
	// method, what gets re-sent is a GET with no body.
	http_req_t hop_req = *req;

	for (int hop = 0; hop <= HTTP_MAX_REDIRECTS; hop++) {
		url_t u;
		if (!url_parse(current, &u)) {
			set_last_error(tr("http_bad_address"), current);
			return false;
		}

		int status = 0;
		char location[2048] = "";
		char err[192] = "";
		bool ok = get_once(&u, &hop_req, out, out_len, limit, timeout_secs, &status, location, sizeof(location),
						   err, sizeof(err), hop_req.op);
		if (status_out) {
			*status_out = status;
		}
		if (ok) {
			// The URL that actually answered, for callers that need it: after
			// a 302 it is no longer the one asked for, and an HLS manifest's
			// relative URLs resolve against this one.
			snprintf(last_final_url, sizeof(last_final_url), "%s", current);
			return true;
		}
		if (status < 300 || status >= 400 || !location[0]) {
			return false;
		}

		// Always on 303, and on 301/302 for anything that is not GET or HEAD:
		// the target is fetched with a GET and no body. That is what browsers
		// have done for twenty years and what servers assume -- re-sending a
		// POST with its body to an address that just said "look elsewhere"
		// can, at worst, write it twice. 307 and 308 exist to mean "repeat it
		// as-is", so they change nothing here.
		if (status == 303 || ((status == 301 || status == 302) && hop_req.method &&
							  strcmp(hop_req.method, "GET") != 0 && strcmp(hop_req.method, "HEAD") != 0)) {
			hop_req.method = "GET";
			hop_req.body = NULL;
			hop_req.body_len = 0;
			hop_req.content_type = NULL;
		}

		// A relative Location keeps the scheme and authority it came from; an
		// absolute one may switch between http and https, and plenty of hosts
		// answer port 80 with nothing but a redirect to their https self.
		char next[2600];
		if (location[0] == '/') {
			char base[512];
			snprintf(base, sizeof(base), "%s://%s:%d", u.secure ? "https" : "http", u.host, u.port);
			snprintf(next, sizeof(next), "%s%s", base, location);
		} else snprintf(next, sizeof(next), "%s", location);
		if (!url_same_origin(current, next)) {
			if ((hop_req.op && hop_req.op->same_origin_only) || hop_req.same_origin_only) {
				set_last_error("request redirect changed origin");
				return false;
			}
			hop_req.extra_headers = NULL;
		}
		snprintf(current, sizeof(current), "%s", next);
	}
	return false;
}

// ---------------------------------------------------------------------------
// streaming
// ---------------------------------------------------------------------------

// A conn_t view of a stream, so the reading code below is the same code the
// rest of the file uses.
static conn_t stream_conn(http_stream_t *st) {
	conn_t c = {.fd = st->fd, .tls = (tls_conn_t *)st->tls};
	return c;
}

static bool stream_open_once(http_stream_t *st, const char *url, const char *extra_headers, int timeout_secs, int *status_out,
							 char *location, size_t location_size, http_op_t *op) {
	url_t u;
	if (!url_parse(url, &u)) {
		return false;
	}

	conn_t conn;
	char err[192] = "";
	if (!conn_open(&conn, &u, timeout_secs, err, sizeof(err), op)) {
		return false;
	}

	// Nagle off: the request is one small write, and waiting to coalesce it
	// costs a round trip on a link that is already the slow part. (Under TLS
	// the handshake has already happened by now, so this only affects the
	// request itself -- which is exactly what it is for.)
	int one = 1;
	setsockopt(conn.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

	char host_header[300];
	host_header_value(&u, host_header, sizeof(host_header));

	char request[4096];
	int n = snprintf(request, sizeof(request),
					 "GET %s HTTP/1.0\r\n" // 1.0: no chunking, no keep-alive to argue about
					 "Host: %s\r\n"
					 "User-Agent: " HTTP_USER_AGENT "\r\n"
					 "Icy-MetaData: 1\r\n"
					 "Accept: */*\r\n"
					 "%s"
					 "\r\n",
					 u.path, host_header, extra_headers ? extra_headers : "");
	// As above: snprintf returns what it would have written, not what it did.
	if (n <= 0 || (size_t)n >= sizeof(request) || !conn_write_all_op(&conn, request, (size_t)n, op)) {
		conn_close_op(&conn, op);
		return false;
	}

	char headers[HTTP_HEADER_BUFFER];
	int status = read_headers(&conn, headers, sizeof(headers), st->lead, sizeof(st->lead), &st->lead_len, op);
	*status_out = status;

	if (status >= 300 && status < 400) {
		location[0] = '\0';
		header_value(headers, "Location", location, location_size);
		conn_close_op(&conn, op);
		return false;
	}
	if (status != 200) {
		conn_close_op(&conn, op);
		return false;
	}

	st->fd = conn.fd;
	st->tls = conn.tls;
	st->lead_pos = 0;

	header_value(headers, "Content-Type", st->content_type, sizeof(st->content_type));

	// The length, when the server states one. A radio station never does (it
	// does not end), a downloaded file does: this is what turns an endless
	// spinner into a progress bar. Overflow or non-numeric bytes are a broken
	// response: refusing the open is what keeps a wrapped counter from ever
	// driving a length check below (§8.4).
	char length_text[32];
	st->content_length = 0;
	if (header_value(headers, "Content-Length", length_text, sizeof(length_text)) &&
		!checked_content_length(length_text, &st->content_length)) {
		conn_close_op(&conn, op);
		set_last_error("malformed Content-Length response header");
		return false;
	}

	header_value(headers, "icy-name", st->icy_name, sizeof(st->icy_name));
	header_value(headers, "icy-genre", st->icy_genre, sizeof(st->icy_genre));

	char metaint[32];
	if (header_value(headers, "icy-metaint", metaint, sizeof(metaint))) {
		st->icy_metaint = atoi(metaint);
		if (st->icy_metaint < 0 || st->icy_metaint > 1024 * 1024) {
			st->icy_metaint = 0;
		}
	}
	st->meta_countdown = st->icy_metaint;

	return true;
}

bool http_stream_open_ex(http_stream_t *st, const char *url, const char *extra_headers, int timeout_secs) {
	return http_stream_open_ex_op(st, url, extra_headers, timeout_secs, NULL, NULL);
}

bool http_stream_open_ex_op(http_stream_t *st, const char *url, const char *extra_headers, int timeout_secs,
							http_op_t *op, int *status_out) {
	if (!st || !url) {
		return false;
	}
	if (status_out) {
		*status_out = 0;
	}
	if (op) {
		http_op_begin(op); // wakes from here on belong to this open
	}
	memset(st, 0, sizeof(*st));
	st->fd = -1;
	clear_last_error();

	char current[2600];
	snprintf(current, sizeof(current), "%s", url);
	const char *hop_headers = extra_headers;

	for (int hop = 0; hop <= HTTP_MAX_REDIRECTS; hop++) {
		int status = 0;
		char location[2048] = "";
		if (stream_open_once(st, current, hop_headers, timeout_secs, &status, location, sizeof(location), op)) {
			if (status_out) {
				*status_out = status;
			}
			return true;
		}
		if (status_out) {
			*status_out = status;
		}
		if (status < 300 || status >= 400 || !location[0]) {
			return false;
		}

		char next[2600];
		if (location[0] == '/') {
			url_t u;
			if (!url_parse(current, &u)) {
				return false;
			}
			char base[512];
			snprintf(base, sizeof(base), "%s://%s:%d", u.secure ? "https" : "http", u.host, u.port);
			snprintf(next, sizeof(next), "%s%s", base, location);
		} else {
			snprintf(next, sizeof(next), "%s", location);
		}
		// Bearer credentials belong to the original server. Audiobookshelf may
		// redirect media to object storage; follow it, but never disclose its
		// Authorization header to a different origin.
		if (!url_same_origin(current, next)) {
			if (op && op->same_origin_only) {
				set_last_error("media redirect changed origin");
				return false;
			}
			hop_headers = NULL;
		}
		snprintf(current, sizeof(current), "%s", next);
	}
	return false;
}

bool http_stream_open(http_stream_t *st, const char *url, int timeout_secs) {
	return http_stream_open_ex(st, url, NULL, timeout_secs);
}

// Reads exactly `len` raw bytes (lead buffer first, then the socket).
// Returns false if the stream ended or errored partway. Every socket read
// runs in the op's wake window when one is attached (§8.5 line 1157).
static bool read_raw(http_stream_t *st, char *buf, int len, http_op_t *op) {
	int got = 0;
	while (got < len) {
		if (st->lead_pos < st->lead_len) {
			int take = st->lead_len - st->lead_pos;
			if (take > len - got) {
				take = len - got;
			}
			memcpy(buf + got, st->lead + st->lead_pos, (size_t)take);
			st->lead_pos += take;
			got += take;
			continue;
		}

		conn_t c = stream_conn(st);
		int n = conn_read_op(&c, buf + got, (size_t)(len - got), op);
		if (n <= 0) {
			return false;
		}
		got += n;
	}
	return true;
}

// One ICY metadata block: a length byte (in sixteens) then that many bytes of
// "StreamTitle='...';StreamUrl='...';", padded with NULs. A length of zero --
// which is the usual case, most blocks say nothing new -- means nothing
// follows.
static bool consume_metadata(http_stream_t *st, http_op_t *op) {
	char length_byte;
	if (!read_raw(st, &length_byte, 1, op)) {
		return false;
	}

	int len = (unsigned char)length_byte * 16;
	if (len == 0) {
		return true;
	}

	char block[16 * 255 + 1];
	if (!read_raw(st, block, len, op)) {
		return false;
	}
	block[len] = '\0';

	const char *title = strstr(block, "StreamTitle=");
	if (title) {
		title += 12;
		char quote = *title;
		if (quote == '\'' || quote == '"') {
			title++;

			// ICY has no escaping, so the end of the value has to be guessed.
			// The convention every player follows is that a field ends at
			// quote-then-semicolon: taking the first bare quote cuts
			// "Rock 'n' Roll" in half, and taking the last one swallows the
			// StreamUrl field that follows.
			const char *end = title;
			for (;;) {
				const char *q = strchr(end, quote);
				if (!q) {
					end = title + strlen(title);
					break;
				}
				if (q[1] == ';' || q[1] == '\0') {
					end = q;
					break;
				}
				end = q + 1;
			}

			size_t n = (size_t)(end - title);
			if (n >= sizeof(st->stream_title)) {
				n = sizeof(st->stream_title) - 1;
			}
			if (strncmp(st->stream_title, title, n) != 0 || st->stream_title[n] != '\0') {
				memcpy(st->stream_title, title, n);
				st->stream_title[n] = '\0';
				st->title_changed = true;
			}
		}
	}
	return true;
}

// The read engine behind http_stream_read() and its cancellable form. With an
// op, every blocking socket read runs in the publish window and never starts
// once the op is cancelled; a blocked read is woken by http_op_cancel()'s
// shutdown and simply comes back as a read error, which the OWNER classifies
// (the wake left http_op_woken_current() true only for this generation).
static int stream_read_impl(http_stream_t *st, void *buf, int len, http_op_t *op) {
	if (!st || st->fd < 0 || len <= 0) {
		return -1;
	}

	// Without ICY metadata every byte on the socket is audio.
	if (st->icy_metaint <= 0) {
		if (st->lead_pos < st->lead_len) {
			int take = st->lead_len - st->lead_pos;
			if (take > len) {
				take = len;
			}
			memcpy(buf, st->lead + st->lead_pos, (size_t)take);
			st->lead_pos += take;
			return take;
		}
		conn_t c = stream_conn(st);
		int n = conn_read_op(&c, buf, (size_t)len, op);
		return n < 0 ? -1 : n;
	}

	// With it, hand back at most what is left before the next metadata block.
	if (st->meta_countdown == 0) {
		if (!consume_metadata(st, op)) {
			return 0;
		}
		st->meta_countdown = st->icy_metaint;
	}

	int want = len < st->meta_countdown ? len : st->meta_countdown;

	int got = 0;
	if (st->lead_pos < st->lead_len) {
		got = st->lead_len - st->lead_pos;
		if (got > want) {
			got = want;
		}
		memcpy(buf, st->lead + st->lead_pos, (size_t)got);
		st->lead_pos += got;
	} else {
		conn_t c = stream_conn(st);
		int n = conn_read_op(&c, buf, (size_t)want, op);
		if (n <= 0) {
			return n == 0 ? 0 : -1;
		}
		got = n;
	}

	st->meta_countdown -= got;
	return got;
}

int http_stream_read(http_stream_t *st, void *buf, int len) {
	return stream_read_impl(st, buf, len, NULL);
}

int http_stream_read_op(http_stream_t *st, void *buf, int len, http_op_t *op) {
	if (op) {
		http_op_begin(op); // this read's result generation
	}
	return stream_read_impl(st, buf, len, op);
}

void http_stream_wake(http_stream_t *st) {
	if (st && st->fd >= 0) {
		shutdown(st->fd, SHUT_RDWR);
	}
}

void http_stream_close(http_stream_t *st) {
	if (!st) {
		return;
	}
	// The TLS session first: it wants to write a close-notify, and it can only
	// do that while the socket is still open.
	if (st->tls) {
		tls_free((tls_conn_t *)st->tls);
		st->tls = NULL;
	}
	if (st->fd >= 0) {
		close(st->fd);
		st->fd = -1;
	}
}
