/*
 * parser_test.c - unit tests for uhttp's zero-copy HTTP request parser.
 *
 * The parser (http_read_request) reads bytes off a file descriptor, so we
 * feed it a socketpair() and inspect the resulting 128-byte http_request
 * struct. This exercises the real assembly code path, not a reimplementation.
 *
 * Build (see run_tests.sh):
 *   as -o uhttp_test.o uhttp.s
 *   objcopy --redefine-sym _start=uhttp_entry uhttp_test.o
 *   gcc -O2 -o parser_test tests/parser_test.c uhttp_test.o
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

extern uint64_t http_read_request(void *req, char *wire, int fd);

/* http_request field offsets (must match uhttp.s) */
#define REQ_OFF_FLAGS      0
#define REQ_OFF_URI_OFF    8
#define REQ_OFF_URI_LEN    10
#define REQ_OFF_QUERY_OFF  12
#define REQ_OFF_QUERY_LEN  14
#define REQ_OFF_HOST_OFF   16
#define REQ_OFF_HOST_LEN   18
#define REQ_OFF_BODY_LEN   40
#define REQ_OFF_BODY_OFF   44
#define REQ_OFF_CLIENT_FD  56
#define REQ_OFF_HEADERS_OFF 60
#define HTTP_REQ_SIZE      128

/* Flag bits (must match uhttp.s) */
#define M_GET              (1ULL << 0)
#define M_POST             (1ULL << 1)
#define M_PUT              (1ULL << 2)
#define M_DELETE           (1ULL << 3)
#define M_HEAD             (1ULL << 4)
#define M_OPTIONS          (1ULL << 5)
#define M_PATCH            (1ULL << 6)
#define M_UNKNOWN          0ULL
#define V_10               (1ULL << 8)
#define V_11               (1ULL << 9)
#define F_HAS_HOST         (1ULL << 12)
#define F_HAS_CT           (1ULL << 17)
#define F_HAS_ACCEPT       (1ULL << 18)
#define F_KEEPALIVE        (1ULL << 20)
#define F_CLOSE            (1ULL << 21)
#define F_CHUNKED          (1ULL << 22)
#define F_GZIP             (1ULL << 24)
#define F_HAS_BODY         (1ULL << 28)
#define F_CT_JSON          (1ULL << 29)
#define F_CT_URLENCODED    (1ULL << 30)
#define F_CT_MULTIPART     (1ULL << 31)
#define F_CT_OCTET         (1ULL << 32)
#define F_CT_TEXT          (1ULL << 33)
#define F_ERR_NO_HOST      (1ULL << 34)
#define F_ERR_UNSUPPORTED_TE (1ULL << 35)
#define F_ERR_BAD_URI      (1ULL << 36)
#define F_ERR_BODY_LARGE   (1ULL << 37)
#define F_ERR_BAD_VERSION  (1ULL << 38)
#define F_ERR_SMUGGLING    (1ULL << 39)
#define F_ERR_HDR_LIMIT    (1ULL << 40)
#define F_ERR_MULTI_HOST   (1ULL << 41)
#define F_ERR_INVALID_CHR  (1ULL << 42)
#define F_ERR_BAD_LENGTH   (1ULL << 43)
#define F_HAS_QUERY        (1ULL << 46)
#define F_BR               (1ULL << 51)
#define F_ZSTD             (1ULL << 52)
#define F_ACCEPT_JSON      (1ULL << 53)
#define F_ACCEPT_HTML      (1ULL << 54)
#define F_PATH_ROOT        (1ULL << 55)
#define F_PATH_STATIC      (1ULL << 56)
#define F_PATH_API         (1ULL << 57)

static int g_pass, g_fail;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (cond) {                                                            \
            g_pass++;                                                          \
        } else {                                                               \
            g_fail++;                                                          \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                      \
    } while (0)

#define CHECK_FLAG(f, bit) CHECK(((f) & (bit)) != 0)
#define CHECK_NOFLAG(f, bit) CHECK(((f) & (bit)) == 0)

static uint16_t get16(const uint8_t *p, int off) {
    uint16_t v;
    memcpy(&v, p + off, sizeof v);
    return v;
}

static uint32_t get32(const uint8_t *p, int off) {
    uint32_t v;
    memcpy(&v, p + off, sizeof v);
    return v;
}

/*
 * Feed raw bytes to the parser through a socketpair and return the parsed
 * flags. The wire buffer and request struct are returned via out params.
 */
static uint64_t parse(const char *raw, uint8_t *req, char *wire) {
    int sv[2];
    memset(req, 0, HTTP_REQ_SIZE);
    memset(wire, 0, 2048);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        perror("socketpair");
        _exit(2);
    }
    size_t n = strlen(raw);
    if (write(sv[0], raw, n) != (ssize_t)n) {
        perror("write");
        _exit(2);
    }
    uint64_t flags = http_read_request(req, wire, sv[1]);
    close(sv[0]);
    close(sv[1]);
    return flags;
}

static void test_methods_and_uri(void) {
    uint8_t req[HTTP_REQ_SIZE];
    char wire[2048];
    uint64_t f;

    f = parse("GET / HTTP/1.1\r\nHost: example.com\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_GET);
    CHECK_FLAG(f, V_11);
    CHECK_FLAG(f, F_KEEPALIVE);
    CHECK_FLAG(f, F_HAS_HOST);
    CHECK_FLAG(f, F_PATH_ROOT);
    CHECK(get16(req, REQ_OFF_HEADERS_OFF) == 16);
    CHECK(get16(req, REQ_OFF_URI_LEN) == 1);
    CHECK(memcmp(wire + get16(req, REQ_OFF_URI_OFF), "/", 1) == 0);
    CHECK(get16(req, REQ_OFF_HOST_LEN) == 11);
    CHECK(memcmp(wire + get16(req, REQ_OFF_HOST_OFF), "example.com", 11) == 0);

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_POST);

    f = parse("PUT /x HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_PUT);

    f = parse("DELETE /x HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_DELETE);

    f = parse("HEAD /x HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_HEAD);

    f = parse("OPTIONS /x HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_OPTIONS);

    f = parse("PATCH /x HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, M_PATCH);

    f = parse("BREW /pot HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK(((f & 0xFF) == 0)); /* no known method bit */
}

static void test_query_and_paths(void) {
    uint8_t req[HTTP_REQ_SIZE];
    char wire[2048];
    uint64_t f;

    f = parse("GET /api/users?x=1&y=2 HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_PATH_API);
    CHECK_FLAG(f, F_HAS_QUERY);
    CHECK(get16(req, REQ_OFF_URI_LEN) == 10);   /* "/api/users" */
    CHECK(get16(req, REQ_OFF_QUERY_LEN) == 7);  /* "x=1&y=2" */
    CHECK(memcmp(wire + get16(req, REQ_OFF_QUERY_OFF), "x=1&y=2", 7) == 0);

    f = parse("GET /static/app.js HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_PATH_STATIC);

    f = parse("GET /etc/hostname HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_NOFLAG(f, F_PATH_ROOT);
    CHECK_NOFLAG(f, F_PATH_API);
    CHECK_NOFLAG(f, F_PATH_STATIC);
    CHECK(get16(req, REQ_OFF_URI_LEN) == 13);
}

static void test_body_and_content_type(void) {
    uint8_t req[HTTP_REQ_SIZE];
    char wire[2048];
    uint64_t f;

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello",
              req, wire);
    CHECK_FLAG(f, F_HAS_BODY);
    CHECK(get32(req, REQ_OFF_BODY_LEN) == 5);
    CHECK(memcmp(wire + get16(req, REQ_OFF_BODY_OFF), "hello", 5) == 0);

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\nContent-Type: application/json\r\n"
              "Content-Length: 2\r\n\r\n{}", req, wire);
    CHECK_FLAG(f, F_HAS_CT);
    CHECK_FLAG(f, F_CT_JSON);
    CHECK_NOFLAG(f, F_CT_TEXT);

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\n"
              "Content-Type: application/x-www-form-urlencoded\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_CT_URLENCODED);

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\n"
              "Content-Type: multipart/form-data; boundary=x\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_CT_MULTIPART);

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\n"
              "Content-Type: application/octet-stream\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_CT_OCTET);

    f = parse("POST /x HTTP/1.1\r\nHost: h\r\n"
              "Content-Type: text/html; charset=utf-8\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_CT_TEXT);
}

static void test_accept_negotiation(void) {
    uint8_t req[HTTP_REQ_SIZE];
    char wire[2048];
    uint64_t f;

    f = parse("GET / HTTP/1.1\r\nHost: h\r\nAccept: application/json\r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_HAS_ACCEPT);
    CHECK_FLAG(f, F_ACCEPT_JSON);
    CHECK_NOFLAG(f, F_ACCEPT_HTML);

    f = parse("GET / HTTP/1.1\r\nHost: h\r\nAccept: text/html\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ACCEPT_HTML);
    CHECK_NOFLAG(f, F_ACCEPT_JSON);

    f = parse("GET / HTTP/1.1\r\nHost: h\r\n"
              "Accept-Encoding: gzip, deflate, br, zstd\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_GZIP);
    CHECK_FLAG(f, F_BR);
    CHECK_FLAG(f, F_ZSTD);

    f = parse("GET / HTTP/1.1\r\nHost: h\r\nAccept-Encoding: identity\r\n\r\n",
              req, wire);
    CHECK_NOFLAG(f, F_GZIP);
    CHECK_NOFLAG(f, F_BR);
    CHECK_NOFLAG(f, F_ZSTD);

    /* "Accept-Ranges" must not be mistaken for Accept-Encoding */
    f = parse("GET / HTTP/1.1\r\nHost: h\r\nAccept-Ranges: bytes\r\n\r\n",
              req, wire);
    CHECK_NOFLAG(f, F_HAS_ACCEPT);
    CHECK_NOFLAG(f, F_GZIP);
}

static void test_security(void) {
    uint8_t req[HTTP_REQ_SIZE];
    char wire[2048];
    uint64_t f;

    f = parse("GET /../../etc/passwd HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_BAD_URI);

    f = parse("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_MULTI_HOST);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 4\r\n"
              "Transfer-Encoding: chunked\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_SMUGGLING);
    CHECK_FLAG(f, F_ERR_UNSUPPORTED_TE);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 5000\r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_ERR_BODY_LARGE);

    /* Framing headers are case-insensitive and must match exactly. */
    f = parse("POST /x HTTP/1.1\r\nhOsT: h\r\ncOnTeNt-LeNgTh: 5\r\n\r\nhello",
              req, wire);
    CHECK_FLAG(f, F_HAS_HOST);
    CHECK_FLAG(f, F_HAS_BODY);
    CHECK_NOFLAG(f, F_ERR_BAD_LENGTH);
    CHECK_NOFLAG(f, F_ERR_SMUGGLING);
    CHECK(get32(req, REQ_OFF_BODY_LEN) == 5);

    f = parse("GET / HTTP/1.1\r\nhOsT: h\r\ncOnNeCtIoN: CLOSE\r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_HAS_HOST);
    CHECK_FLAG(f, F_CLOSE);

    f = parse("GET / HTTP/1.1\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_NO_HOST);
    CHECK(get16(req, REQ_OFF_HEADERS_OFF) == 16);

    f = parse("GET / HTTP/1.1\r\nHost:\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_NO_HOST);

    f = parse("GET / HTTP/1.0\r\n\r\n", req, wire);
    CHECK_NOFLAG(f, F_ERR_NO_HOST);

    f = parse("GET relative HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_BAD_URI);

    f = parse("GET /bad\x01 HTTP/1.1\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_BAD_URI);

    f = parse("GET / HTTP/1.1 x\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_BAD_VERSION);

    f = parse("GET / HTTP/1.1\r\nHost: h\r\nX-Test: a\x01b\r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_ERR_INVALID_CHR);

    f = parse("GET / HTTP/1.1\r\nHost: h\r\nUser-Agent: a\tb\r\n\r\n",
              req, wire);
    CHECK_NOFLAG(f, F_ERR_INVALID_CHR);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 5 \r\n\r\nhello",
              req, wire);
    CHECK_FLAG(f, F_HAS_BODY);
    CHECK_NOFLAG(f, F_ERR_BAD_LENGTH);
    CHECK(get32(req, REQ_OFF_BODY_LEN) == 5);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n"
              "Content-Length: 5\r\n\r\nhello", req, wire);
    CHECK_FLAG(f, F_ERR_SMUGGLING);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: nope\r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_ERR_BAD_LENGTH);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: \r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_ERR_BAD_LENGTH);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 5x\r\n\r\nhello",
              req, wire);
    CHECK_FLAG(f, F_ERR_BAD_LENGTH);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nContent-Lengthx: 5\r\n\r\nhello",
              req, wire);
    CHECK_NOFLAG(f, F_HAS_BODY);
    CHECK_NOFLAG(f, F_ERR_BAD_LENGTH);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\n"
              "tRaNsFeR-eNcOdInG: ChUnKeD\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_UNSUPPORTED_TE);
    CHECK_NOFLAG(f, F_ERR_SMUGGLING);

    f = parse("POST / HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: gzip\r\n\r\n",
              req, wire);
    CHECK_FLAG(f, F_ERR_UNSUPPORTED_TE);

    f = parse("GET / HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_CLOSE);
    CHECK_NOFLAG(f, F_KEEPALIVE);

    f = parse("GET / HTTP/1.0\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, V_10);
    CHECK_NOFLAG(f, V_11);
    CHECK_NOFLAG(f, F_KEEPALIVE);

    f = parse("GET / HTTP/9.9\r\nHost: h\r\n\r\n", req, wire);
    CHECK_FLAG(f, F_ERR_BAD_VERSION);
}

int main(void) {
    printf("uhttp parser tests\n");

    test_methods_and_uri();
    test_query_and_paths();
    test_body_and_content_type();
    test_accept_negotiation();
    test_security();

    printf("  %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
