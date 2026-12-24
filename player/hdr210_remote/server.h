/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef MP_HDR210_REMOTE_SERVER_H
#define MP_HDR210_REMOTE_SERVER_H

#include <stddef.h>

#define HDR210_HTTP_BODY_MAX 4096

struct hdr210_remote;
struct hdr210_request {
    unsigned id;
    const char *action;
    char body[HDR210_HTTP_BODY_MAX + 1];
    char profile_id[27];
};

struct hdr210_remote *hdr210_remote_open(const char *bind, int port,
                                         const char **error);
const char *hdr210_remote_url(struct hdr210_remote *server);
void hdr210_remote_close(struct hdr210_remote *server);
void hdr210_remote_poll(struct hdr210_remote *server, struct hdr210_request *request);
void hdr210_remote_reply(struct hdr210_remote *server, unsigned id, int status,
                         const char *body, size_t size);

#endif
