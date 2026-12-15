/*
 * mhd_server.c - libmicrohttpd 1.x comparison server.
 *
 * One internal polling thread with epoll, serving the same absolute file path
 * as uhttp. MHD adds Content-Length and keep-alive handling.
 *
 * Build (see benchmark/compare.sh):
 *   gcc -O2 -I<mhd-include> -L<mhd-lib> -Wl,-rpath,<mhd-lib> \
 *       -o mhd_server mhd_server.c -lmicrohttpd
 */
#include <microhttpd.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *payload = "/tmp/uhttp-bench-payload-1024.txt";

static enum MHD_Result answer(void *cls, struct MHD_Connection *c,
                              const char *url, const char *method,
                              const char *version, const char *upload_data,
                              size_t *upload_data_size, void **con_cls) {
    (void)cls;
    (void)url;
    (void)method;
    (void)version;
    (void)upload_data;

    if (*con_cls == NULL) {
        *con_cls = (void *)1;
        return MHD_YES;
    }
    if (*upload_data_size != 0) {
        *upload_data_size = 0;
        return MHD_YES;
    }

    int fd = open(payload, O_RDONLY);
    if (fd < 0) return MHD_NO;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return MHD_NO;
    }

    struct MHD_Response *r =
        MHD_create_response_from_fd((size_t)st.st_size, fd);
    if (!r) {
        close(fd);
        return MHD_NO;
    }
    MHD_add_response_header(r, MHD_HTTP_HEADER_CONTENT_TYPE, "text/plain");
    enum MHD_Result rc = MHD_queue_response(c, MHD_HTTP_OK, r);
    MHD_destroy_response(r);
    return rc;
}

int main(int argc, char **argv) {
    unsigned short port = argc > 1 ? (unsigned short)atoi(argv[1]) : 19002;
    if (argc > 2) payload = argv[2];

    struct MHD_Daemon *d = MHD_start_daemon(
        MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_EPOLL, port, NULL, NULL,
        answer, NULL, MHD_OPTION_CONNECTION_TIMEOUT, 30, MHD_OPTION_END);
    if (!d) {
        fprintf(stderr, "mhd_server: MHD_start_daemon failed on %u\n", port);
        return 1;
    }
    for (;;) pause();
}
