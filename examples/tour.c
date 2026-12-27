/*
 * examples/tour.c - the "how far can this go" tour for uhttp.
 *
 * It shows the whole ergonomic surface in one runnable file:
 *
 *   - a static route table with a real middleware chain
 *   - per-request scratch state shared across handlers
 *   - staging a response and letting a later handler replace it
 *   - explicit uhttp_flush() versus the default asynchronous staged send
 *   - typed request accessors, uhttp_header() and duplicate detection
 *   - uhttp_reply_headers() with validated custom response headers
 *   - per-worker governors over uhttp_stats
 *   - pause / resume / graceful stop / immediate stop lifecycle commands
 *
 * Design notes, for cross-engine comparison:
 *
 *   No runtime. The server is one static x86-64 object plus a header; there is
 *   no libc dependency inside the engine, no epoll descriptor, no thread pool
 *   and no allocator on the request path.
 *
 *   One hook shape. A handler is `(const uhttp_request *, uhttp_response *)`.
 *   Chains are just routes in order; returning UHTTP_CONTINUE passes the
 *   request and the staged response to the next matching handler. That is the
 *   whole middleware story, and it composes with the scratchpad naturally.
 *
 *   The kernel already knows the socket is ready. io_uring completions carry
 *   `op | slot << 8`; the worker dispatches a fixed table. There is no
 *   readiness query and no reactor callback soup.
 *
 *   Policy is cheap by default. A request carries a 64-bit flag word with
 *   method, version, header presence and security state already resolved, so
 *   handlers read bits instead of re-parsing strings. Cross-worker policy is
 *   coordinated through one process-shared control page that workers only
 *   touch at safe boundaries.
 *
 *   Ergonomic lifecycle. `uhttp_pause`, `uhttp_resume` and `uhttp_stop` are
 *   ordinary calls available from handlers and governors. No signals to wire
 *   up, no global runloop object to own, no lifetime ceremony.
 *
 * Run:
 *   ./examples/tour 8080
 *
 * Then:
 *   curl -i http://127.0.0.1:8080/
 *   curl -i http://127.0.0.1:8080/inspect -H 'X-Tour: one'
 *   curl -i http://127.0.0.1:8080/inspect -H 'X-Tour: one' -H 'X-Tour: two'
 *   curl -i http://127.0.0.1:8080/rewrite/final
 *   curl -i http://127.0.0.1:8080/metrics
 *   curl -i -X POST --data-binary 'ping' http://127.0.0.1:8080/echo
 *   curl -i http://127.0.0.1:8080/admin/pause -H 'X-Tour-Token: let-me-in'
 *   curl -i http://127.0.0.1:8080/admin/resume -H 'X-Tour-Token: let-me-in'
 *   curl -i http://127.0.0.1:8080/admin/stop -H 'X-Tour-Token: let-me-in'
 *
 * Optional environment:
 *   UHTTP_TOUR_VERBOSE=1      log every governor callback to stderr
 *   UHTTP_TOUR_STOP_AFTER=N   graceful stop once a worker sees N requests
 */

#include "uhttp.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOUR_TOKEN "let-me-in"

static uint64_t g_seen;
static uint64_t g_governor_calls;
static uint64_t g_governor_pauses;
static uint64_t g_stop_after;
static int g_verbose;

static const char *request_id(const uhttp_request *req)
{
    const char *id = uhttp_scratch_str(req);
    return id && id[0] ? id : "-";
}

/*
 * Middleware: UHTTP_REQ_VALID is one load and one test, so the happy path stays
 * cheap. When it is false, uhttp_req_error() gives the exact code and
 * uhttp_req_error_status() the status to reply with. The assembly dispatcher
 * already rejects malformed framing before routing, so this is mainly useful
 * for C-level chains that want to surface the code themselves.
 */
static uhttp_action reject_invalid(const uhttp_request *req, uhttp_response *res)
{
    if (UHTTP_REQ_VALID(req))
        return UHTTP_CONTINUE;

    uhttp_request_error err = uhttp_req_error(req);
    char body[96];
    int n = snprintf(body, sizeof body, "invalid request: code %d\n", (int)err);
    if (n < 0 || (size_t)n >= sizeof body) {
        static const char generic[] = "invalid request\n";
        uhttp_reply(req, res, uhttp_req_error_status(err), NULL, generic,
                    sizeof generic - 1);
        return UHTTP_HANDLED;
    }
    uhttp_reply(req, res, uhttp_req_error_status(err), "text/plain", body,
                (size_t)n);
    return UHTTP_HANDLED;
}

/* Middleware: give every request an id in the shared scratchpad. */
static uhttp_action give_request_id(const uhttp_request *req,
                                    uhttp_response *res)
{
    (void)res;

    char *id = uhttp_scratch_str(req);
    if (!id)
        return UHTTP_CONTINUE;

    snprintf(id, UHTTP_SCRATCH_SIZE, "req-%llu",
             (unsigned long long)++g_seen);
    return UHTTP_CONTINUE;
}

/* Middleware: one gate for every /admin route. */
static uhttp_action admin_gate(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_under(req, "/admin"))
        return UHTTP_CONTINUE;

    size_t tlen = 0;
    const char *token = uhttp_header(req, "X-Tour-Token", &tlen);
    if (uhttp_header_ambiguous(token, tlen)) {
        static const char bad[] = "400 ambiguous X-Tour-Token\n";
        uhttp_reply(req, res, UHTTP_400_BAD_REQUEST, NULL, bad,
                    sizeof bad - 1);
        return UHTTP_HANDLED;
    }

    if (!UHTTP_HEADER_EQ(token, tlen, TOUR_TOKEN)) {
        static const char no[] = "401 missing or wrong X-Tour-Token\n";
        uhttp_reply(req, res, UHTTP_401_UNAUTHORIZED, NULL, no, sizeof no - 1);
        return UHTTP_HANDLED;
    }
    return UHTTP_CONTINUE;
}

static uhttp_action echo_handler(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/echo"))
        return UHTTP_CONTINUE;

    if (uhttp_method(req) != UHTTP_METHOD_POST) {
        static const char no[] = "405 POST only\n";
        uhttp_reply(req, res, UHTTP_405_METHOD_NOT_ALLOWED, NULL, no,
                    sizeof no - 1);
        return UHTTP_HANDLED;
    }

    size_t blen = 0;
    const char *body = uhttp_body(req, &blen);
    uhttp_reply(req, res, UHTTP_200_OK, "application/octet-stream", body, blen);
    return UHTTP_HANDLED;
}

static uhttp_action sync_handler(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/sync"))
        return UHTTP_CONTINUE;

    static const char body[] = "on the wire before the handler returned\n";
    if (uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body,
                    sizeof body - 1) == 0 &&
        uhttp_flush(req, res) == 0)
        return UHTTP_HANDLED;

    static const char err[] = "500 flush failed\n";
    uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                sizeof err - 1);
    return UHTTP_HANDLED;
}

/* First handler of the /rewrite chain stages an answer... */
static uhttp_action rewrite_first(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_under(req, "/rewrite"))
        return UHTTP_CONTINUE;

    static const char body[] = "staged by rewrite_first, not final\n";
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, sizeof body - 1);
    return UHTTP_CONTINUE;
}

/* ...and this later handler replaces it, proof that staging is cooperative. */
static uhttp_action rewrite_second(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/rewrite/final"))
        return UHTTP_CONTINUE;

    char body[160];
    int n = snprintf(body, sizeof body, "rewrite_second replaced the stage (%s)\n",
                     request_id(req));

    if (n < 0 || (size_t)n >= sizeof body) {
        static const char err[] = "500 rewrite overflow\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }

    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, (size_t)n);
    return UHTTP_HANDLED;
}

static uhttp_action inspect_handler(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/inspect"))
        return UHTTP_CONTINUE;

    size_t vlen = 0;
    const char *value = uhttp_header(req, "X-Tour", &vlen);
    char body[256];
    int n;

    if (uhttp_header_ambiguous(value, vlen)) {
        n = snprintf(body, sizeof body, "scratch=%s X-Tour=ambiguous\n",
                     request_id(req));
    } else if (uhttp_header_absent(value, vlen)) {
        n = snprintf(body, sizeof body, "scratch=%s X-Tour=absent\n",
                     request_id(req));
    } else {
        int shown = vlen > 80 ? 80 : (int)vlen;
        n = snprintf(body, sizeof body, "scratch=%s X-Tour=%.*s\n",
                     request_id(req), shown, value);
    }

    if (n < 0 || (size_t)n >= sizeof body) {
        static const char err[] = "500 inspect overflow\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }

    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, (size_t)n);
    return UHTTP_HANDLED;
}

static uhttp_action health_handler(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/health"))
        return UHTTP_CONTINUE;

    static const char body[] = "{\"status\":\"ok\"}\n";
    uhttp_reply(req, res, UHTTP_200_OK, "application/json", body,
                sizeof body - 1);
    return UHTTP_HANDLED;
}

static uhttp_action metrics_handler(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/metrics"))
        return UHTTP_CONTINUE;

    char body[256];
    int n = snprintf(body, sizeof body,
                     "{\"worker_requests\":%llu,\"governor_calls\":%llu,"
                     "\"governor_pauses\":%llu}\n",
                     (unsigned long long)g_seen,
                     (unsigned long long)g_governor_calls,
                     (unsigned long long)g_governor_pauses);

    if (n < 0 || (size_t)n >= sizeof body) {
        static const char err[] = "500 metrics overflow\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }

    uhttp_reply(req, res, UHTTP_200_OK, "application/json", body, (size_t)n);
    return UHTTP_HANDLED;
}

static uhttp_action admin_pause(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/admin/pause"))
        return UHTTP_CONTINUE;

    /* Exercise the whole lifecycle surface without parking the process: a
     * worker that actually parked could not accept its own resume over HTTP.
     * A governor would hold the pause and a control plane would resume it. */
    int rc[6];
    rc[0] = uhttp_pause(UHTTP_TARGET_CURRENT, UHTTP_CONTROL_IMMEDIATE);
    rc[1] = uhttp_resume(UHTTP_TARGET_CURRENT);
    rc[2] = uhttp_pause(UHTTP_TARGET_CURRENT, UHTTP_CONTROL_GRACEFUL);
    rc[3] = uhttp_resume(UHTTP_TARGET_CURRENT);
    rc[4] = uhttp_pause(UHTTP_TARGET_ALL, UHTTP_CONTROL_GRACEFUL);
    rc[5] = uhttp_resume(UHTTP_TARGET_ALL);

    int ok = 1;
    for (int i = 0; i < 6; i++)
        if (rc[i] != 0)
            ok = 0;

    char body[128];
    int n = snprintf(body, sizeof body,
                     "lifecycle drill all-zero=%s "
                     "current:[%d,%d,%d,%d] all:[%d,%d]\n",
                     ok ? "yes" : "no", rc[0], rc[1], rc[2], rc[3], rc[4],
                     rc[5]);

    if (n < 0 || (size_t)n >= sizeof body) {
        static const char err[] = "500 drill overflow\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }

    uhttp_reply(req, res, ok ? UHTTP_200_OK : UHTTP_500_INTERNAL_SERVER_ERROR,
                "text/plain", body, (size_t)n);
    return UHTTP_HANDLED;
}

static uhttp_action admin_resume(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/admin/resume"))
        return UHTTP_CONTINUE;

    int rc = uhttp_resume(UHTTP_TARGET_ALL);
    static const char ok[] = "every worker resumed\n";
    static const char bad[] = "resume failed\n";
    uhttp_reply(req, res, rc == 0 ? UHTTP_200_OK : UHTTP_503_SERVICE_UNAVAILABLE,
                "text/plain", rc == 0 ? ok : bad,
                rc == 0 ? sizeof ok - 1 : sizeof bad - 1);

    return UHTTP_HANDLED;
}

static uhttp_action admin_stop(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/admin/stop"))
        return UHTTP_CONTINUE;

    int rc = uhttp_stop(UHTTP_CONTROL_GRACEFUL);
    static const char ok[] = "graceful stop requested; draining\n";
    static const char bad[] = "stop failed\n";
    uhttp_reply(req, res, rc == 0 ? UHTTP_200_OK : UHTTP_503_SERVICE_UNAVAILABLE,
                "text/plain", rc == 0 ? ok : bad,
                rc == 0 ? sizeof ok - 1 : sizeof bad - 1);

    return UHTTP_HANDLED;
}

static uhttp_action admin_nuke(const uhttp_request *req, uhttp_response *res)
{
    if (!uhttp_uri_eq(req, "/admin/nuke"))
        return UHTTP_CONTINUE;

    /* Immediate stop: this reply is likely lost, and that is the point. */
    (void)uhttp_stop(UHTTP_CONTROL_IMMEDIATE);
    static const char body[] = "immediate stop; this may never reach you\n";
    uhttp_reply(req, res, UHTTP_200_OK, "text/plain", body, sizeof body - 1);
    return UHTTP_HANDLED;
}

/* Last NULL route: the dashboard, if no earlier handler staged a response. */
static uhttp_action dashboard(const uhttp_request *req, uhttp_response *res)
{
    if (res->flags & UHTTP_RESPONSE_READY)
        return UHTTP_CONTINUE;

    char html[1536];
    int n = snprintf(
        html, sizeof html,
        "<!doctype html><meta charset=\"utf-8\"><title>uhttp tour</title>"
        "<style>body{font-family:monospace;max-width:52em}"
        "code{background:#eee;padding:0 .2em}</style>"
        "<h1>uhttp tour</h1><p>request <code>%s</code></p><ul>"
        "<li><code>GET /inspect</code> with zero, one and two <code>X-Tour</code> headers</li>"
        "<li><code>POST /echo</code> - request body accessor</li>"
        "<li><code>/sync</code> - <code>uhttp_flush</code> before the handler returns</li>"
        "<li><code>/rewrite/final</code> - a later handler replaces the staged reply</li>"
        "<li><code>/health</code> and <code>/metrics</code> - per-worker counters</li>"
        "<li><code>/admin/pause|resume|stop|nuke</code> with <code>X-Tour-Token: %s</code></li>"
        "</ul>"
        "<pre>RUNNING --pause--> PAUSED --resume--> RUNNING\n"
        "RUNNING --stop(graceful)--> DRAINING --> EXIT\n"
        "RUNNING --stop(immediate)--> EXIT</pre>",
        request_id(req), TOUR_TOKEN);

    if (n < 0 || (size_t)n >= sizeof html) {
        static const char err[] = "500 dashboard overflow\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
        return UHTTP_HANDLED;
    }

    uhttp_response_header headers[] = {
        {"X-Tour-Request", request_id(req)},
        {"Cache-Control", "no-store"},
    };

    if (uhttp_reply_headers(req, res, UHTTP_200_OK, "text/html; charset=utf-8",
                            headers, 2, html, (size_t)n) != 0) {
        static const char err[] = "500 dashboard reply\n";
        uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL, err,
                    sizeof err - 1);
    }

    return UHTTP_HANDLED;
}

/* Per-worker governor: observe, then move the whole process when needed. */
static void tour_governor(const uhttp_stats *stats)
{
    if (!stats)
        return;

    g_governor_calls++;
    if (g_verbose) {
        fprintf(stderr,
                "[governor] worker %llu/%llu requests=%llu errors=%llu "
                "active=%llu\n",
                (unsigned long long)stats->worker_id,
                (unsigned long long)stats->worker_count,
                (unsigned long long)stats->requests,
                (unsigned long long)stats->errors,
                (unsigned long long)stats->active_connections);
    }

    if (stats->active_connections >= UHTTP_MAX_CONN - 1) {
        if (uhttp_pause(UHTTP_TARGET_ALL, UHTTP_CONTROL_GRACEFUL) == 0)
            g_governor_pauses++;
    }

    if (g_stop_after && stats->requests >= g_stop_after)
        (void)uhttp_stop(UHTTP_CONTROL_GRACEFUL);
}

static void print_banner(unsigned long port)
{
    fprintf(stderr,
            "uhttp tour on http://127.0.0.1:%lu/\n"
            "  chain: request-id -> admin gate -> route -> staged reply\n"
            "  admin token: X-Tour-Token: %s\n"
            "  lifecycle: RUNNING --pause--> PAUSED --resume--> RUNNING\n"
            "             RUNNING --stop(graceful)--> DRAINING --> EXIT\n"
            "             RUNNING --stop(immediate)--> EXIT\n"
            "  hint: UHTTP_TOUR_VERBOSE=1 logs the governor; "
            "UHTTP_TOUR_STOP_AFTER=N stops after N requests per worker\n",
            port, TOUR_TOKEN);
}

int main(int argc, char **argv)
{
    unsigned long port = 8080;
    if (argc > 1) {
        port = strtoul(argv[1], NULL, 10);
        if (port == 0 || port > 65535) {
            fprintf(stderr, "usage: %s [port]\n", argv[0]);
            return 2;
        }
    }

    if (getenv("UHTTP_TOUR_VERBOSE"))
        g_verbose = 1;
    if (getenv("UHTTP_TOUR_STOP_AFTER"))
        g_stop_after = strtoull(getenv("UHTTP_TOUR_STOP_AFTER"), NULL, 10);

    static const uhttp_route routes[] = {
        {NULL, reject_invalid},
        {NULL, give_request_id},
        {NULL, admin_gate},
        {"/echo", echo_handler},
        {"/sync", sync_handler},
        {"/rewrite", rewrite_first},
        {"/rewrite/final", rewrite_second},
        {"/inspect", inspect_handler},
        {"/health", health_handler},
        {"/metrics", metrics_handler},
        {"/admin/pause", admin_pause},
        {"/admin/resume", admin_resume},
        {"/admin/stop", admin_stop},
        {"/admin/nuke", admin_nuke},
        {NULL, dashboard},
    };

    uhttp_config cfg = UHTTP_CONFIG_INIT;
    cfg.port = (uint16_t)port;
    cfg.bind_addr = UHTTP_IPV4(127, 0, 0, 1);
    cfg.routes = routes;
    cfg.route_count = sizeof routes / sizeof routes[0];
    cfg.governor_every = UHTTP_GOVERNOR_EVERY_FAST;
    cfg.governor = tour_governor;

    print_banner(port);
    if (uhttp_serve(&cfg) != 0) {
        perror("uhttp_serve");
        return 1;
    }
    return 0;
}
