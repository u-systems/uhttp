/*
 * uhttp.h - public C API for µHTTP.
 *
 * The request struct is the exact 128-byte, cache-line-aligned struct the
 * assembly parser fills in. All pointers are valid only for the duration of
 * the handler chain; copy anything you need to keep.
 */
#ifndef UHTTP_H
#define UHTTP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UHTTP_ABI_VERSION        3u
#define UHTTP_DEFAULT_PORT       80u
#define UHTTP_DEFAULT_WORKERS    4u
#define UHTTP_MAX_WORKERS        64u
#define UHTTP_MAX_CONN           64u
#define UHTTP_MAX_HEADER_SIZE    1024u
#define UHTTP_MAX_BODY_SIZE      1024u
#define UHTTP_MAX_REQUEST_SIZE   (UHTTP_MAX_HEADER_SIZE + UHTTP_MAX_BODY_SIZE)
#define UHTTP_MAX_HEADERS        16u
#define UHTTP_RESPONSE_BUF_SIZE  2048u
#define UHTTP_SCRATCH_SIZE       64u
#define UHTTP_GOVERNOR_EVERY_REQUEST 1u
#define UHTTP_GOVERNOR_EVERY_FAST    64u
#define UHTTP_GOVERNOR_EVERY_BALANCED 256u
#define UHTTP_GOVERNOR_EVERY_ECONOMY 1024u

/* Request method bits (flags & UHTTP_METHOD_MASK). */
#define UHTTP_METHOD_GET         (1ULL << 0)
#define UHTTP_METHOD_POST        (1ULL << 1)
#define UHTTP_METHOD_PUT         (1ULL << 2)
#define UHTTP_METHOD_DELETE      (1ULL << 3)
#define UHTTP_METHOD_HEAD        (1ULL << 4)
#define UHTTP_METHOD_OPTIONS     (1ULL << 5)
#define UHTTP_METHOD_PATCH       (1ULL << 6)
#define UHTTP_METHOD_CONNECT     (1ULL << 7)
#define UHTTP_METHOD_MASK        0xFFULL

/* Protocol version bits. */
#define UHTTP_VER_10             (1ULL << 8)
#define UHTTP_VER_11             (1ULL << 9)
#define UHTTP_VER_20             (1ULL << 10)
#define UHTTP_VER_30             (1ULL << 11)
#define UHTTP_VER_MASK           (0xFULL << 8)

/* Header presence bits. */
#define UHTTP_HAS_HOST           (1ULL << 12)
#define UHTTP_HAS_AUTH           (1ULL << 13)
#define UHTTP_HAS_COOKIE         (1ULL << 14)
#define UHTTP_HAS_UA             (1ULL << 15)
#define UHTTP_HAS_REFERER        (1ULL << 16)
#define UHTTP_HAS_CT             (1ULL << 17)
#define UHTTP_HAS_ACCEPT         (1ULL << 18)
#define UHTTP_HAS_ORIGIN         (1ULL << 19)

/* Connection and transport state. */
#define UHTTP_KEEPALIVE          (1ULL << 20)
#define UHTTP_CLOSE              (1ULL << 21)
#define UHTTP_CHUNKED            (1ULL << 22)
#define UHTTP_UPGRADE            (1ULL << 23)
#define UHTTP_GZIP_ACCEPTED      (1ULL << 24)
#define UHTTP_TLS                (1ULL << 25)

/* Body and Content-Type classification. */
#define UHTTP_HAS_BODY           (1ULL << 28)
#define UHTTP_CT_JSON            (1ULL << 29)
#define UHTTP_CT_URLENCODED      (1ULL << 30)
#define UHTTP_CT_MULTIPART       (1ULL << 31)
#define UHTTP_CT_OCTET           (1ULL << 32)
#define UHTTP_CT_TEXT            (1ULL << 33)

/* Protocol / security violations. Reject with 4xx before routing. */
#define UHTTP_ERR_NO_HOST        (1ULL << 34)
#define UHTTP_ERR_UNSUPPORTED_TE (1ULL << 35)
#define UHTTP_ERR_BAD_URI        (1ULL << 36)
#define UHTTP_ERR_BODY_LARGE     (1ULL << 37)
#define UHTTP_ERR_BAD_VERSION    (1ULL << 38)
#define UHTTP_ERR_SMUGGLING      (1ULL << 39)
#define UHTTP_ERR_HDR_LIMIT      (1ULL << 40)
#define UHTTP_ERR_MULTI_HOST     (1ULL << 41)
#define UHTTP_ERR_INVALID_CHR    (1ULL << 42)
#define UHTTP_ERR_BAD_LENGTH     (1ULL << 43)
#define UHTTP_ERR_MASK           (0x3FFULL << 34)

/* Flow control, caching, compression and routing hints. */
#define UHTTP_EXPECT_100         (1ULL << 44)
#define UHTTP_TRAILERS           (1ULL << 45)
#define UHTTP_HAS_QUERY          (1ULL << 46)
#define UHTTP_HAS_IF_MODIFIED    (1ULL << 47)
#define UHTTP_HAS_IF_NONE_MATCH  (1ULL << 48)
#define UHTTP_HAS_RANGE          (1ULL << 49)
#define UHTTP_CACHE_NO_STORE     (1ULL << 50)
#define UHTTP_BR_ACCEPTED        (1ULL << 51)
#define UHTTP_ZSTD_ACCEPTED      (1ULL << 52)
#define UHTTP_ACCEPT_JSON        (1ULL << 53)
#define UHTTP_ACCEPT_HTML        (1ULL << 54)
#define UHTTP_PATH_IS_ROOT       (1ULL << 55)
#define UHTTP_PATH_IS_STATIC     (1ULL << 56)
#define UHTTP_PATH_IS_API        (1ULL << 57)
#define UHTTP_WS_HANDSHAKE       (1ULL << 58)
#define UHTTP_AUTH_VALID         (1ULL << 59)
#define UHTTP_ROLE_ADMIN         (1ULL << 60)
#define UHTTP_RATE_LIMITED       (1ULL << 61)
#define UHTTP_RESP_STREAMING     (1ULL << 62)
#define UHTTP_INTERNAL_ERR       (1ULL << 63)

/* Exact layout filled by http_parse_request / http_read_request. */
typedef struct uhttp_request {
    uint64_t flags;
    uint16_t uri_off;
    uint16_t uri_len;
    uint16_t query_off;
    uint16_t query_len;
    uint16_t host_off;
    uint16_t host_len;
    uint16_t auth_off;
    uint16_t auth_len;
    uint16_t cookie_off;
    uint16_t cookie_len;
    uint16_t ua_off;
    uint16_t ua_len;
    uint16_t content_type_off;
    uint16_t content_type_len;
    uint16_t referer_off;
    uint16_t referer_len;
    uint32_t body_len;
    uint16_t body_off;
    uint8_t route_id;
    uint8_t status_enum;
    const char *wire;        /* raw request buffer for the offsets below */
    int32_t client_fd;
    uint16_t headers_off;    /* offset of first header line in wire */
    uint16_t client_port;
    uint8_t scratch[UHTTP_SCRATCH_SIZE]; /* handler scratch, zeroed per parse */
} uhttp_request;

typedef uhttp_request http_request;

/* Status codes understood by uhttp_reply(). */
enum uhttp_status {
    UHTTP_200_OK = 200,
    UHTTP_201_CREATED = 201,
    UHTTP_204_NO_CONTENT = 204,
    UHTTP_206_PARTIAL_CONTENT = 206,
    UHTTP_301_MOVED_PERMANENTLY = 301,
    UHTTP_302_FOUND = 302,
    UHTTP_304_NOT_MODIFIED = 304,
    UHTTP_400_BAD_REQUEST = 400,
    UHTTP_401_UNAUTHORIZED = 401,
    UHTTP_403_FORBIDDEN = 403,
    UHTTP_404_NOT_FOUND = 404,
    UHTTP_405_METHOD_NOT_ALLOWED = 405,
    UHTTP_413_PAYLOAD_TOO_LARGE = 413,
    UHTTP_415_UNSUPPORTED_MEDIA_TYPE = 415,
    UHTTP_416_RANGE_NOT_SATISFIABLE = 416,
    UHTTP_429_TOO_MANY_REQUESTS = 429,
    UHTTP_431_REQUEST_HEADER_FIELDS_TOO_LARGE = 431,
    UHTTP_500_INTERNAL_SERVER_ERROR = 500,
    UHTTP_501_NOT_IMPLEMENTED = 501,
    UHTTP_502_BAD_GATEWAY = 502,
    UHTTP_503_SERVICE_UNAVAILABLE = 503,
    UHTTP_504_GATEWAY_TIMEOUT = 504,
};

#define UHTTP_RESPONSE_READY    (1u << 0)
#define UHTTP_RESPONSE_FLUSHED  (1u << 1)

/*
 * Staged response owned by the dispatcher for one request. Handlers normally
 * fill it through uhttp_reply() and the uhttp_reply_*() helpers. They may
 * inspect or rewrite data[0..len) directly; the engine sends len bytes.
 */
typedef struct uhttp_response {
    char *data;
    size_t len;
    size_t cap;
    uint32_t status;
    uint32_t flags;
} uhttp_response;

typedef enum uhttp_action {
    UHTTP_CONTINUE = 0,
    UHTTP_HANDLED = 1
} uhttp_action;

/*
 * A handler is one unbreakable step in a per-request chain. Returning
 * UHTTP_CONTINUE passes the request and staged response to the next matching
 * handler. UHTTP_HANDLED ends the chain. Request metadata and wire bytes are
 * read-only; use uhttp_scratch(req) for the 64-byte scratchpad shared by all
 * handlers for this request (zeroed before the chain runs).
 */
typedef uhttp_action (*uhttp_handler)(const uhttp_request *req,
                                      uhttp_response *res);

/*
 * Readiness predicate for a deferred continuation. It runs on the worker that
 * owns the request, must not block, and should only observe state. Return
 * non-zero when the continuation is ready to run.
 */
typedef int (*uhttp_ready)(const uhttp_request *req);

/*
 * Register a continuation for the current request and return UHTTP_CONTINUE.
 * The dispatcher checks `ready` immediately; if it is false the connection is
 * parked without a stack switch and `next` runs later when `ready` turns true.
 * Request state is kept in uhttp_scratch(req). Returns UHTTP_CONTINUE.
 */
uhttp_action uhttp_async(uhttp_handler next, uhttp_ready ready);

typedef struct uhttp_route {
    const char *path;       /* NULL or "" matches every request; else prefix */
    uhttp_handler handler;
} uhttp_route;

typedef struct uhttp_stats {
    uint64_t requests;          /* requests dispatched by this worker */
    uint64_t errors;            /* malformed requests rejected by this worker */
    uint64_t bytes_in;          /* bytes received from clients */
    uint64_t bytes_out;         /* response bytes sent (completed sends) */
    uint64_t active_connections;
    uint64_t worker_id;
    uint64_t worker_count;
    uint64_t reserved;
} uhttp_stats;

/* Per-worker governor callback, called after every N dispatched requests. */
typedef void (*uhttp_governor)(const uhttp_stats *stats);

typedef enum uhttp_target {
    UHTTP_TARGET_CURRENT = 0,
    UHTTP_TARGET_ALL = 1
} uhttp_target;

typedef enum uhttp_control_mode {
    UHTTP_CONTROL_GRACEFUL = 0,
    UHTTP_CONTROL_IMMEDIATE = 1
} uhttp_control_mode;

/*
 * Runtime server configuration. Zero-initialize or use UHTTP_CONFIG_INIT.
 * `routes` must remain valid while the server is running; a NULL route path
 * runs for every request and is the pre-handler slot. When routes are supplied
 * and none stages a response, the engine sends 404. With no routes the built-in
 * demo file server remains the fallback.
 */
typedef struct uhttp_config {
    uint32_t abi_version;      /* UHTTP_ABI_VERSION; 0 also accepted */
    uint16_t port;             /* 0 -> compile-time default (80) */
    uint16_t workers;          /* 0 -> UHTTP_DEFAULT_WORKERS */
    uint32_t bind_addr;        /* host-order IPv4; 0 -> 0.0.0.0 */
    uint32_t governor_every;   /* 0 -> default; 1 -> every request */
    uint32_t flags;            /* must be 0 */
    uint32_t reserved;         /* must be 0 */
    const uhttp_route *routes;
    size_t route_count;
    uhttp_governor governor;   /* optional per-worker governor */
} uhttp_config;

#define UHTTP_IPV4(a, b, c, d)                                              \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) |                        \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

/* Default config (port 80, 4 workers, 0.0.0.0, built-in file handler). */
#define UHTTP_CONFIG_INIT                                                    \
    {                                                                        \
        UHTTP_ABI_VERSION, 0, 0, 0, 0, 0, 0, NULL, 0, NULL                   \
    }

/*
 * Run the server. Forks workers and returns 0 after a stop request drains and
 * exits. Returns -1 if the config is invalid (NULL, unsupported ABI, invalid
 * reserved fields, bad route table, or workers > UHTTP_MAX_WORKERS).
 */
int uhttp_serve(const uhttp_config *config);

/* Convenience request accessors (pointers borrow `wire`). */
static inline uint64_t uhttp_method(const uhttp_request *req)
{
    return req->flags & UHTTP_METHOD_MASK;
}
static inline int uhttp_has_error(const uhttp_request *req)
{
    return req != NULL && (req->flags & UHTTP_ERR_MASK) != 0;
}

/*
 * Request validity. UHTTP_REQ_VALID is the single-load fast path; when it is
 * false, uhttp_req_error() tells you which violation the parser recorded.
 * uhttp_req_error_status() maps that code to the HTTP status to reply with.
 */
typedef enum uhttp_request_error {
    UHTTP_REQ_OK = 0,
    UHTTP_REQ_ERR_NO_HOST,
    UHTTP_REQ_ERR_UNSUPPORTED_TE,
    UHTTP_REQ_ERR_BAD_URI,
    UHTTP_REQ_ERR_BODY_LARGE,
    UHTTP_REQ_ERR_BAD_VERSION,
    UHTTP_REQ_ERR_SMUGGLING,
    UHTTP_REQ_ERR_HDR_LIMIT,
    UHTTP_REQ_ERR_MULTI_HOST,
    UHTTP_REQ_ERR_INVALID_CHR,
    UHTTP_REQ_ERR_BAD_LENGTH,
    UHTTP_REQ_ERR_INTERNAL
} uhttp_request_error;

#define UHTTP_REQ_INVALID_MASK (UHTTP_ERR_MASK | UHTTP_INTERNAL_ERR)

#define UHTTP_REQ_VALID(req)                                                \
    ((req) != NULL && (((req)->flags & UHTTP_REQ_INVALID_MASK) == 0))

static inline uhttp_request_error uhttp_req_error(const uhttp_request *req)
{
    if (!req)
        return UHTTP_REQ_ERR_INTERNAL;
    uint64_t f = req->flags & UHTTP_REQ_INVALID_MASK;
    if (!f)
        return UHTTP_REQ_OK;
    if (f & UHTTP_ERR_NO_HOST)
        return UHTTP_REQ_ERR_NO_HOST;
    if (f & UHTTP_ERR_UNSUPPORTED_TE)
        return UHTTP_REQ_ERR_UNSUPPORTED_TE;
    if (f & UHTTP_ERR_BAD_URI)
        return UHTTP_REQ_ERR_BAD_URI;
    if (f & UHTTP_ERR_BODY_LARGE)
        return UHTTP_REQ_ERR_BODY_LARGE;
    if (f & UHTTP_ERR_BAD_VERSION)
        return UHTTP_REQ_ERR_BAD_VERSION;
    if (f & UHTTP_ERR_SMUGGLING)
        return UHTTP_REQ_ERR_SMUGGLING;
    if (f & UHTTP_ERR_HDR_LIMIT)
        return UHTTP_REQ_ERR_HDR_LIMIT;
    if (f & UHTTP_ERR_MULTI_HOST)
        return UHTTP_REQ_ERR_MULTI_HOST;
    if (f & UHTTP_ERR_INVALID_CHR)
        return UHTTP_REQ_ERR_INVALID_CHR;
    if (f & UHTTP_ERR_BAD_LENGTH)
        return UHTTP_REQ_ERR_BAD_LENGTH;
    return UHTTP_REQ_ERR_INTERNAL;
}

static inline int uhttp_req_error_status(uhttp_request_error error)
{
    switch (error) {
    case UHTTP_REQ_ERR_BODY_LARGE:
        return UHTTP_413_PAYLOAD_TOO_LARGE;
    case UHTTP_REQ_ERR_HDR_LIMIT:
        return UHTTP_431_REQUEST_HEADER_FIELDS_TOO_LARGE;
    default:
        return UHTTP_400_BAD_REQUEST;
    }
}
static inline const char *uhttp_uri(const uhttp_request *req, size_t *len)
{
    if (len) *len = req->uri_len;
    return req->wire + req->uri_off;
}
static inline const char *uhttp_query(const uhttp_request *req, size_t *len)
{
    if (len) *len = req->query_len;
    return req->wire + req->query_off;
}
static inline const char *uhttp_host(const uhttp_request *req, size_t *len)
{
    if (len) *len = req->host_len;
    return req->wire + req->host_off;
}
static inline const char *uhttp_body(const uhttp_request *req, size_t *len)
{
    if (len) *len = req->body_len;
    return req->wire + req->body_off;
}
static inline const char *uhttp_content_type(const uhttp_request *req,
                                             size_t *len)
{
    if (len) *len = req->content_type_len;
    return req->wire + req->content_type_off;
}

/*
 * Exact URI match: true only when the request target is exactly `path`.
 */
static inline int uhttp_uri_eq(const uhttp_request *req, const char *path)
{
    if (!req || !path) return 0;
    size_t want = 0;
    while (path[want]) want++;
    if (req->uri_len != want) return 0;
    const char *uri = req->wire + req->uri_off;
    for (size_t i = 0; i < want; i++)
        if (uri[i] != path[i]) return 0;
    return 1;
}

/*
 * Segment-boundary URI prefix match: true for `/admin` and `/admin/x`, false
 * for `/administrator`. An empty prefix matches every URI that starts with `/`.
 */
static inline int uhttp_uri_under(const uhttp_request *req, const char *prefix)
{
    if (!req || !prefix) return 0;
    size_t want = 0;
    while (prefix[want]) want++;
    if (req->uri_len < want) return 0;
    const char *uri = req->wire + req->uri_off;
    for (size_t i = 0; i < want; i++)
        if (uri[i] != prefix[i]) return 0;
    return req->uri_len == want || uri[want] == '/';
}

/*
 * Mutable 64-byte per-request scratchpad. The request itself is read-only to
 * handlers; the scratchpad is the supported exception and is zeroed before
 * each request chain.
 */
static inline uint8_t *uhttp_scratch(const uhttp_request *req)
{
    return req ? (uint8_t *)(uintptr_t)req->scratch : NULL;
}

/* Same scratchpad as a mutable char buffer, for snprintf-style handlers. */
static inline char *uhttp_scratch_str(const uhttp_request *req)
{
    return (char *)uhttp_scratch(req);
}

static inline char uhttp_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

/*
 * Find a request header value by case-insensitive field name. Returns a
 * pointer into req->wire with surrounding SP/HTAB trimmed, or NULL if the
 * header is absent or ambiguous. If the same field name occurs more than once
 * *len is set to UHTTP_HEADER_DUPLICATE and NULL is returned, so a handler can
 * reject the request instead of silently picking one of several values.
 */
#define UHTTP_HEADER_DUPLICATE ((size_t)-1)

static inline const char *uhttp_header(const uhttp_request *req,
                                       const char *name, size_t *len)
{
    if (len) *len = 0;
    if (!req || !req->wire || !name || !name[0]) return NULL;
    const char *wire = req->wire;
    size_t name_len = 0;
    while (name[name_len]) name_len++;
    size_t end = req->body_off;
    size_t pos = req->headers_off;
    if (end < 4 || pos < 2 || pos + 1 >= end) return NULL;

    const char *found = NULL;
    size_t found_len = 0;
    while (pos + 1 < end) {
        if (wire[pos] == '\r' && wire[pos + 1] == '\n') break;
        size_t line_end = pos;
        while (line_end + 1 < end &&
               !(wire[line_end] == '\r' && wire[line_end + 1] == '\n'))
            line_end++;
        if (line_end + 1 >= end) return NULL;

        size_t colon = pos;
        while (colon < line_end && wire[colon] != ':') colon++;
        if (colon < line_end && colon - pos == name_len) {
            int match = 1;
            for (size_t i = 0; i < name_len; i++) {
                if (uhttp_ascii_lower(wire[pos + i]) !=
                    uhttp_ascii_lower(name[i])) {
                    match = 0;
                    break;
                }
            }
            if (match) {
                size_t value = colon + 1;
                while (value < line_end &&
                       (wire[value] == ' ' || wire[value] == '\t'))
                    value++;
                size_t value_end = line_end;
                while (value_end > value &&
                       (wire[value_end - 1] == ' ' ||
                        wire[value_end - 1] == '\t'))
                    value_end--;
                if (found) {
                    if (len) *len = UHTTP_HEADER_DUPLICATE;
                    return NULL;
                }
                found = wire + value;
                found_len = value_end - value;
            }
        }
        pos = line_end + 2;
    }
    if (found) {
        if (len) *len = found_len;
        return found;
    }
    return NULL;
}

/* True when uhttp_header() found no such field. */
static inline int uhttp_header_absent(const char *value, size_t len)
{
    return value == NULL && len == 0;
}

/* True when uhttp_header() saw the same field name more than once. */
static inline int uhttp_header_ambiguous(const char *value, size_t len)
{
    return value == NULL && len == UHTTP_HEADER_DUPLICATE;
}

/*
 * Compare a header value returned by uhttp_header() with a literal. The macro
 * supplies the literal length, so this is one comparison with no strlen.
 */
static inline int uhttp_header_eq_literal(const char *value, size_t len,
                                          const char *literal,
                                          size_t literal_len)
{
    if (!value || len != literal_len) return 0;
    for (size_t i = 0; i < literal_len; i++)
        if ((unsigned char)value[i] != (unsigned char)literal[i]) return 0;
    return 1;
}

#define UHTTP_HEADER_EQ(value, len, literal)                              \
    uhttp_header_eq_literal((value), (len), (literal), sizeof(literal) - 1)

static inline int uhttp_header_token_char(unsigned char c)
{
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z'))
        return 1;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return 1;
    default:
        return 0;
    }
}

static inline int uhttp_header_name_eq(const char *name, size_t len,
                                       const char *lower)
{
    size_t i = 0;
    while (lower[i]) {
        if (i >= len || uhttp_ascii_lower(name[i]) != lower[i]) return 0;
        i++;
    }
    return i == len;
}

static inline int uhttp_reserved_response_header(const char *name, size_t len)
{
    return uhttp_header_name_eq(name, len, "server") ||
           uhttp_header_name_eq(name, len, "connection") ||
           uhttp_header_name_eq(name, len, "content-type") ||
           uhttp_header_name_eq(name, len, "content-length") ||
           uhttp_header_name_eq(name, len, "transfer-encoding");
}

#define UHTTP_MAX_EXTRA_HEADERS 512u

typedef struct uhttp_response_header {
    const char *name;
    const char *value;
} uhttp_response_header;

static inline void uhttp_response_reset(uhttp_response *res)
{
    if (!res) return;
    res->len = 0;
    res->status = 0;
    res->flags = 0;
}

static inline int uhttp_response_put(char *dst, size_t cap, size_t *used,
                                     const void *src, size_t len)
{
    if (len && !src) return -1;
    if (*used > cap || len > cap - *used) return -1;
    const char *p = (const char *)src;
    for (size_t i = 0; i < len; i++) dst[*used + i] = p[i];
    *used += len;
    return 0;
}

static inline size_t uhttp_u32_chars(char *dst, uint32_t value)
{
    char tmp[16];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (size_t i = 0; i < n; i++) dst[i] = tmp[n - 1 - i];
    return n;
}

static inline const char *uhttp_status_reason(int status)
{
    switch (status) {
    case UHTTP_200_OK: return "OK";
    case UHTTP_201_CREATED: return "Created";
    case UHTTP_204_NO_CONTENT: return "No Content";
    case UHTTP_206_PARTIAL_CONTENT: return "Partial Content";
    case UHTTP_301_MOVED_PERMANENTLY: return "Moved Permanently";
    case UHTTP_302_FOUND: return "Found";
    case UHTTP_304_NOT_MODIFIED: return "Not Modified";
    case UHTTP_400_BAD_REQUEST: return "Bad Request";
    case UHTTP_401_UNAUTHORIZED: return "Unauthorized";
    case UHTTP_403_FORBIDDEN: return "Forbidden";
    case UHTTP_404_NOT_FOUND: return "Not Found";
    case UHTTP_405_METHOD_NOT_ALLOWED: return "Method Not Allowed";
    case UHTTP_413_PAYLOAD_TOO_LARGE: return "Payload Too Large";
    case UHTTP_415_UNSUPPORTED_MEDIA_TYPE: return "Unsupported Media Type";
    case UHTTP_416_RANGE_NOT_SATISFIABLE: return "Range Not Satisfiable";
    case UHTTP_429_TOO_MANY_REQUESTS: return "Too Many Requests";
    case UHTTP_431_REQUEST_HEADER_FIELDS_TOO_LARGE:
        return "Request Header Fields Too Large";
    case UHTTP_500_INTERNAL_SERVER_ERROR: return "Internal Server Error";
    case UHTTP_501_NOT_IMPLEMENTED: return "Not Implemented";
    case UHTTP_502_BAD_GATEWAY: return "Bad Gateway";
    case UHTTP_503_SERVICE_UNAVAILABLE: return "Service Unavailable";
    case UHTTP_504_GATEWAY_TIMEOUT: return "Gateway Timeout";
    default: return NULL;
    }
}

int64_t http_send_response(int client_fd, const void *headers,
                           size_t header_len, const void *body,
                           size_t body_len);

/*
 * Stage a complete HTTP/1.1 response in res->data. The response is sent after
 * the handler chain returns, asynchronously by default. Calling uhttp_flush()
 * sends the staged bytes synchronously instead. HEAD gets headers only, with
 * the real Content-Length. Returns 0 on success, -1 on invalid input or when
 * the staged response does not fit in res->cap.
 */
static inline int uhttp_reply_extra(
    const uhttp_request *req, uhttp_response *res, int status,
    const char *content_type, const char *extra_headers,
    const void *body, size_t body_len)
{
    if (!req || !res || !res->data || res->cap == 0) return -1;
    uhttp_response_reset(res);
    if (body_len && !body) return -1;
    if (status < 0 || status > 65535) return -1;
    const char *reason = uhttp_status_reason(status);
    if (!reason) return -1;

    if (!content_type) content_type = "text/plain; charset=utf-8";
    size_t ct_len = 0;
    while (content_type[ct_len]) {
        unsigned char c = (unsigned char)content_type[ct_len];
        if (ct_len >= 255 || c < 0x20 || c == 0x7f) return -1;
        ct_len++;
    }

    size_t extra_len = 0;
    if (extra_headers && extra_headers[0]) {
        size_t off = 0;
        while (extra_headers[off]) {
            size_t line = off;
            while (extra_headers[off] && extra_headers[off] != ':') {
                unsigned char c = (unsigned char)extra_headers[off];
                if (c < 0x21 || c > 0x7e) return -1;
                off++;
                if (off > UHTTP_MAX_EXTRA_HEADERS) return -1;
            }
            if (off == line || extra_headers[off] != ':') return -1;
            if (uhttp_reserved_response_header(extra_headers + line,
                                               off - line))
                return -1;
            off++;
            if (off > UHTTP_MAX_EXTRA_HEADERS) return -1;
            for (;;) {
                unsigned char c = (unsigned char)extra_headers[off];
                if (c == 0) return -1;
                if (c == '\r') {
                    if (extra_headers[off + 1] != '\n') return -1;
                    off += 2;
                    if (off > UHTTP_MAX_EXTRA_HEADERS) return -1;
                    break;
                }
                if (c == '\n' || c == 0x7f || (c < 0x20 && c != '\t'))
                    return -1;
                off++;
                if (off > UHTTP_MAX_EXTRA_HEADERS) return -1;
            }
        }
        extra_len = off;
    }

    char *out = res->data;
    size_t cap = res->cap;
    size_t used = 0;
    char num[16];
    size_t n = uhttp_u32_chars(num, (uint32_t)status);
    size_t reason_len = 0;
    while (reason[reason_len]) reason_len++;
    const char *keep = ((req->flags & UHTTP_CLOSE) == 0 &&
                        (req->flags & UHTTP_KEEPALIVE) != 0)
                           ? "Connection: keep-alive\r\n"
                           : "Connection: close\r\n";
    size_t keep_len = 0;
    while (keep[keep_len]) keep_len++;

    if (uhttp_response_put(out, cap, &used, "HTTP/1.1 ", 9)) goto fail;
    if (uhttp_response_put(out, cap, &used, num, n)) goto fail;
    if (uhttp_response_put(out, cap, &used, " ", 1)) goto fail;
    if (uhttp_response_put(out, cap, &used, reason, reason_len)) goto fail;
    if (uhttp_response_put(out, cap, &used, "\r\nServer: uhttp\r\n",
                           sizeof "\r\nServer: uhttp\r\n" - 1))
        goto fail;
    if (uhttp_response_put(out, cap, &used, keep, keep_len)) goto fail;
    if (uhttp_response_put(out, cap, &used, "Content-Type: ", 14)) goto fail;
    if (uhttp_response_put(out, cap, &used, content_type, ct_len)) goto fail;
    if (uhttp_response_put(out, cap, &used, "\r\n", 2)) goto fail;
    if (extra_len &&
        uhttp_response_put(out, cap, &used, extra_headers, extra_len))
        goto fail;
    if (uhttp_response_put(out, cap, &used, "Content-Length: ", 16))
        goto fail;
    n = uhttp_u32_chars(num, (uint32_t)body_len);
    if (uhttp_response_put(out, cap, &used, num, n)) goto fail;
    if (uhttp_response_put(out, cap, &used, "\r\n\r\n", 4)) goto fail;
    if ((req->flags & UHTTP_METHOD_HEAD) == 0 && body_len &&
        uhttp_response_put(out, cap, &used, body, body_len))
        goto fail;

    res->len = used;
    res->status = (uint32_t)status;
    res->flags = UHTTP_RESPONSE_READY;
    return 0;

fail:
    uhttp_response_reset(res);
    return -1;
}

static inline int uhttp_reply(const uhttp_request *req, uhttp_response *res,
                              int status, const char *content_type,
                              const void *body, size_t body_len)
{
    return uhttp_reply_extra(req, res, status, content_type, NULL, body,
                             body_len);
}

/*
 * Reply with a string literal (a real array, not a pointer) and let the
 * compiler supply the length. Use uhttp_reply() when the body length is only
 * known at run time.
 */
#define UHTTP_REPLY_LITERAL(req, res, status, content_type, literal) \
    uhttp_reply((req), (res), (status), (content_type), (literal),   \
                sizeof(literal) - 1)

static inline int uhttp_reply_headers(
    const uhttp_request *req, uhttp_response *res, int status,
    const char *content_type, const uhttp_response_header *headers,
    size_t header_count, const void *body, size_t body_len)
{
    char extra[UHTTP_MAX_EXTRA_HEADERS + 1];
    size_t used = 0;
    if (header_count && !headers) return -1;
    if (header_count > 64) return -1;

    for (size_t hi = 0; hi < header_count; hi++) {
        const char *name = headers[hi].name;
        const char *value = headers[hi].value;
        if (!name || !value) return -1;
        size_t name_len = 0;
        while (name[name_len]) {
            if (name_len >= 64 ||
                !uhttp_header_token_char((unsigned char)name[name_len]))
                return -1;
            name_len++;
        }
        if (name_len == 0 ||
            uhttp_reserved_response_header(name, name_len))
            return -1;
        size_t value_len = 0;
        while (value[value_len]) {
            unsigned char c = (unsigned char)value[value_len];
            if (c == '\r' || c == '\n' || c == 0x7f ||
                (c < 0x20 && c != '\t'))
                return -1;
            value_len++;
        }
        if (used + name_len + 4 + value_len > UHTTP_MAX_EXTRA_HEADERS)
            return -1;
        for (size_t i = 0; i < name_len; i++)
            extra[used++] = name[i];
        extra[used++] = ':';
        extra[used++] = ' ';
        for (size_t i = 0; i < value_len; i++)
            extra[used++] = value[i];
        extra[used++] = '\r';
        extra[used++] = '\n';
    }
    extra[used] = '\0';
    return uhttp_reply_extra(req, res, status, content_type,
                             used ? extra : NULL, body, body_len);
}

/*
 * Direct response path: synchronously send the staged bytes now instead of
 * leaving the response to the engine's asynchronous flush.
 */
static inline int uhttp_flush(const uhttp_request *req, uhttp_response *res)
{
    if (!req || !res || !res->data ||
        !(res->flags & UHTTP_RESPONSE_READY) || res->len == 0 ||
        res->len > res->cap)
        return -1;
    int64_t n = http_send_response(req->client_fd, res->data, res->len,
                                   NULL, 0);
    if (n != (int64_t)res->len) return -1;
    res->flags |= UHTTP_RESPONSE_FLUSHED;
    return 0;
}

/*
 * Lifecycle controls. These are immediate commands from a governor or
 * handler and apply only between unbreakable handler steps. UHTTP_TARGET_ALL
 * coordinates workers through the process-shared control block. Individual
 * worker stop is intentionally unsupported.
 */
int uhttp_pause(uhttp_target target, uhttp_control_mode mode);
int uhttp_resume(uhttp_target target);
int uhttp_stop(uhttp_control_mode mode);

/* Low-level entry points kept for existing assembly/C callers. */
typedef void (*http_handler)(const uhttp_request *req, char *wire,
                             int client_fd);
void http_start_server(http_handler handler);
void http_init(void);
uint64_t http_parse_request(uhttp_request *req, const char *wire, size_t len,
                            int client_fd);
uint64_t http_read_request(uhttp_request *req, char *wire, int client_fd);

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(uhttp_request) == 128, "uhttp_request ABI size");
_Static_assert(offsetof(uhttp_request, flags) == 0, "flags offset");
_Static_assert(offsetof(uhttp_request, body_len) == 40, "body_len offset");
_Static_assert(offsetof(uhttp_request, wire) == 48, "wire offset");
_Static_assert(offsetof(uhttp_request, client_fd) == 56, "client_fd offset");
_Static_assert(offsetof(uhttp_request, headers_off) == 60, "headers_off offset");
_Static_assert(offsetof(uhttp_request, client_port) == 62, "client_port offset");
_Static_assert(offsetof(uhttp_request, scratch) == 64, "scratch offset");
_Static_assert(sizeof(uhttp_response) == 32, "uhttp_response ABI size");
_Static_assert(offsetof(uhttp_response, data) == 0, "response data offset");
_Static_assert(offsetof(uhttp_response, len) == 8, "response len offset");
_Static_assert(offsetof(uhttp_response, cap) == 16, "response cap offset");
_Static_assert(offsetof(uhttp_response, status) == 24, "response status offset");
_Static_assert(offsetof(uhttp_response, flags) == 28, "response flags offset");
_Static_assert(sizeof(uhttp_route) == 16, "uhttp_route ABI size");
_Static_assert(offsetof(uhttp_route, path) == 0, "route path offset");
_Static_assert(offsetof(uhttp_route, handler) == 8, "route handler offset");
_Static_assert(sizeof(uhttp_stats) == 64, "uhttp_stats ABI size");
_Static_assert(sizeof(uhttp_config) == 48, "uhttp_config ABI size");
_Static_assert(offsetof(uhttp_config, bind_addr) == 8, "bind_addr offset");
_Static_assert(offsetof(uhttp_config, governor_every) == 12,
               "governor_every offset");
_Static_assert(offsetof(uhttp_config, routes) == 24, "routes offset");
_Static_assert(offsetof(uhttp_config, route_count) == 32, "route_count offset");
_Static_assert(offsetof(uhttp_config, governor) == 40, "governor offset");
#endif

#ifdef __cplusplus
}
#endif

#endif /* UHTTP_H */
