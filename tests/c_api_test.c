#define _GNU_SOURCE

#include "uhttp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BUF_CAP 65536

static int g_pass;
static int g_fail;

static void check(bool cond, const char *fmt, ...)
{
    if (cond) {
        g_pass++;
        return;
    }
    g_fail++;
    va_list ap;
    va_start(ap, fmt);
    fputs("  FAIL: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void sleep_ms(long ms)
{
    struct timespec ts = {
        .tv_sec = ms / 1000,
        .tv_nsec = (ms % 1000) * 1000000L,
    };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

static int connect_to(int port, int timeout_ms)
{
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct timeval tv = {
        .tv_sec = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool wait_for_port(int port, int timeout_ms)
{
    long long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        int fd = connect_to(port, 200);
        if (fd >= 0) {
            close(fd);
            return true;
        }
        sleep_ms(50);
    }
    return false;
}

static bool send_all(int fd, const void *data, size_t len)
{
    const char *p = data;
    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static ssize_t read_all(int fd, char *buf, size_t cap)
{
    size_t len = 0;
    while (len + 1 < cap) {
        ssize_t n = recv(fd, buf + len, cap - len - 1, 0);
        if (n > 0) {
            len += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    buf[len] = '\0';
    return (ssize_t)len;
}

static ssize_t request_once(int port, const char *raw, char *buf, size_t cap)
{
    int fd = connect_to(port, 3000);
    if (fd < 0)
        return -1;
    ssize_t out = -1;
    if (send_all(fd, raw, strlen(raw)))
        out = read_all(fd, buf, cap);
    close(fd);
    return out;
}

static const char *body_of(const char *resp, ssize_t len, size_t *body_len)
{
    if (len <= 0)
        return NULL;
    const char *end = memmem(resp, (size_t)len, "\r\n\r\n", 4);
    if (!end)
        return NULL;
    if (body_len)
        *body_len = (size_t)((resp + len) - (end + 4));
    return end + 4;
}

static bool header_contains(const char *resp, ssize_t len, const char *needle)
{
    const char *end = memmem(resp, (size_t)len, "\r\n\r\n", 4);
    size_t head_len = end ? (size_t)(end - resp) : (size_t)len;
    size_t nlen = strlen(needle);
    if (nlen == 0 || head_len < nlen)
        return false;
    for (size_t i = 0; i + nlen <= head_len; i++) {
        if (strncasecmp(resp + i, needle, nlen) == 0)
            return true;
    }
    return false;
}

typedef struct {
    int fd;
    char buf[BUF_CAP];
    size_t len;
} reader_t;

static void reader_init(reader_t *r, int fd)
{
    r->fd = fd;
    r->len = 0;
}

static ssize_t reader_next(reader_t *r, char *out, size_t cap)
{
    for (;;) {
        char *head_end = memmem(r->buf, r->len, "\r\n\r\n", 4);
        if (head_end) {
            size_t head_len = (size_t)(head_end - r->buf);
            size_t length = 0;
            const char *p = r->buf;
            const char *hend = head_end;
            while (p < hend) {
                const char *eol = memmem(p, (size_t)(hend - p), "\r\n", 2);
                if (!eol)
                    eol = hend;
                if ((size_t)(eol - p) >= 15 &&
                    strncasecmp(p, "Content-Length:", 15) == 0) {
                    length = (size_t)strtoul(p + 15, NULL, 10);
                }
                p = eol + 2;
            }
            size_t total = head_len + 4 + length;
            if (r->len >= total) {
                size_t n = total < cap - 1 ? total : cap - 1;
                memcpy(out, r->buf, n);
                out[n] = '\0';
                memmove(r->buf, r->buf + total, r->len - total);
                r->len -= total;
                return (ssize_t)n;
            }
        }
        if (r->len + 1 >= sizeof(r->buf))
            return -1;
        ssize_t n = recv(r->fd, r->buf + r->len, sizeof(r->buf) - r->len - 1, 0);
        if (n > 0) {
            r->len += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return -1;
    }
}

static const char g_greeting[] = "c-api-ctx";

static uhttp_action on_request(const uhttp_request *req, uhttp_response *res)
{
    size_t path_len = 0;
    const char *path = uhttp_uri(req, &path_len);
    uint64_t method = uhttp_method(req);
    const char *greeting = g_greeting;

    if (!UHTTP_REQ_VALID(req)) {
        static const char bad[] = "bad\n";
        uhttp_reply(req, res, UHTTP_400_BAD_REQUEST, NULL, bad, sizeof bad - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 6 && memcmp(path, "/hello", 6) == 0) {
        if (method != UHTTP_METHOD_GET && method != UHTTP_METHOD_HEAD) {
            static const char na[] = "method\n";
            uhttp_reply(req, res, UHTTP_405_METHOD_NOT_ALLOWED, NULL, na,
                        sizeof na - 1);
            return UHTTP_HANDLED;
        }
        uhttp_reply(req, res, UHTTP_200_OK, "text/plain", greeting,
                    strlen(greeting));
        return UHTTP_HANDLED;
    }

    if (path_len == 5 && memcmp(path, "/json", 5) == 0) {
        static const char body[] = "{\"ok\":true}\n";
        uhttp_reply(req, res, UHTTP_200_OK, NULL, body, sizeof body - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 8 && memcmp(path, "/headers", 8) == 0) {
        size_t vlen = 0;
        const char *v = uhttp_header(req, "x-CuStOm", &vlen);
        if (!v) {
            static const char missing_hdr[] = "missing header\n";
            uhttp_reply(req, res, UHTTP_400_BAD_REQUEST, NULL, missing_hdr,
                        sizeof missing_hdr - 1);
            return UHTTP_HANDLED;
        }
        char body[160];
        const char prefix[] = "custom=";
        if (vlen > sizeof body - sizeof prefix) {
            static const char too_long[] = "header too long\n";
            uhttp_reply(req, res, UHTTP_400_BAD_REQUEST, NULL, too_long,
                        sizeof too_long - 1);
            return UHTTP_HANDLED;
        }
        memcpy(body, prefix, sizeof prefix - 1);
        memcpy(body + sizeof prefix - 1, v, vlen);
        size_t blen = sizeof prefix - 1 + vlen;
        body[blen++] = '\n';

        uhttp_response_header hdrs[] = {
            {"Cache-Control", "no-store"},
            {"X-Reply", "yes"},
            {"Set-Cookie", "a=b; Path=/"},
        };
        if (uhttp_reply_headers(req, res, UHTTP_200_OK, "text/plain", hdrs, 3,
                                body, blen) == 0)
            return UHTTP_HANDLED;
        static const char hdr_err[] = "header reply error\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, hdr_err,
                    sizeof hdr_err - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 20 &&
        memcmp(path, "/bad-response-header", 20) == 0) {
        uhttp_response_header hdrs[] = {{"Content-Length", "99"}};
        if (uhttp_reply_headers(req, res, UHTTP_200_OK, NULL, hdrs, 1,
                                "x", 1) == 0)
            return UHTTP_HANDLED;
        static const char rejected[] = "rejected\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, rejected,
                    sizeof rejected - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 19 &&
        memcmp(path, "/bad-response-value", 19) == 0) {
        uhttp_response_header hdrs[] = {{"X-Test", "a\r\nInjected: yes"}};
        if (uhttp_reply_headers(req, res, UHTTP_200_OK, NULL, hdrs, 1,
                                "x", 1) == 0)
            return UHTTP_HANDLED;
        static const char rejected[] = "rejected\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, rejected,
                    sizeof rejected - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 15 &&
        memcmp(path, "/bad-raw-header", 15) == 0) {
        if (uhttp_reply_extra(req, res, UHTTP_200_OK, NULL,
                              "X-Test: ok\r\n\r\nInjected: yes\r\n",
                              "x", 1) == 0)
            return UHTTP_HANDLED;
        static const char rejected[] = "rejected\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, rejected,
                    sizeof rejected - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 16 &&
        memcmp(path, "/bad-raw-framing", 16) == 0) {
        if (uhttp_reply_extra(req, res, UHTTP_200_OK, NULL,
                              "Content-Length: 99\r\n", "x", 1) == 0)
            return UHTTP_HANDLED;
        static const char rejected[] = "rejected\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, rejected,
                    sizeof rejected - 1);
        return UHTTP_HANDLED;
    }

    if (path_len == 6 && memcmp(path, "/query", 6) == 0) {
        size_t qlen = 0;
        const char *q = uhttp_query(req, &qlen);
        if (qlen == 3 && memcmp(q, "a=1", 3) == 0) {
            uhttp_reply(req, res, UHTTP_200_OK, "text/plain", q, qlen);
        } else {
            static const char badq[] = "bad query\n";
            uhttp_reply(req, res, UHTTP_400_BAD_REQUEST, NULL, badq,
                        sizeof badq - 1);
        }
        return UHTTP_HANDLED;
    }

    if (path_len == 5 && memcmp(path, "/echo", 5) == 0) {
        if (method != UHTTP_METHOD_POST) {
            static const char na[] = "method\n";
            uhttp_reply(req, res, UHTTP_405_METHOD_NOT_ALLOWED, NULL, na,
                        sizeof na - 1);
            return UHTTP_HANDLED;
        }
        size_t blen = 0;
        const char *body = uhttp_body(req, &blen);
        uhttp_reply(req, res, UHTTP_200_OK, "application/octet-stream", body, blen);
        return UHTTP_HANDLED;
    }

    if (path_len == 4 && memcmp(path, "/bad", 4) == 0) {
        if (uhttp_reply(req, res, 599, NULL, "x", 1) == 0)
            return UHTTP_HANDLED;
        static const char err[] = "reply error\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }

    return UHTTP_CONTINUE;
}

static uhttp_action chain_first(const uhttp_request *req, uhttp_response *res)
{
    (void)res;
    uint8_t *scratch = uhttp_scratch(req);
    if (!scratch)
        return UHTTP_CONTINUE;
    for (size_t i = 0; i < UHTTP_SCRATCH_SIZE; i++) {
        if (scratch[i] != 0) {
            scratch[0] = 'X';
            return UHTTP_CONTINUE;
        }
    }
    memcpy(scratch, "CHAIN", 5);
    return UHTTP_CONTINUE;
}

static uhttp_action chain_deep(const uhttp_request *req, uhttp_response *res)
{
    const uint8_t *scratch = uhttp_scratch(req);
    bool ok = scratch && memcmp(scratch, "CHAIN", 5) == 0;
    static const char yes[] = "scratch=ok\n";
    static const char no[] = "scratch=bad\n";
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", ok ? yes : no,
                ok ? sizeof yes - 1 : sizeof no - 1);
    return UHTTP_HANDLED;
}

static uhttp_action staged_first(const uhttp_request *req, uhttp_response *res)
{
    static const char first[] = "first\n";
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", first, sizeof first - 1);
    return UHTTP_CONTINUE;
}

static uhttp_action staged_second(const uhttp_request *req, uhttp_response *res)
{
    static const char second[] = "second\n";
    uhttp_reply(req, res, UHTTP_201_CREATED, "text/plain", second,
                sizeof second - 1);
    return UHTTP_HANDLED;
}

static uhttp_action noresponse_handler(const uhttp_request *req, uhttp_response *res)
{
    (void)req;
    (void)res;
    return UHTTP_HANDLED;
}

static uhttp_action slash_handler(const uhttp_request *req, uhttp_response *res)
{
    static const char body[] = "slash\n";
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, sizeof body - 1);
    return UHTTP_HANDLED;
}

static uhttp_action flush_handler(const uhttp_request *req, uhttp_response *res)
{
    static const char body[] = "flushed\n";
    if (uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body,
                    sizeof body - 1) == 0 &&
        uhttp_flush(req, res) == 0)
        return UHTTP_HANDLED;
    static const char err[] = "flush error\n";
    uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                sizeof err - 1);
    return UHTTP_HANDLED;
}

static uhttp_action pause_resume_handler(const uhttp_request *req, uhttp_response *res)
{
    bool ok = uhttp_pause(UHTTP_TARGET_CURRENT, UHTTP_CONTROL_IMMEDIATE) == 0 &&
              uhttp_resume(UHTTP_TARGET_CURRENT) == 0 &&
              uhttp_pause(UHTTP_TARGET_CURRENT, UHTTP_CONTROL_GRACEFUL) == 0 &&
              uhttp_resume(UHTTP_TARGET_CURRENT) == 0 &&
              uhttp_pause(UHTTP_TARGET_ALL, UHTTP_CONTROL_GRACEFUL) == 0 &&
              uhttp_resume(UHTTP_TARGET_ALL) == 0;
    static const char yes[] = "pause=ok\n";
    static const char no[] = "pause=bad\n";
    uhttp_reply(req, res, ok ? UHTTP_200_OK : UHTTP_500_INTERNAL_SERVER_ERROR,
                "text/plain", ok ? yes : no, ok ? sizeof yes - 1 : sizeof no - 1);
    return UHTTP_HANDLED;
}

static volatile int g_gov_mode;
static volatile int g_gov_calls;
static volatile int g_gov_bad;

static void test_governor(const uhttp_stats *stats)
{
    if (!stats || stats->worker_count == 0 ||
        stats->worker_id >= stats->worker_count || stats->requests == 0 ||
        stats->active_connections > UHTTP_MAX_CONN)
        g_gov_bad = 1;
    g_gov_calls++;
    if (g_gov_mode == 2)
        uhttp_stop(UHTTP_CONTROL_GRACEFUL);
    else if (g_gov_mode == 3)
        uhttp_stop(UHTTP_CONTROL_IMMEDIATE);
}

static uhttp_action pause_finish_handler(const uhttp_request *req,
                                          uhttp_response *res)
{
    static const char body[] = "pause-finish\n";
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, sizeof body - 1);
    if (uhttp_pause(UHTTP_TARGET_ALL, UHTTP_CONTROL_GRACEFUL) != 0) {
        static const char err[] = "pause error\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
    }
    return UHTTP_HANDLED;
}

static uhttp_action govcheck_handler(const uhttp_request *req, uhttp_response *res)
{
    bool ok = !g_gov_bad && g_gov_calls > 0;
    static const char yes[] = "gov=ok\n";
    static const char no[] = "gov=bad\n";
    uhttp_reply(req, res, ok ? UHTTP_200_OK : UHTTP_500_INTERNAL_SERVER_ERROR,
                "text/plain", ok ? yes : no, ok ? sizeof yes - 1 : sizeof no - 1);
    return UHTTP_HANDLED;
}

static uhttp_action dup_header_handler(const uhttp_request *req,
                                       uhttp_response *res)
{
    size_t vlen = 0;
    const char *v = uhttp_header(req, "X-Dup", &vlen);
    static const char dup[] = "dup=yes\n";
    static const char one[] = "dup=no\n";
    static const char bad[] = "dup=bad\n";
    const char *body = bad;
    size_t blen = sizeof bad - 1;
    if (uhttp_header_ambiguous(v, vlen)) {
        body = dup;
        blen = sizeof dup - 1;
    } else if (UHTTP_HEADER_EQ(v, vlen, "one")) {
        body = one;
        blen = sizeof one - 1;
    }
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, blen);
    return UHTTP_HANDLED;
}

static uhttp_action uri_shape_handler(const uhttp_request *req,
                                      uhttp_response *res)
{
    int eq = uhttp_uri_eq(req, "/uri-shape");
    int under = uhttp_uri_under(req, "/uri-shape");
    int partial = uhttp_uri_under(req, "/uri-sha");
    int wrong = uhttp_uri_under(req, "/uri-shaper");
    char body[96];
    int n = snprintf(body, sizeof body, "eq=%d under=%d partial=%d wrong=%d\n",
                     eq, under, partial, wrong);
    if (n < 0 || (size_t)n >= sizeof body) {
        static const char err[] = "500 uri shape overflow\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, (size_t)n);
    return UHTTP_HANDLED;
}

struct deferred_state {
    uint64_t deadline_ms;
    uint32_t checks;
    uint32_t stage;
};

static int deferred_ready(const uhttp_request *req);
static uhttp_action deferred_continue(const uhttp_request *req,
                                      uhttp_response *res);

static uhttp_action deferred_start(const uhttp_request *req,
                                   uhttp_response *res)
{
    uint8_t *scratch = uhttp_scratch(req);
    if (!scratch || sizeof(struct deferred_state) > UHTTP_SCRATCH_SIZE) {
        static const char err[] = "deferred setup\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }
    struct deferred_state *st = (struct deferred_state *)scratch;
    st->deadline_ms = (uint64_t)now_ms() + 25;
    st->checks = 0;
    st->stage = 1;
    return uhttp_async(deferred_continue, deferred_ready);
}

static int deferred_ready(const uhttp_request *req)
{
    uint8_t *scratch = uhttp_scratch(req);
    if (!scratch)
        return 1;
    struct deferred_state *st = (struct deferred_state *)scratch;
    st->checks++;
    return (uint64_t)now_ms() >= st->deadline_ms;
}

static uhttp_action deferred_continue(const uhttp_request *req,
                                      uhttp_response *res)
{
    (void)res;
    uint8_t *scratch = uhttp_scratch(req);
    if (scratch) {
        struct deferred_state *st = (struct deferred_state *)scratch;
        st->stage = 2;
    }
    return UHTTP_CONTINUE;
}

static uhttp_action deferred_after(const uhttp_request *req,
                                   uhttp_response *res)
{
    uint8_t *scratch = uhttp_scratch(req);
    bool ok = false;
    if (scratch) {
        struct deferred_state *st = (struct deferred_state *)scratch;
        ok = st->stage == 2 && st->checks >= 2;
    }
    static const char yes[] = "async=ok\n";
    static const char no[] = "async=bad\n";
    uhttp_reply(req, res, ok ? UHTTP_200_OK : UHTTP_500_INTERNAL_SERVER_ERROR,
                "text/plain", ok ? yes : no, ok ? sizeof yes - 1 : sizeof no - 1);
    return UHTTP_HANDLED;
}

static int immediate_ready(const uhttp_request *req)
{
    (void)req;
    return 1;
}

static uhttp_action immediate_continue(const uhttp_request *req,
                                       uhttp_response *res)
{
    (void)res;
    uint8_t *scratch = uhttp_scratch(req);
    if (scratch) {
        struct deferred_state *st = (struct deferred_state *)scratch;
        st->stage = 9;
    }
    return UHTTP_CONTINUE;
}

static uhttp_action immediate_after(const uhttp_request *req,
                                    uhttp_response *res)
{
    uint8_t *scratch = uhttp_scratch(req);
    bool ok = false;
    if (scratch) {
        struct deferred_state *st = (struct deferred_state *)scratch;
        ok = st->stage == 9;
    }
    static const char yes[] = "now=ok\n";
    static const char no[] = "now=bad\n";
    uhttp_reply(req, res, ok ? UHTTP_200_OK : UHTTP_500_INTERNAL_SERVER_ERROR,
                "text/plain", ok ? yes : no, ok ? sizeof yes - 1 : sizeof no - 1);
    return UHTTP_HANDLED;
}

static uhttp_action immediate_start(const uhttp_request *req,
                                    uhttp_response *res)
{
    (void)req;
    (void)res;
    return uhttp_async(immediate_continue, immediate_ready);
}

static const uhttp_route g_routes[] = {
    {NULL, on_request},
    {"/chain", chain_first},
    {"/chain/deep", chain_deep},
    {"/staged", staged_first},
    {"/staged/final", staged_second},
    {"/leading", slash_handler},
    {"/flush", flush_handler},
    {"/noresponse", noresponse_handler},
    {"/pause", pause_resume_handler},
    {"/pause-finish", pause_finish_handler},
    {"/govcheck", govcheck_handler},
    {"/dup-header", dup_header_handler},
    {"/uri-shape", uri_shape_handler},
    {"/async", deferred_start},
    {"/async", deferred_after},
    {"/async-now", immediate_start},
    {"/async-now", immediate_after},
};

static int serve_mode(int port, int workers)
{
    uhttp_config cfg = UHTTP_CONFIG_INIT;
    cfg.port = (uint16_t)port;
    cfg.workers = (uint16_t)workers;
    cfg.bind_addr = UHTTP_IPV4(127, 0, 0, 1);
    cfg.routes = g_routes;
    cfg.route_count = sizeof g_routes / sizeof g_routes[0];
    return uhttp_serve(&cfg);
}

static int governor_mode(int mode, int port, int workers)
{
    uhttp_config cfg = UHTTP_CONFIG_INIT;
    g_gov_mode = mode;
    cfg.port = (uint16_t)port;
    cfg.workers = (uint16_t)workers;
    cfg.bind_addr = UHTTP_IPV4(127, 0, 0, 1);
    cfg.routes = g_routes;
    cfg.route_count = sizeof g_routes / sizeof g_routes[0];
    cfg.governor_every = 1;
    cfg.governor = test_governor;
    return uhttp_serve(&cfg);
}

static pid_t start_server_mode(const char *self, const char *mode, int port,
                               int workers)
{
    char pbuf[16];
    char wbuf[16];
    snprintf(pbuf, sizeof pbuf, "%d", port);
    snprintf(wbuf, sizeof wbuf, "%d", workers);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        execl(self, self, mode, pbuf, wbuf, (char *)NULL);
        _exit(127);
    }
    return pid;
}

static pid_t start_server(const char *self, int port, int workers)
{
    return start_server_mode(self, "--serve", port, workers);
}

static void stop_server(pid_t pid)
{
    if (pid <= 0)
        return;
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
    }
}

static bool wait_child_exit(pid_t pid, int timeout_ms, int *status)
{
    long long deadline = now_ms() + timeout_ms;
    for (;;) {
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            if (status)
                *status = st;
            return true;
        }
        if (r < 0 && errno != EINTR)
            return false;
        if (now_ms() >= deadline)
            return false;
        sleep_ms(20);
    }
}

static void test_config_validation(void)
{
    check(uhttp_serve(NULL) == -1, "uhttp_serve(NULL) rejected");

    uhttp_config cfg = UHTTP_CONFIG_INIT;
    cfg.abi_version = 99;
    check(uhttp_serve(&cfg) == -1, "unsupported ABI rejected");

    cfg.abi_version = 1;
    check(uhttp_serve(&cfg) == -1, "old ABI rejected");

    cfg = (uhttp_config)UHTTP_CONFIG_INIT;
    cfg.workers = (uint16_t)(UHTTP_MAX_WORKERS + 1);
    check(uhttp_serve(&cfg) == -1, "too many workers rejected");

    check(uhttp_scratch(NULL) == NULL, "uhttp_scratch(NULL) rejected");
    check(uhttp_reply(NULL, NULL, 200, NULL, NULL, 0) == -1,
          "uhttp_reply(NULL) rejected");
    uhttp_response dummy = {0};
    check(uhttp_reply(NULL, &dummy, 200, NULL, NULL, 0) == -1,
          "uhttp_reply(NULL req) rejected");
    uhttp_config bad = UHTTP_CONFIG_INIT;
    bad.flags = 1;
    check(uhttp_serve(&bad) == -1, "nonzero flags rejected");
    bad = (uhttp_config)UHTTP_CONFIG_INIT;
    bad.reserved = 1;
    check(uhttp_serve(&bad) == -1, "nonzero reserved rejected");
    bad = (uhttp_config)UHTTP_CONFIG_INIT;
    bad.route_count = 1;
    check(uhttp_serve(&bad) == -1, "routes without table rejected");
    bad = (uhttp_config)UHTTP_CONFIG_INIT;
    static const uhttp_route null_handler_route[] = {{NULL, NULL}};
    bad.routes = null_handler_route;
    bad.route_count = 1;
    check(uhttp_serve(&bad) == -1, "route with NULL handler rejected");
}

static void test_hello_close(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /hello HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
        resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK\r\n", 17) == 0,
          "C handler -> 200");
    check(n > 0 && memchr(resp, '\0', (size_t)n) == NULL,
          "response headers contain no NUL padding");
    check(header_contains(resp, n, "Connection: close"),
          "C handler announces close");
    check(header_contains(resp, n, "Content-Type: text/plain"),
          "custom content type");
    check(header_contains(resp, n, "Content-Length: 9"),
          "Content-Length matches greeting");
    size_t blen = 0;
    const char *body = body_of(resp, n, &blen);
    check(body && blen == strlen(g_greeting) &&
              memcmp(body, g_greeting, blen) == 0,
          "handler context reaches response body");
}

static void test_keepalive_and_pipeline(int port)
{
    reader_t rd;
    int fd = connect_to(port, 3000);
    check(fd >= 0, "C handler keep-alive connection opened");
    if (fd < 0)
        return;
    reader_init(&rd, fd);
    char resp[BUF_CAP];

    const char *r1 = "GET /hello HTTP/1.1\r\nHost: x\r\n\r\n";
    check(send_all(fd, r1, strlen(r1)), "keep-alive request sent");
    ssize_t n1 = reader_next(&rd, resp, sizeof resp);
    check(n1 > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 &&
              header_contains(resp, n1, "Connection: keep-alive"),
          "C handler keep-alive response");

    const char *r2 = "GET /json HTTP/1.1\r\nHost: x\r\n\r\n";
    check(send_all(fd, r2, strlen(r2)), "second keep-alive request sent");
    n1 = reader_next(&rd, resp, sizeof resp);
    size_t blen = 0;
    const char *body = body_of(resp, n1, &blen);
    check(n1 > 0 && body && blen == 12 && memcmp(body, "{\"ok\":true}\n", 12) == 0,
          "default content type response body");

    const char *pipe =
        "GET /hello HTTP/1.1\r\nHost: x\r\n\r\n"
        "GET /json HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, pipe, strlen(pipe)), "pipelined requests sent");
    n1 = reader_next(&rd, resp, sizeof resp);
    check(n1 > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0,
          "first pipelined C response");
    n1 = reader_next(&rd, resp, sizeof resp);
    check(n1 > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 &&
              header_contains(resp, n1, "Connection: close"),
          "second pipelined C response");
    close(fd);
}

static void test_head(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "HEAD /hello HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
        resp, sizeof resp);
    size_t blen = 99;
    const char *body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0,
          "HEAD -> 200");
    check(header_contains(resp, n, "Content-Length: 9"),
          "HEAD keeps real Content-Length");
    check(body == NULL || blen == 0, "HEAD sends no body");
}

static void test_echo_and_errors(int port)
{
    char resp[BUF_CAP];
    const char *post =
        "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 10\r\n"
        "Connection: close\r\n\r\nhello body";
    ssize_t n = request_once(port, post, resp, sizeof resp);
    size_t blen = 0;
    const char *body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 10 && memcmp(body, "hello body", 10) == 0,
          "request body echoed back");

    n = request_once(port,
                     "GET /query?a=1 HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body && blen == 3 && memcmp(body, "a=1", 3) == 0,
          "query accessor returns query");

    n = request_once(port,
                     "GET /nope HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 404 Not Found", 22) == 0,
          "unknown path -> 404");

    n = request_once(port,
                     "GET /bad HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 &&
              strncmp(resp, "HTTP/1.1 500 Internal Server Error", 34) == 0,
          "unknown status -> uhttp_reply fails -> 500");

    n = request_once(port,
                     "GET /../../etc/passwd HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 400 Bad Request", 24) == 0,
          "malformed request -> 400");

    n = request_once(port,
                     "POST /echo HTTP/1.1\r\nhOsT: x\r\n"
                     "cOnTeNt-LeNgTh: 5\r\n"
                     "Connection: close\r\n\r\nhello",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 5 && memcmp(body, "hello", 5) == 0,
          "case-insensitive framing headers handled");

    n = request_once(port,
                     "POST /echo HTTP/1.1\r\nHost: x\r\n"
                     "Content-Length: nope\r\nConnection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 400 Bad Request", 24) == 0,
          "invalid Content-Length -> 400");

    n = request_once(port,
                     "POST /echo HTTP/1.1\r\nHost: x\r\n"
                     "Content-Length: 5\r\nContent-Length: 5\r\n"
                     "Connection: close\r\n\r\nhello",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 400 Bad Request", 24) == 0,
          "duplicate Content-Length -> 400");

    n = request_once(port,
                     "POST /echo HTTP/1.1\r\nHost: x\r\n"
                     "Transfer-Encoding: chunked\r\n"
                     "Connection: close\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 400 Bad Request", 24) == 0,
          "unsupported Transfer-Encoding -> 400");

    n = request_once(port,
                     "GET /hello HTTP/1.1\r\nConnection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 400 Bad Request", 24) == 0,
          "HTTP/1.1 without Host -> 400");
}

static void test_header_apis(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /headers HTTP/1.1\r\nHost: x\r\n"
        "X-Custom:   padded value  \r\nx-Other: 1\r\n"
        "Connection: close\r\n\r\n",
        resp, sizeof resp);
    size_t blen = 0;
    const char *body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 20 && memcmp(body, "custom=padded value\n", 20) == 0,
          "case-insensitive request header lookup and OWS trim");
    check(header_contains(resp, n, "Cache-Control: no-store"),
          "custom response header Cache-Control");
    check(header_contains(resp, n, "X-Reply: yes"),
          "custom response header X-Reply");
    check(header_contains(resp, n, "Set-Cookie: a=b; Path=/"),
          "custom response header Set-Cookie");
    check(header_contains(resp, n, "Content-Length: 20"),
          "custom header reply keeps correct Content-Length");

    n = request_once(
        port,
        "HEAD /headers HTTP/1.1\r\nHost: x\r\n"
        "X-Custom: padded value\r\nConnection: close\r\n\r\n",
        resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 &&
              header_contains(resp, n, "Content-Length: 20") &&
              header_contains(resp, n, "X-Reply: yes") && body && blen == 0,
          "HEAD with custom headers keeps length and omits body");

    n = request_once(port,
                     "GET /headers HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 400 Bad Request", 24) == 0,
          "missing request header detected");

    n = request_once(port,
                     "GET /dup-header HTTP/1.1\r\nHost: x\r\n"
                     "X-Dup: one\r\nX-Dup: two\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 8 && memcmp(body, "dup=yes\n", 8) == 0,
          "duplicate request header reported as ambiguous");

    n = request_once(port,
                     "GET /dup-header HTTP/1.1\r\nHost: x\r\n"
                     "X-Dup: one\r\nConnection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 7 && memcmp(body, "dup=no\n", 7) == 0,
          "single request header still resolves");

    n = request_once(port,
                     "GET /uri-shape HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body &&
              blen == 31 && memcmp(body, "eq=1 under=1 partial=0 wrong=0\n",
                                   31) == 0,
          "uri_eq and uri_under on an exact path");

    n = request_once(port,
                     "GET /uri-shape/deep HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body &&
              blen == 31 && memcmp(body, "eq=0 under=1 partial=0 wrong=0\n",
                                   31) == 0,
          "uri_under follows the segment boundary");

    n = request_once(port,
                     "GET /uri-shaper HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 404 Not Found", 22) == 0,
          "uri_under does not match a longer segment");

    n = request_once(port,
                     "GET /bad-response-header HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 &&
              strncmp(resp, "HTTP/1.1 500 Internal Server Error", 34) == 0,
          "reserved response header rejected by helper");

    n = request_once(port,
                     "GET /bad-response-value HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 &&
              strncmp(resp, "HTTP/1.1 500 Internal Server Error", 34) == 0,
          "CRLF in response header value rejected");

    n = request_once(port,
                     "GET /bad-raw-header HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 &&
              strncmp(resp, "HTTP/1.1 500 Internal Server Error", 34) == 0,
          "blank line in raw response headers rejected");

    n = request_once(port,
                     "GET /bad-raw-framing HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 &&
              strncmp(resp, "HTTP/1.1 500 Internal Server Error", 34) == 0,
          "framing header in raw response headers rejected");
}

static void test_routes_and_flush(int port)
{
    char resp[BUF_CAP];
    size_t blen = 0;
    const char *body;

    ssize_t n = request_once(port,
                             "GET /chain/deep HTTP/1.1\r\nHost: x\r\n"
                             "Connection: close\r\n\r\n",
                             resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 11 && memcmp(body, "scratch=ok\n", 11) == 0,
          "global/prefix route chain shares zeroed scratch");

    n = request_once(port,
                     "GET /chain/deep HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body && blen == 11 && memcmp(body, "scratch=ok\n", 11) == 0,
          "scratch is re-zeroed for the next request");

    n = request_once(port,
                     "GET /chainx HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 404 Not Found", 22) == 0,
          "prefix route respects segment boundary");

    n = request_once(port,
                     "GET /chain/other HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 404 Not Found", 22) == 0,
          "CONTINUE with no staged response falls back to 404");

    n = request_once(port,
                     "GET /staged/final HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 201 Created", 20) == 0 && body &&
              blen == 7 && memcmp(body, "second\n", 7) == 0,
          "later handler replaces staged response");

    n = request_once(port,
                     "GET /leading HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 6 && memcmp(body, "slash\n", 6) == 0,
          "route path with leading slash matches");

    n = request_once(port,
                     "GET /noresponse HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    check(n > 0 && strncmp(resp, "HTTP/1.1 404 Not Found", 22) == 0,
          "HANDLED with no response falls back to 404");

    n = request_once(port,
                     "GET /flush HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 8 && memcmp(body, "flushed\n", 8) == 0,
          "uhttp_flush sends staged response exactly once");

    n = request_once(port,
                     "GET /pause HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 9 && memcmp(body, "pause=ok\n", 9) == 0,
          "lifecycle pause/resume APIs accept valid targets");

    reader_t rd;
    int fd = connect_to(port, 3000);
    check(fd >= 0, "flush pipeline connection opened");
    if (fd < 0)
        return;
    reader_init(&rd, fd);
    const char *pipe =
        "GET /flush HTTP/1.1\r\nHost: x\r\n\r\n"
        "GET /json HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, pipe, strlen(pipe)), "flush pipeline sent");
    n = reader_next(&rd, resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body && blen == 8 && memcmp(body, "flushed\n", 8) == 0,
          "flushed response keeps pipeline aligned");
    n = reader_next(&rd, resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body && blen == 12 &&
              memcmp(body, "{\"ok\":true}\n", 12) == 0,
          "request after flush still runs");
    close(fd);

    n = request_once(port,
                     "HEAD /staged/final HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 201 Created", 20) == 0 &&
              body && blen == 0,
          "HEAD staged response omits body");

    n = request_once(port,
                     "GET /pause-finish HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 13 && memcmp(body, "pause-finish\n", 13) == 0,
          "graceful pause drains in-flight response before blocking");
}

static void test_governor_and_lifecycle(const char *self, int port)
{
    char resp[BUF_CAP];
    size_t blen = 0;
    const char *body;

    pid_t pid = start_server_mode(self, "--governor-check", port + 10, 1);
    check(pid > 0 && wait_for_port(port + 10, 5000),
          "governor check server started");
    if (pid > 0) {
        ssize_t n = request_once(port + 10,
                                 "GET /hello HTTP/1.1\r\nHost: x\r\n"
                                 "Connection: close\r\n\r\n",
                                 resp, sizeof resp);
        check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0,
              "request before governor check -> 200");
        n = request_once(port + 10,
                         "GET /govcheck HTTP/1.1\r\nHost: x\r\n"
                         "Connection: close\r\n\r\n",
                         resp, sizeof resp);
        body = body_of(resp, n, &blen);
        check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
                  blen == 7 && memcmp(body, "gov=ok\n", 7) == 0,
              "governor called with valid per-worker stats");
        stop_server(pid);
    }

    pid = start_server_mode(self, "--governor-graceful", port + 11, 1);
    check(pid > 0 && wait_for_port(port + 11, 5000),
          "graceful stop server started");
    if (pid > 0) {
        ssize_t n = request_once(port + 11,
                                 "GET /hello HTTP/1.1\r\nHost: x\r\n"
                                 "Connection: close\r\n\r\n",
                                 resp, sizeof resp);
        body = body_of(resp, n, &blen);
        check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
                  blen == 9 && memcmp(body, "c-api-ctx", 9) == 0,
              "graceful stop finishes in-flight response");
        int st = 0;
        bool exited = wait_child_exit(pid, 5000, &st);
        check(exited && WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "graceful stop exits supervisor with 0");
        if (!exited)
            stop_server(pid);
    }

    pid = start_server_mode(self, "--governor-immediate", port + 12, 1);
    check(pid > 0 && wait_for_port(port + 12, 5000),
          "immediate stop server started");
    if (pid > 0) {
        char tmp[256];
        (void)request_once(port + 12,
                           "GET /hello HTTP/1.1\r\nHost: x\r\n"
                           "Connection: close\r\n\r\n",
                           tmp, sizeof tmp);
        int st = 0;
        bool exited = wait_child_exit(pid, 5000, &st);
        check(exited && WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "immediate stop exits supervisor with 0");
        if (!exited)
            stop_server(pid);
    }
}

static void test_request_helpers(void)
{
    uhttp_request req;
    memset(&req, 0, sizeof req);

    check(UHTTP_REQ_VALID(&req), "UHTTP_REQ_VALID accepts a clean request");
    check(uhttp_req_error(&req) == UHTTP_REQ_OK,
          "clean request has no error code");

    req.flags = UHTTP_ERR_BODY_LARGE;
    check(!UHTTP_REQ_VALID(&req), "UHTTP_REQ_VALID rejects a bad request");
    check(uhttp_req_error(&req) == UHTTP_REQ_ERR_BODY_LARGE,
          "uhttp_req_error reports the large body");
    check(uhttp_req_error_status(UHTTP_REQ_ERR_BODY_LARGE) ==
              UHTTP_413_PAYLOAD_TOO_LARGE,
          "large body maps to 413");

    req.flags = UHTTP_ERR_HDR_LIMIT;
    check(uhttp_req_error_status(uhttp_req_error(&req)) ==
              UHTTP_431_REQUEST_HEADER_FIELDS_TOO_LARGE,
          "header limit maps to 431");

    req.flags = UHTTP_INTERNAL_ERR;
    check(uhttp_req_error(&req) == UHTTP_REQ_ERR_INTERNAL,
          "internal error is folded into the request code");

    check(uhttp_header_absent(NULL, 0), "header absent predicate");
    check(!uhttp_header_absent("x", 1), "present header is not absent");
    check(uhttp_header_ambiguous(NULL, UHTTP_HEADER_DUPLICATE),
          "header ambiguous predicate");
    check(UHTTP_HEADER_EQ("close", 5, "close"), "header literal equality");
    check(!UHTTP_HEADER_EQ("close", 5, "keep"), "header literal inequality");
    check(!UHTTP_HEADER_EQ(NULL, UHTTP_HEADER_DUPLICATE, "close"),
          "ambiguous header never matches a literal");
}

static void test_deferred_continuations(int port)
{
    char resp[BUF_CAP];
    size_t blen = 0;
    const char *body;

    ssize_t n = request_once(port,
                             "GET /async HTTP/1.1\r\nHost: x\r\n"
                             "Connection: close\r\n\r\n",
                             resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 9 && memcmp(body, "async=ok\n", 9) == 0,
          "deferred continuation parks then resumes route chain");

    n = request_once(port,
                     "GET /async-now HTTP/1.1\r\nHost: x\r\n"
                     "Connection: close\r\n\r\n",
                     resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 7 && memcmp(body, "now=ok\n", 7) == 0,
          "ready predicate true runs continuation immediately");

    int fd = connect_to(port, 3000);
    check(fd >= 0, "deferred pipeline connection opened");
    if (fd < 0)
        return;
    reader_t rd;
    reader_init(&rd, fd);
    const char *pipe =
        "GET /async HTTP/1.1\r\nHost: x\r\n\r\n"
        "GET /hello HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, pipe, strlen(pipe)), "deferred pipeline requests sent");
    n = reader_next(&rd, resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && body && blen == 9 && memcmp(body, "async=ok\n", 9) == 0,
          "first deferred response before pipelined follow-up");
    n = reader_next(&rd, resp, sizeof resp);
    body = body_of(resp, n, &blen);
    check(n > 0 && strncmp(resp, "HTTP/1.1 200 OK", 15) == 0 && body &&
              blen == 9 && memcmp(body, "c-api-ctx", 9) == 0,
          "pipelined request after deferred response is served");
    close(fd);
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--serve") == 0)
        return serve_mode(atoi(argv[2]), atoi(argv[3]));
    if (argc == 4 && strcmp(argv[1], "--governor-check") == 0)
        return governor_mode(1, atoi(argv[2]), atoi(argv[3]));
    if (argc == 4 && strcmp(argv[1], "--governor-graceful") == 0)
        return governor_mode(2, atoi(argv[2]), atoi(argv[3]));
    if (argc == 4 && strcmp(argv[1], "--governor-immediate") == 0)
        return governor_mode(3, atoi(argv[2]), atoi(argv[3]));
    if (argc != 3) {
        fprintf(stderr, "usage: %s <port> <workers>\n", argv[0]);
        return 2;
    }
    int port = atoi(argv[1]);
    int workers = atoi(argv[2]);
    if (port <= 0 || port > 65535 || workers <= 0 ||
        workers > (int)UHTTP_MAX_WORKERS) {
        fprintf(stderr, "invalid port/workers\n");
        return 2;
    }

    test_request_helpers();
    test_config_validation();

    pid_t pid = start_server(argv[0], port, workers);
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (!wait_for_port(port, 5000)) {
        fprintf(stderr, "  FAIL: C server never started listening\n");
        stop_server(pid);
        return 1;
    }

    test_hello_close(port);
    test_keepalive_and_pipeline(port);
    test_head(port);
    test_echo_and_errors(port);
    test_header_apis(port);
    test_deferred_continuations(port);
    test_routes_and_flush(port);

    stop_server(pid);
    test_governor_and_lifecycle(argv[0], port);
    printf("  %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
