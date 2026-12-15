/*
 * loadgen.c - epoll-based HTTP/1.1 load generator for the uhttp benchmarks.
 *
 * Drives keep-alive or closed-connection traffic and reports throughput,
 * full latency percentiles, server CPU time and RSS (by scanning /proc for
 * every process in the server's process group), and the client's own CPU time.
 *
 * JSON goes to stdout; the human summary goes to stderr, so the runner can
 * capture stdout while still showing a readable progress line.
 *
 * Build:
 *   gcc -O2 -Wall -Wextra -pthread -o build/loadgen loadgen.c -lm
 */

#define _GNU_SOURCE

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define RBUF_SIZE (64 * 1024)
#define REQ_SIZE (8 * 1024)
#define MAX_EVENTS 128

typedef enum { MODE_KEEPALIVE = 0, MODE_CLOSE = 1 } conn_mode_t;

typedef enum { ST_CONNECTING = 0, ST_SENDING, ST_READING } conn_state_t;

typedef struct {
    const char *host;
    int port;
    const char *path;
    double duration;
    double warmup;
    int connections;
    int pipeline;
    conn_mode_t mode;
    int server_pgid;
} config_t;

typedef struct {
    int fd;
    conn_state_t state;
    char req[REQ_SIZE];
    size_t req_len;
    size_t req_sent;
    char rbuf[RBUF_SIZE];
    size_t rlen;
    size_t rpos;
    uint64_t req_start_ns;
    int pending;
    int close_after;
} conn_t;

typedef struct {
    volatile int stop;
    int pgid;
    uint64_t user_start, sys_start;
    uint64_t user_end, sys_end;
    long rss_peak_kb;
} sampler_t;

static config_t g_cfg;
static conn_t *g_conns;
static int g_epfd = -1;
static size_t g_req_one;
static int g_measuring;
static uint64_t g_measure_start_ns;
static uint64_t g_measure_end_ns;

static uint64_t *g_lat;
static size_t g_nlat;
static size_t g_cap_lat;
static uint64_t g_requests;
static uint64_t g_errors;
static uint64_t g_bytes;

static long g_rss_idle_kb;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void die(const char *msg) {
    perror(msg);
    exit(2);
}

static int contains_ci(const char *hay, size_t n, const char *needle) {
    size_t m = strlen(needle);
    if (m == 0 || n < m) return 0;
    for (size_t i = 0; i + m <= n; i++) {
        if (strncasecmp(hay + i, needle, m) == 0) return 1;
    }
    return 0;
}

static void record_latency(uint64_t ns) {
    if (g_nlat == g_cap_lat) {
        size_t cap = g_cap_lat ? g_cap_lat * 2 : 65536;
        uint64_t *p = realloc(g_lat, cap * sizeof(*p));
        if (!p) die("realloc");
        g_lat = p;
        g_cap_lat = cap;
    }
    g_lat[g_nlat++] = ns;
}

static void reset_stats(void) {
    g_nlat = 0;
    g_requests = 0;
    g_errors = 0;
    g_bytes = 0;
}

static void client_cpu(uint64_t *user_us, uint64_t *sys_us) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        *user_us = (uint64_t)ru.ru_utime.tv_sec * 1000000ull +
                   (uint64_t)ru.ru_utime.tv_usec;
        *sys_us = (uint64_t)ru.ru_stime.tv_sec * 1000000ull +
                  (uint64_t)ru.ru_stime.tv_usec;
    }
}

static void sample_server(int pgid, uint64_t *user_ticks, uint64_t *sys_ticks,
                          long *rss_kb) {
    *user_ticks = 0;
    *sys_ticks = 0;
    if (rss_kb) *rss_kb = 0;

    DIR *dir = opendir("/proc");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char path[300];
        snprintf(path, sizeof path, "/proc/%s/stat", de->d_name);
        FILE *fh = fopen(path, "r");
        if (!fh) continue;
        char buf[4096];
        if (!fgets(buf, sizeof buf, fh)) {
            fclose(fh);
            continue;
        }
        fclose(fh);

        char *close_paren = strrchr(buf, ')');
        if (!close_paren) continue;
        char *p = close_paren + 2;

        char *save = NULL;
        char *tok[32];
        int n = 0;
        for (char *t = strtok_r(p, " ", &save); t && n < 32;
             t = strtok_r(NULL, " ", &save)) {
            tok[n++] = t;
        }
        if (n < 13) continue;
        if (atoi(tok[2]) != pgid) continue;

        *user_ticks += strtoull(tok[11], NULL, 10);
        *sys_ticks += strtoull(tok[12], NULL, 10);

        if (rss_kb) {
            char statm_path[300];
            snprintf(statm_path, sizeof statm_path, "/proc/%s/statm",
                     de->d_name);
            FILE *mf = fopen(statm_path, "r");
            if (mf) {
                unsigned long size = 0, resident = 0;
                if (fscanf(mf, "%lu %lu", &size, &resident) == 2) {
                    *rss_kb += (long)(resident *
                                     (unsigned long)sysconf(_SC_PAGESIZE) /
                                     1024);
                }
                fclose(mf);
            }
        }
    }
    closedir(dir);
}

static void group_shape(int pgid, int *procs, int *threads) {
    *procs = 0;
    *threads = 0;
    DIR *dir = opendir("/proc");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char path[300];
        snprintf(path, sizeof path, "/proc/%s/stat", de->d_name);
        FILE *fh = fopen(path, "r");
        if (!fh) continue;
        char buf[4096];
        if (!fgets(buf, sizeof buf, fh)) {
            fclose(fh);
            continue;
        }
        fclose(fh);
        char *close_paren = strrchr(buf, ')');
        if (!close_paren) continue;
        char *save = NULL;
        char *tok[32];
        int n = 0;
        for (char *t = strtok_r(close_paren + 2, " ", &save); t && n < 32;
             t = strtok_r(NULL, " ", &save)) {
            tok[n++] = t;
        }
        if (n < 3 || atoi(tok[2]) != pgid) continue;
        (*procs)++;
        char status_path[300];
        snprintf(status_path, sizeof status_path, "/proc/%s/status", de->d_name);
        FILE *sf = fopen(status_path, "r");
        if (!sf) continue;
        char line[256];
        while (fgets(line, sizeof line, sf)) {
            if (strncmp(line, "Threads:", 8) == 0) {
                *threads += atoi(line + 8);
                break;
            }
        }
        fclose(sf);
    }
    closedir(dir);
}

static void *sampler_main(void *arg) {
    sampler_t *s = (sampler_t *)arg;
    uint64_t user, sys;
    sample_server(s->pgid, &user, &sys, NULL);
    s->user_start = user;
    s->sys_start = sys;
    s->rss_peak_kb = 0;
    while (!s->stop) {
        uint64_t u, y;
        long rss = 0;
        sample_server(s->pgid, &u, &y, &rss);
        if (rss > s->rss_peak_kb) s->rss_peak_kb = rss;
        usleep(50000);
    }
    sample_server(s->pgid, &user, &sys, NULL);
    s->user_end = user;
    s->sys_end = sys;
    return NULL;
}

static int wait_for_port(void) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)g_cfg.port);
    if (inet_pton(AF_INET, g_cfg.host, &sa.sin_addr) != 1) {
        fprintf(stderr, "loadgen: bad host %s\n", g_cfg.host);
        return -1;
    }
    for (int i = 0; i < 200; i++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            int rc = connect(fd, (struct sockaddr *)&sa, sizeof sa);
            close(fd);
            if (rc == 0) return 0;
        }
        usleep(50000);
    }
    return -1;
}

static size_t build_request(char *buf, size_t cap) {
    const char *conn = g_cfg.mode == MODE_CLOSE ? "close" : "keep-alive";
    int n = snprintf(buf, cap,
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s:%d\r\n"
                     "Accept: */*\r\n"
                     "Connection: %s\r\n"
                     "\r\n",
                     g_cfg.path, g_cfg.host, g_cfg.port, conn);
    if (n < 0 || (size_t)n >= cap) return 0;
    return (size_t)n;
}

static int ctl_conn(conn_t *c, uint32_t extra) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof ev);
    ev.events = EPOLLIN | EPOLLRDHUP | extra;
    ev.data.ptr = c;
    return epoll_ctl(g_epfd, EPOLL_CTL_MOD, c->fd, &ev);
}

static int add_conn(conn_t *c) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof ev);
    ev.events = EPOLLIN | EPOLLRDHUP | EPOLLOUT;
    ev.data.ptr = c;
    return epoll_ctl(g_epfd, EPOLL_CTL_ADD, c->fd, &ev);
}

static void set_want_write(conn_t *c, int on) {
    ctl_conn(c, on ? EPOLLOUT : 0);
}

static int open_conn(conn_t *c) {
    c->fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (c->fd < 0) return -1;

    int one = 1;
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    if (g_cfg.mode == MODE_CLOSE) {
        struct linger lg = {.l_onoff = 1, .l_linger = 0};
        setsockopt(c->fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
    }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)g_cfg.port);
    if (inet_pton(AF_INET, g_cfg.host, &sa.sin_addr) != 1) {
        close(c->fd);
        c->fd = -1;
        return -1;
    }

    c->state = ST_CONNECTING;
    c->req_sent = 0;
    c->rlen = 0;
    c->rpos = 0;
    c->req_start_ns = 0;
    c->pending = g_cfg.pipeline;
    c->close_after = 0;

    int rc = connect(c->fd, (struct sockaddr *)&sa, sizeof sa);
    if (rc == 0) {
        c->state = ST_SENDING;
    } else if (errno != EINPROGRESS) {
        close(c->fd);
        c->fd = -1;
        return -1;
    }

    if (add_conn(c) != 0) {
        close(c->fd);
        c->fd = -1;
        return -1;
    }
    return 0;
}

static void close_conn(conn_t *c) {
    if (c->fd >= 0) {
        epoll_ctl(g_epfd, EPOLL_CTL_DEL, c->fd, NULL);
        close(c->fd);
        c->fd = -1;
    }
}

enum err_reason { E_SEND, E_EOF, E_RECV, E_PARSE, E_HTTP, E_EPOLL, E_CONN, E_INIT, E_REASON_MAX };
static const char *g_err_names[E_REASON_MAX] = {"send","eof","recv","parse","http","epoll","reconnect","init"};
static uint64_t g_err_by_reason[E_REASON_MAX];
static void count_error(enum err_reason r) { g_errors++; if (r < E_REASON_MAX) g_err_by_reason[r]++; }

static void conn_send(conn_t *c) {
    while (c->req_sent < c->req_len) {
        ssize_t n = send(c->fd, c->req + c->req_sent, c->req_len - c->req_sent,
                         MSG_NOSIGNAL);
        if (n > 0) {
            c->req_sent += (size_t)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        } else {
            count_error(E_SEND);
            close_conn(c);
            return;
        }
    }
    c->req_start_ns = now_ns();
    c->state = ST_READING;
    set_want_write(c, 0);
}

static void start_next_batch(conn_t *c) {
    if (g_cfg.mode == MODE_CLOSE || c->close_after) {
        close_conn(c);
        if (open_conn(c) != 0) {
            count_error(E_CONN);
            c->fd = -1;
        }
        return;
    }
    c->req_sent = 0;
    c->pending = g_cfg.pipeline;
    c->state = ST_SENDING;
    set_want_write(c, 1);
    conn_send(c);
}

static int parse_response(conn_t *c, size_t *consumed, int *status) {
    size_t avail = c->rlen - c->rpos;
    if (avail < 12) return 0;
    char *p = c->rbuf + c->rpos;
    char *hdr_end = memmem(p, avail, "\r\n\r\n", 4);
    if (!hdr_end) return 0;

    int st = 0;
    if (sscanf(p, "HTTP/%*s %d", &st) != 1) return -1;

    size_t header_bytes = (size_t)(hdr_end - p) + 4;
    long clen = -1;
    int chunked = 0;
    int close_after = 0;

    char *header_end = hdr_end + 4;
    char *line = p;
    while (line < header_end) {
        char *next = memchr(line, '\n', (size_t)(header_end - line));
        if (!next) break;
        size_t linelen = (size_t)(next - line);
        if (linelen <= 2) break;
        if (linelen > 15 && strncasecmp(line, "Content-Length:", 15) == 0) {
            clen = strtol(line + 15, NULL, 10);
        } else if (linelen > 18 &&
                   strncasecmp(line, "Transfer-Encoding:", 18) == 0 &&
                   contains_ci(line, linelen, "chunked")) {
            chunked = 1;
        } else if (linelen > 11 &&
                   strncasecmp(line, "Connection:", 11) == 0 &&
                   contains_ci(line, linelen, "close")) {
            close_after = 1;
        }
        line = next + 1;
    }

    size_t total = header_bytes;
    if (chunked) {
        size_t pos = header_bytes;
        for (;;) {
            if (avail < pos + 2) return 0;
            char *eol = memmem(p + pos, avail - pos, "\r\n", 2);
            if (!eol) return 0;
            size_t sz = (size_t)strtoul(p + pos, NULL, 16);
            pos = (size_t)(eol - p) + 2;
            if (sz == 0) {
                if (avail < pos + 2) return 0;
                if (p[pos] == '\r' && p[pos + 1] == '\n') {
                    pos += 2;
                } else {
                    char *te = memmem(p + pos, avail - pos, "\r\n\r\n", 4);
                    if (!te) return 0;
                    pos = (size_t)(te - p) + 4;
                }
                total = pos;
                break;
            }
            if (avail < pos + sz + 2) return 0;
            pos += sz;
            if (p[pos] != '\r' || p[pos + 1] != '\n') return -1;
            pos += 2;
        }
    } else if (clen >= 0) {
        total = header_bytes + (size_t)clen;
        if (avail < total) return 0;
    }

    *consumed = total;
    *status = st;
    c->close_after = close_after;
    return 1;
}

static void conn_on_readable(conn_t *c) {
    if (c->rpos == c->rlen) {
        c->rpos = 0;
        c->rlen = 0;
    } else if (c->rpos > 0 && c->rpos > RBUF_SIZE / 2) {
        memmove(c->rbuf, c->rbuf + c->rpos, c->rlen - c->rpos);
        c->rlen -= c->rpos;
        c->rpos = 0;
    }

    ssize_t n = recv(c->fd, c->rbuf + c->rlen, RBUF_SIZE - c->rlen, 0);
    if (n > 0) {
        c->rlen += (size_t)n;
        int quickack = 1;
        setsockopt(c->fd, IPPROTO_TCP, TCP_QUICKACK, &quickack,
                   sizeof quickack);
    } else if (n == 0) {
        if (c->state == ST_READING && c->pending > 0) count_error(E_EOF);
        close_conn(c);
        return;
    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return;
    } else {
        count_error(E_RECV);
        close_conn(c);
        return;
    }

    for (;;) {
        size_t consumed = 0;
        int status = 0;
        int rc = parse_response(c, &consumed, &status);
        if (rc < 0) {
            if (getenv("LOADGEN_DEBUG")) {
                size_t a = c->rlen - c->rpos;
                fprintf(stderr, "loadgen: parse fail rpos=%zu rlen=%zu: %.*s\n",
                        c->rpos, c->rlen, (int)(a < 160 ? a : 160),
                        c->rbuf + c->rpos);
            }
            count_error(E_PARSE);
            close_conn(c);
            return;
        }
        if (rc == 0) return;

        c->rpos += consumed;
        c->pending--;
        if (g_measuring) {
            uint64_t lat = now_ns() - c->req_start_ns;
            record_latency(lat);
            if (status >= 200 && status < 300) {
                g_requests++;
            } else {
                g_errors++;
            }
            g_bytes += consumed;
        } else if (status < 200 || status >= 300) {
            g_errors++;
        }

        if (c->pending <= 0) {
            start_next_batch(c);
            return;
        }
        if (c->rpos >= c->rlen) return;
    }
}

static int cmp_lat(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static double pct_ms(const uint64_t *sorted, size_t n, double p) {
    if (n == 0) return 0.0;
    size_t idx = (size_t)(p / 100.0 * (double)n);
    if (idx >= n) idx = n - 1;
    return (double)sorted[idx] / 1000000.0;
}

static void usage(FILE *out) {
    fprintf(out,
            "usage: loadgen [options]\n"
            "  -H, --host HOST        server host (default 127.0.0.1)\n"
            "  -p, --port PORT        server port (required)\n"
            "  -u, --path PATH        request path (default /)\n"
            "  -d, --duration SEC     measured seconds (default 5)\n"
            "  -w, --warmup SEC       warmup seconds (default 1)\n"
            "  -c, --connections N    concurrent connections (default 32)\n"
            "  -m, --mode MODE        keepalive|close (default keepalive)\n"
            "  -P, --pipeline N       requests per batch (default 1)\n"
            "      --server-pgid PGID sample /proc for this process group\n"
            "      --json             JSON to stdout (default)\n"
            "  -h, --help             this help\n");
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    const char *path = "/";
    int port = 0;
    double duration = 5.0;
    double warmup = 1.0;
    int connections = 32;
    int pipeline = 1;
    conn_mode_t mode = MODE_KEEPALIVE;
    int pgid = 0;

    static const struct option opts[] = {
        {"host", required_argument, NULL, 'H'},
        {"port", required_argument, NULL, 'p'},
        {"path", required_argument, NULL, 'u'},
        {"duration", required_argument, NULL, 'd'},
        {"warmup", required_argument, NULL, 'w'},
        {"connections", required_argument, NULL, 'c'},
        {"mode", required_argument, NULL, 'm'},
        {"pipeline", required_argument, NULL, 'P'},
        {"server-pgid", required_argument, NULL, 1000},
        {"json", no_argument, NULL, 1001},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0},
    };

    int ch;
    while ((ch = getopt_long(argc, argv, "H:p:u:d:w:c:m:P:h", opts, NULL)) != -1) {
        switch (ch) {
        case 'H': host = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'u': path = optarg; break;
        case 'd': duration = atof(optarg); break;
        case 'w': warmup = atof(optarg); break;
        case 'c': connections = atoi(optarg); break;
        case 'm':
            if (strcmp(optarg, "close") == 0) mode = MODE_CLOSE;
            else if (strcmp(optarg, "keepalive") == 0) mode = MODE_KEEPALIVE;
            else {
                fprintf(stderr, "loadgen: bad mode %s\n", optarg);
                return 2;
            }
            break;
        case 'P': pipeline = atoi(optarg); break;
        case 1000: pgid = atoi(optarg); break;
        case 1001: break;
        case 'h': usage(stdout); return 0;
        default: usage(stderr); return 2;
        }
    }

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "loadgen: --port is required\n");
        return 2;
    }
    if (connections <= 0) connections = 1;
    if (pipeline <= 0) pipeline = 1;
    if (duration <= 0) duration = 1;
    if (warmup < 0) warmup = 0;

    signal(SIGPIPE, SIG_IGN);

    g_cfg.host = host;
    g_cfg.port = port;
    g_cfg.path = path;
    g_cfg.duration = duration;
    g_cfg.warmup = warmup;
    g_cfg.connections = connections;
    g_cfg.pipeline = pipeline;
    g_cfg.mode = mode;
    g_cfg.server_pgid = pgid;

    char one[REQ_SIZE];
    g_req_one = build_request(one, sizeof one);
    if (g_req_one == 0) {
        fprintf(stderr, "loadgen: request too large\n");
        return 2;
    }

    if (wait_for_port() != 0) {
        fprintf(stderr, "loadgen: %s:%d did not accept connections\n", host,
                port);
        return 1;
    }

    if (pgid > 0) {
        uint64_t user, sys;
        long rss = 0;
        sample_server(pgid, &user, &sys, &rss);
        g_rss_idle_kb = rss;
    }

    g_conns = calloc((size_t)connections, sizeof(*g_conns));
    if (!g_conns) die("calloc");
    for (int i = 0; i < connections; i++) g_conns[i].fd = -1;

    g_epfd = epoll_create1(0);
    if (g_epfd < 0) die("epoll_create1");

    for (int i = 0; i < connections; i++) {
        conn_t *c = &g_conns[i];
        c->fd = -1;
        c->req_len = g_req_one * (size_t)pipeline;
        if (c->req_len > sizeof c->req) {
            fprintf(stderr, "loadgen: pipelined request too large\n");
            return 2;
        }
        for (int j = 0; j < pipeline; j++) {
            memcpy(c->req + (size_t)j * g_req_one, one, g_req_one);
        }
        c->pending = pipeline;
        if (open_conn(c) != 0) {
            count_error(E_INIT);
            c->fd = -1;
        }
    }

    sampler_t sampler;
    memset(&sampler, 0, sizeof sampler);
    sampler.pgid = pgid;
    pthread_t sampler_thread;
    int sampler_started = 0;

    uint64_t client_u0, client_s0, client_u1, client_s1;
    client_cpu(&client_u0, &client_s0);

    uint64_t start = now_ns();
    uint64_t warmup_end = start + (uint64_t)(warmup * 1e9);
    uint64_t end = warmup_end + (uint64_t)(duration * 1e9);
    struct epoll_event events[MAX_EVENTS];

    while (1) {
        uint64_t now = now_ns();
        if (!g_measuring && now >= warmup_end) {
            reset_stats();
            g_measuring = 1;
            g_measure_start_ns = now;
            if (pgid > 0) {
                if (pthread_create(&sampler_thread, NULL, sampler_main,
                                   &sampler) == 0) {
                    sampler_started = 1;
                }
            }
        }
        if (now >= end) break;

        int n = epoll_wait(g_epfd, events, MAX_EVENTS, 50);
        if (n < 0) {
            if (errno == EINTR) continue;
            die("epoll_wait");
        }

        for (int i = 0; i < n; i++) {
            conn_t *c = (conn_t *)events[i].data.ptr;
            uint32_t ev = events[i].events;
            if (c->fd < 0) continue;

            if (ev & (EPOLLERR | EPOLLHUP)) {
                count_error(E_EPOLL);
                close_conn(c);
                continue;
            }
            if (ev & EPOLLOUT) {
                if (c->state == ST_CONNECTING) {
                    int err = 0;
                    socklen_t len = sizeof err;
                    if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &len) !=
                            0 ||
                        err != 0) {
                        count_error(E_EPOLL);
                        close_conn(c);
                        continue;
                    }
                    c->state = ST_SENDING;
                }
                if (c->state == ST_SENDING) conn_send(c);
            }
            if (c->fd >= 0 && (ev & (EPOLLIN | EPOLLRDHUP))) {
                conn_on_readable(c);
            }
        }

        for (int i = 0; i < connections; i++) {
            conn_t *c = &g_conns[i];
            if (c->fd < 0) {
                if (open_conn(c) != 0) {
                    count_error(E_SEND);
                    usleep(1000);
                }
            }
        }
    }

    g_measure_end_ns = now_ns();
    if (sampler_started) {
        sampler.stop = 1;
        pthread_join(sampler_thread, NULL);
    }
    client_cpu(&client_u1, &client_s1);

    for (int i = 0; i < connections; i++) close_conn(&g_conns[i]);

    double measured = (double)(g_measure_end_ns - g_measure_start_ns) / 1e9;
    if (measured <= 0) measured = duration;

    if (g_nlat > 1) qsort(g_lat, g_nlat, sizeof(*g_lat), cmp_lat);

    double sum = 0.0;
    for (size_t i = 0; i < g_nlat; i++) sum += (double)g_lat[i];
    double avg = g_nlat ? sum / (double)g_nlat : 0.0;
    double var = 0.0;
    for (size_t i = 0; i < g_nlat; i++) {
        double d = (double)g_lat[i] - avg;
        var += d * d;
    }
    double stddev = g_nlat > 1 ? sqrt(var / (double)(g_nlat - 1)) : 0.0;

    int procs = 0, threads = 0;
    if (pgid > 0) group_shape(pgid, &procs, &threads);

    double rps = (double)g_requests / measured;
    long hz = sysconf(_SC_CLK_TCK);
    double cpu_user = sampler_started
                          ? (double)(sampler.user_end - sampler.user_start) /
                                (double)hz
                          : 0.0;
    double cpu_sys = sampler_started
                         ? (double)(sampler.sys_end - sampler.sys_start) /
                               (double)hz
                         : 0.0;
    double client_user = (double)(client_u1 - client_u0) / 1e6;
    double client_sys = (double)(client_s1 - client_s0) / 1e6;

    printf("{\n");
    printf("  \"requests\": %llu,\n", (unsigned long long)g_requests);
    printf("  \"errors\": %llu,\n", (unsigned long long)g_errors);
    printf("  \"requests_per_sec\": %.2f,\n", rps);
    printf("  \"duration_s\": %.3f,\n", measured);
    printf("  \"bytes\": %llu,\n", (unsigned long long)g_bytes);
    printf("  \"connections\": %d,\n", connections);
    printf("  \"pipeline\": %d,\n", pipeline);
    printf("  \"mode\": \"%s\",\n", mode == MODE_CLOSE ? "close" : "keepalive");
    printf("  \"latency_avg_ms\": %.3f,\n", avg / 1e6);
    printf("  \"latency_min_ms\": %.3f,\n",
           g_nlat ? (double)g_lat[0] / 1e6 : 0.0);
    printf("  \"latency_p50_ms\": %.3f,\n", pct_ms(g_lat, g_nlat, 50.0));
    printf("  \"latency_p90_ms\": %.3f,\n", pct_ms(g_lat, g_nlat, 90.0));
    printf("  \"latency_p95_ms\": %.3f,\n", pct_ms(g_lat, g_nlat, 95.0));
    printf("  \"latency_p99_ms\": %.3f,\n", pct_ms(g_lat, g_nlat, 99.0));
    printf("  \"latency_p999_ms\": %.3f,\n", pct_ms(g_lat, g_nlat, 99.9));
    printf("  \"latency_max_ms\": %.3f,\n",
           g_nlat ? (double)g_lat[g_nlat - 1] / 1e6 : 0.0);
    printf("  \"latency_stddev_ms\": %.3f,\n", stddev / 1e6);
    printf("  \"server_cpu_user_s\": %.3f,\n", cpu_user);
    printf("  \"server_cpu_sys_s\": %.3f,\n", cpu_sys);
    printf("  \"server_cpu_total_s\": %.3f,\n", cpu_user + cpu_sys);
    printf("  \"client_cpu_s\": %.3f,\n", client_user + client_sys);
    printf("  \"rss_idle_kb\": %ld,\n", g_rss_idle_kb);
    printf("  \"rss_peak_kb\": %ld,\n", sampler.rss_peak_kb);
    printf("  \"threads\": %d,\n", threads);
    printf("  \"procs\": %d\n", procs);
    printf("}\n");

    fprintf(stderr,
            "loadgen: %llu req in %.2fs | %.0f req/s | p50 %.3f p90 %.3f "
            "p95 %.3f p99 %.3f ms | %llu errors\n",
            (unsigned long long)g_requests, measured, rps,
            pct_ms(g_lat, g_nlat, 50.0), pct_ms(g_lat, g_nlat, 90.0),
            pct_ms(g_lat, g_nlat, 95.0), pct_ms(g_lat, g_nlat, 99.0),
            (unsigned long long)g_errors);
    if (pgid > 0) {
        fprintf(stderr,
                "loadgen: server cpu %.2fs | rss idle %ld kB peak %ld kB\n",
                cpu_user + cpu_sys, g_rss_idle_kb, sampler.rss_peak_kb);
    }
    if (getenv("LOADGEN_DEBUG")) {
        for (int i = 0; i < E_REASON_MAX; i++)
            fprintf(stderr, "loadgen: errors[%s]=%llu\n", g_err_names[i],
                    (unsigned long long)g_err_by_reason[i]);
    }

    return 0;
}
