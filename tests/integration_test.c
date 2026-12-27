#define _GNU_SOURCE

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
#include <sys/stat.h>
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

static bool contains_ci(const char *hay, size_t hay_len, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0 || hay_len < nlen)
        return false;
    for (size_t i = 0; i + nlen <= hay_len; i++) {
        if (strncasecmp(hay + i, needle, nlen) == 0)
            return true;
    }
    return false;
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

static const char *body_of(const char *resp, ssize_t len)
{
    if (len <= 0)
        return NULL;
    const char *end = memmem(resp, (size_t)len, "\r\n\r\n", 4);
    if (!end)
        return NULL;
    return end + 4;
}

static bool status_is(const char *resp, ssize_t len, const char *status)
{
    size_t slen = strlen(status);
    return len >= (ssize_t)slen && strncmp(resp, status, slen) == 0;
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

static pid_t start_server(const char *binary, int port)
{
    (void)port;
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
        execl(binary, binary, (char *)NULL);
        _exit(127);
    }
    return pid;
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

static void test_file_serving(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /etc/hostname HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
        resp, sizeof(resp));
    check(n > 0, "GET existing file returned a response");
    check(status_is(resp, n, "HTTP/1.1 200 OK"), "GET existing file -> 200");
    check(contains_ci(resp, (size_t)n, "Content-Length:"),
          "response carries Content-Length");
    check(contains_ci(resp, (size_t)n, "Connection: close"),
          "response announces Connection: close");

    const char *body = body_of(resp, n);
    char expected[BUF_CAP];
    FILE *fh = fopen("/etc/hostname", "rb");
    size_t want = 0;
    if (fh) {
        want = fread(expected, 1, sizeof(expected), fh);
        fclose(fh);
    }
    size_t got = body ? (size_t)((resp + n) - body) : 0;
    check(body && got == want && memcmp(body, expected, want) == 0,
          "served body matches file contents");
}

static void test_file_head(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "HEAD /etc/hostname HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 200 OK"), "HEAD existing file -> 200");
    check(contains_ci(resp, (size_t)n, "Content-Length:"),
          "HEAD response carries Content-Length");

    char expected[BUF_CAP];
    FILE *fh = fopen("/etc/hostname", "rb");
    size_t want = 0;
    if (fh) {
        want = fread(expected, 1, sizeof(expected), fh);
        fclose(fh);
    }
    char cl[64];
    snprintf(cl, sizeof cl, "Content-Length: %zu", want);
    check(contains_ci(resp, (size_t)n, cl),
          "HEAD Content-Length matches file size");

    const char *body = body_of(resp, n);
    size_t got = body ? (size_t)((resp + n) - body) : 0;
    check(body && got == 0, "HEAD sends no body");
}

static void test_bad_framing(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /etc/hostname HTTP/1.1\r\nConnection: close\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 400 Bad Request"),
          "HTTP/1.1 without Host -> 400");

    n = request_once(
        port,
        "POST /etc/hostname HTTP/1.1\r\nHost: x\r\n"
        "Content-Length: nope\r\nConnection: close\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 400 Bad Request"),
          "invalid Content-Length -> 400");

    n = request_once(
        port,
        "POST /etc/hostname HTTP/1.1\r\nHost: x\r\n"
        "Content-Length: 4\r\nContent-Length: 4\r\nConnection: close\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 400 Bad Request"),
          "duplicate Content-Length -> 400");

    n = request_once(
        port,
        "POST /etc/hostname HTTP/1.1\r\nHost: x\r\n"
        "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
        "4\r\nabcd\r\n0\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 400 Bad Request"),
          "chunked request rejected while unsupported");
}

static void test_not_found(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /definitely/not/here HTTP/1.1\r\nHost: x\r\n"
        "Connection: close\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 404 Not Found"), "missing file -> 404");
}

static void test_traversal(int port)
{
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /../../etc/passwd HTTP/1.1\r\nHost: x\r\n"
        "Connection: close\r\n\r\n",
        resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 400 Bad Request"), "traversal -> 400");
}

static void test_sequential(int port)
{
    int ok = 0;
    for (int i = 0; i < 5; i++) {
        char resp[BUF_CAP];
        ssize_t n = request_once(
            port,
            "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n"
            "Connection: close\r\n\r\n",
            resp, sizeof(resp));
        if (status_is(resp, n, "HTTP/1.1 200 OK"))
            ok++;
    }
    check(ok == 5, "5 sequential requests served (got %d)", ok);
}

static void test_concurrent(int port)
{
    int fds[32];
    int opened = 0;
    for (int i = 0; i < 32; i++) {
        int fd = connect_to(port, 5000);
        if (fd < 0)
            break;
        const char *req =
            "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n"
            "Connection: close\r\n\r\n";
        if (!send_all(fd, req, strlen(req))) {
            close(fd);
            break;
        }
        fds[opened++] = fd;
    }
    int ok = 0;
    for (int i = 0; i < opened; i++) {
        char resp[BUF_CAP];
        ssize_t n = read_all(fds[i], resp, sizeof(resp));
        if (status_is(resp, n, "HTTP/1.1 200 OK"))
            ok++;
        close(fds[i]);
    }
    check(opened == 32 && ok == 32,
          "32 concurrent requests served (opened %d, ok %d)", opened, ok);
}

static void test_keepalive(int port)
{
    int fd = connect_to(port, 3000);
    check(fd >= 0, "keep-alive connection opened");
    if (fd < 0)
        return;

    reader_t rd;
    reader_init(&rd, fd);
    char resp[BUF_CAP];
    const char *req1 = "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n\r\n";
    check(send_all(fd, req1, strlen(req1)), "first keep-alive request sent");
    ssize_t n1 = reader_next(&rd, resp, sizeof(resp));
    check(status_is(resp, n1, "HTTP/1.1 200 OK") &&
              contains_ci(resp, (size_t)n1, "Connection: keep-alive"),
          "keep-alive connection reused");

    const char *req2 =
        "GET /etc/hostname HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, req2, strlen(req2)), "second keep-alive request sent");
    ssize_t n2 = reader_next(&rd, resp, sizeof(resp));
    check(status_is(resp, n2, "HTTP/1.1 200 OK"), "second keep-alive response");

    char c;
    ssize_t eof = recv(fd, &c, 1, 0);
    check(eof == 0, "server closes after Connection: close");
    close(fd);
}

static void test_pipelining(int port)
{
    int fd = connect_to(port, 3000);
    check(fd >= 0, "pipelining connection opened");
    if (fd < 0)
        return;
    reader_t rd;
    reader_init(&rd, fd);
    const char *req =
        "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n\r\n"
        "GET /etc/hostname HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, req, strlen(req)), "pipelined requests sent");
    char r1[BUF_CAP];
    char r2[BUF_CAP];
    ssize_t n1 = reader_next(&rd, r1, sizeof(r1));
    ssize_t n2 = reader_next(&rd, r2, sizeof(r2));
    check(status_is(r1, n1, "HTTP/1.1 200 OK") &&
              status_is(r2, n2, "HTTP/1.1 200 OK"),
          "two pipelined requests served");
    close(fd);
}

static void test_pipeline_partial_tail(int port)
{
    int fd = connect_to(port, 1500);
    check(fd >= 0, "partial-tail pipelining connection opened");
    if (fd < 0)
        return;
    reader_t rd;
    reader_init(&rd, fd);
    const char *first = "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n\r\n";
    const char *partial = "GET /etc/host";
    check(send_all(fd, first, strlen(first)) &&
              send_all(fd, partial, strlen(partial)),
          "complete request plus partial pipelined request sent");
    char r1[BUF_CAP];
    ssize_t n1 = reader_next(&rd, r1, sizeof(r1));
    check(status_is(r1, n1, "HTTP/1.1 200 OK"),
          "first response not held for partial next request");

    const char *rest =
        "name HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, rest, strlen(rest)), "partial pipelined request finished");
    char r2[BUF_CAP];
    ssize_t n2 = reader_next(&rd, r2, sizeof(r2));
    check(status_is(r2, n2, "HTTP/1.1 200 OK"),
          "finished pipelined request served");
    close(fd);
}

static void test_pipeline_batch(int port)
{
    int fd = connect_to(port, 3000);
    check(fd >= 0, "pipeline batch connection opened");
    if (fd < 0)
        return;
    reader_t rd;
    reader_init(&rd, fd);
    char req[8192];
    size_t used = 0;
    const int count = 20;
    for (int i = 0; i < count; i++) {
        const char *part =
            (i + 1 == count)
                ? "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n"
                  "Connection: close\r\n\r\n"
                : "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n\r\n";
        size_t plen = strlen(part);
        memcpy(req + used, part, plen);
        used += plen;
    }
    check(send_all(fd, req, used), "20 pipelined requests sent");
    int ok = 0;
    for (int i = 0; i < count; i++) {
        char resp[BUF_CAP];
        ssize_t n = reader_next(&rd, resp, sizeof(resp));
        if (status_is(resp, n, "HTTP/1.1 200 OK"))
            ok++;
    }
    check(ok == count, "20 pipelined requests served (%d/%d)", ok, count);
    close(fd);
}

static void test_split_request(int port)
{
    int fd = connect_to(port, 3000);
    check(fd >= 0, "split-request connection opened");
    if (fd < 0)
        return;
    reader_t rd;
    reader_init(&rd, fd);
    check(send_all(fd, "GET /etc/host", 13), "first request fragment sent");
    sleep_ms(50);
    const char *rest =
        "name HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    check(send_all(fd, rest, strlen(rest)), "second request fragment sent");
    char resp[BUF_CAP];
    ssize_t n = reader_next(&rd, resp, sizeof(resp));
    check(status_is(resp, n, "HTTP/1.1 200 OK"), "split request reassembled");
    close(fd);
}


static void test_empty_file(int port)
{
    char path[] = "/tmp/uhttp-empty-XXXXXX";
    int fd = mkstemp(path);
    check(fd >= 0, "empty temp file created");
    if (fd < 0)
        return;
    close(fd);

    char req[256];
    char resp[BUF_CAP];
    snprintf(req, sizeof(req),
             "GET %s HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", path);
    ssize_t n = request_once(port, req, resp, sizeof(resp));
    const char *body = body_of(resp, n);
    size_t body_len = body ? (size_t)((resp + n) - body) : 0;
    check(status_is(resp, n, "HTTP/1.1 200 OK") &&
              contains_ci(resp, (size_t)n, "Content-Length: 0") &&
              body && body_len == 0,
          "empty file -> 200 with zero-length body");

    snprintf(req, sizeof(req),
             "HEAD %s HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", path);
    n = request_once(port, req, resp, sizeof(resp));
    body = body_of(resp, n);
    body_len = body ? (size_t)((resp + n) - body) : 0;
    check(status_is(resp, n, "HTTP/1.1 200 OK") &&
              contains_ci(resp, (size_t)n, "Content-Length: 0") &&
              body && body_len == 0,
          "HEAD empty file -> 200 with zero-length body");

    unlink(path);
}

static void test_large_file(int port)
{
    char path[] = "/tmp/uhttp-large-XXXXXX";
    int fd = mkstemp(path);
    check(fd >= 0, "large temp file created");
    if (fd < 0)
        return;

    const size_t size = 10000;
    char *data = malloc(size);
    char *resp = malloc(size + 4096);
    if (!data || !resp) {
        check(false, "large file buffers allocated");
        free(data);
        free(resp);
        close(fd);
        unlink(path);
        return;
    }
    for (size_t i = 0; i < size; i++)
        data[i] = (char)((i * 37 + 11) & 0xff);
    size_t written = 0;
    while (written < size) {
        ssize_t w = write(fd, data + written, size - written);
        if (w <= 0)
            break;
        written += (size_t)w;
    }
    close(fd);
    check(written == size, "large temp file written");

    char req[256];
    snprintf(req, sizeof(req),
             "GET %s HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", path);
    ssize_t n = request_once(port, req, resp, size + 4096);
    const char *body = body_of(resp, n);
    size_t body_len = body ? (size_t)((resp + n) - body) : 0;
    check(status_is(resp, n, "HTTP/1.1 200 OK") &&
              body_len == size && memcmp(body, data, size) == 0,
          "large file body matches across async chunks (got %zu)", body_len);

    int cfd = connect_to(port, 3000);
    check(cfd >= 0, "large keep-alive connection opened");
    if (cfd >= 0) {
        reader_t rd;
        reader_init(&rd, cfd);
        char rbuf[BUF_CAP];
        const char *ka =
            "GET /etc/hostname HTTP/1.1\r\nHost: x\r\n\r\n";
        check(send_all(cfd, ka, strlen(ka)), "large keep-alive first sent");
        ssize_t n1 = reader_next(&rd, rbuf, sizeof(rbuf));
        check(status_is(rbuf, n1, "HTTP/1.1 200 OK"),
              "request before large keep-alive served");
        snprintf(req, sizeof(req),
                 "GET %s HTTP/1.1\r\nHost: x\r\n\r\n", path);
        check(send_all(cfd, req, strlen(req)), "large keep-alive second sent");
        ssize_t n2 = reader_next(&rd, rbuf, sizeof(rbuf));
        const char *b2 = body_of(rbuf, n2);
        size_t l2 = b2 ? (size_t)((rbuf + n2) - b2) : 0;
        check(status_is(rbuf, n2, "HTTP/1.1 200 OK") &&
                  l2 == size && memcmp(b2, data, size) == 0,
              "large keep-alive body matches (got %zu)", l2);
        const char *last =
            "GET /etc/hostname HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        check(send_all(cfd, last, strlen(last)), "large keep-alive close sent");
        ssize_t n3 = reader_next(&rd, rbuf, sizeof(rbuf));
        check(status_is(rbuf, n3, "HTTP/1.1 200 OK"),
              "request after large keep-alive served");
        close(cfd);
    }

    free(data);
    free(resp);
    unlink(path);
}

static void test_idle_does_not_block(int port)
{
    int idle = connect_to(port, 3000);
    check(idle >= 0, "idle connection opened");
    if (idle < 0)
        return;
    sleep_ms(50);
    long long t0 = now_ms();
    char resp[BUF_CAP];
    ssize_t n = request_once(
        port,
        "GET /etc/hostname HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
        resp, sizeof(resp));
    long long elapsed = now_ms() - t0;
    check(status_is(resp, n, "HTTP/1.1 200 OK") && elapsed < 2000,
          "idle connection does not block others (%lld ms)", elapsed);
    close(idle);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <server_binary> <port>\n", argv[0]);
        return 2;
    }
    const char *binary = argv[1];
    int port = atoi(argv[2]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "invalid port: %s\n", argv[2]);
        return 2;
    }

    pid_t pid = start_server(binary, port);
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (!wait_for_port(port, 5000)) {
        fprintf(stderr, "  FAIL: server never started listening\n");
        stop_server(pid);
        return 1;
    }

    test_file_serving(port);
    test_file_head(port);
    test_bad_framing(port);
    test_not_found(port);
    test_traversal(port);
    test_sequential(port);
    test_concurrent(port);
    test_keepalive(port);
    test_pipelining(port);
    test_pipeline_partial_tail(port);
    test_pipeline_batch(port);
    test_split_request(port);
    test_idle_does_not_block(port);
    test_empty_file(port);
    test_large_file(port);

    stop_server(pid);
    printf("  %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
