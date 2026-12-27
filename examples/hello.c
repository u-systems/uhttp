#include "uhttp.h"

#include <stdio.h>
#include <stdlib.h>

static uhttp_action on_request(const uhttp_request *req, uhttp_response *res)
{
    static const char greeting[] = "uhttp from C";
    uint64_t method = uhttp_method(req);

    if (!UHTTP_REQ_VALID(req)) {
        static const char bad[] = "400 Bad Request\n";
        UHTTP_REPLY_LITERAL(req, res, UHTTP_400_BAD_REQUEST, NULL, bad);
        return UHTTP_HANDLED;
    }

    if (method != UHTTP_METHOD_GET && method != UHTTP_METHOD_HEAD) {
        static const char body[] = "405 Method Not Allowed\n";
        UHTTP_REPLY_LITERAL(req, res, UHTTP_405_METHOD_NOT_ALLOWED, NULL, body);
        return UHTTP_HANDLED;
    }

    if (uhttp_uri_eq(req, "/")) {
        static const char html[] =
            "<!doctype html><title>uhttp</title>"
            "<h1>Hello from uHTTP</h1><p><a href=\"/hello\">/hello</a></p>\n";
        UHTTP_REPLY_LITERAL(req, res, UHTTP_200_OK,
                            "text/html; charset=utf-8", html);
        return UHTTP_HANDLED;
    }

    if (uhttp_uri_eq(req, "/hello")) {
        char body[128];
        int n = snprintf(body, sizeof body, "{\"hello\":\"%s\"}\n", greeting);
        if (n < 0 || (size_t)n >= sizeof body) {
            static const char err[] = "500 Internal Server Error\n";
            UHTTP_REPLY_LITERAL(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL,
                                err);
            return UHTTP_HANDLED;
        }
        uhttp_reply(req, res, UHTTP_200_OK, "application/json", body, (size_t)n);
        return UHTTP_HANDLED;
    }

    static const char missing[] = "404 Not Found\n";
    UHTTP_REPLY_LITERAL(req, res, UHTTP_404_NOT_FOUND, NULL, missing);
    return UHTTP_HANDLED;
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

    static const uhttp_route routes[] = {
        {NULL, on_request},
    };
    uhttp_config cfg = UHTTP_CONFIG_INIT;
    cfg.port = (uint16_t)port;
    cfg.bind_addr = UHTTP_IPV4(127, 0, 0, 1);
    cfg.routes = routes;
    cfg.route_count = sizeof routes / sizeof routes[0];

    fprintf(stderr, "listening on http://127.0.0.1:%lu/\n", port);
    if (uhttp_serve(&cfg) != 0) {
        perror("uhttp_serve");
        return 1;
    }
    return 0;
}
