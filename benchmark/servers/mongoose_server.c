/*
 * mongoose_server.c - Mongoose 7.x comparison server.
 *
 * Serves the same absolute file path as uhttp so every engine runs the same
 * static-file workload. The Mongoose root is "/" so a request for
 * /tmp/uhttp-bench-payload.txt maps to that file.
 *
 * Build (see benchmark/compare.sh):
 *   gcc -O2 -I<mongoose> -o mongoose_server mongoose_server.c <mongoose>/mongoose.c -pthread -lm
 */
#include "mongoose.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void on_request(struct mg_connection *c, int ev, void *ev_data) {
    if (ev != MG_EV_HTTP_MSG) return;
    struct mg_http_message *hm = (struct mg_http_message *)ev_data;
    struct mg_http_serve_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.root_dir = "/";
    mg_http_serve_dir(c, hm, &opts);
}

int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 19001;
    char url[64];

    mg_log_set(MG_LL_ERROR);
    snprintf(url, sizeof url, "http://127.0.0.1:%d", port);

    struct mg_mgr mgr;
    mg_mgr_init(&mgr);
    if (mg_http_listen(&mgr, url, on_request, NULL) == NULL) {
        fprintf(stderr, "mongoose_server: listen failed on %s\n", url);
        return 1;
    }
    for (;;) mg_mgr_poll(&mgr, 1000);
}
