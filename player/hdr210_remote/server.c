/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* CivetWeb integration follows Cinema Config V5. Lua owns the active profile. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/random.h>
#endif

#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <civetweb.h>

#include "mpv_talloc.h"
#include "osdep/threads.h"
#include "osdep/timer.h"
#include "server.h"

#define TOKEN_BYTES 24

static const char index_html[] =
#include "player/hdr210_remote/index.html.inc"
;
static const char app_js[] =
#include "player/hdr210_remote/app.js.inc"
;
static const char hdr210_js[] =
#include "player/hdr210_remote/hdr210.js.inc"
;
static const char style_css[] =
#include "player/hdr210_remote/style.css.inc"
;
static const char schema_json[] =
#include "player/hdr210_remote/schema.json.inc"
;
static const char json_type[] = "application/json; charset=utf-8";

struct exchange {
    struct hdr210_request request;
    char *reply;
    size_t reply_size;
    int status;
    bool taken;
};

struct hdr210_remote {
    struct mg_context *http;
    mp_mutex lock;
    mp_cond ready;
    struct exchange *pending;
    unsigned sequence;
    bool stopping;
    bool wildcard;
    bool loopback;
    char bind[INET_ADDRSTRLEN];
    char hosts[16][INET_ADDRSTRLEN + 6];
    size_t host_count;
    char token[2 * TOKEN_BYTES + 1];
    char url[100];
};

static mp_once civet_once = MP_STATIC_ONCE_INITIALIZER;

static void init_civet(void)
{
    mg_init_library(MG_FEATURES_DEFAULT);
}

static bool random_hex(char *out, size_t bytes)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char data[TOKEN_BYTES];
#ifdef _WIN32
    if (BCryptGenRandom(NULL, data, bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return false;
#else
    size_t offset = 0;
    while (offset < bytes) {
        ssize_t count = getrandom(data + offset, bytes - offset, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        offset += count;
    }
#endif
    for (size_t i = 0; i < bytes; i++) {
        out[2 * i] = hex[data[i] >> 4];
        out[2 * i + 1] = hex[data[i] & 15];
    }
    out[2 * bytes] = '\0';
    return true;
}

static int send_response(struct mg_connection *conn, int status,
                         const char *type, const char *body, size_t size)
{
    if (mg_response_header_start(conn, status) < 0)
        return status;
    char length[24];
    snprintf(length, sizeof(length), "%zu", size);
    mg_response_header_add(conn, "Content-Length", length, -1);
    mg_response_header_add(conn, "Content-Type", type, -1);
    mg_response_header_add(conn, "Cache-Control", "no-store", -1);
    mg_response_header_add(conn, "X-Content-Type-Options", "nosniff", -1);
    mg_response_header_add(conn, "Referrer-Policy", "no-referrer", -1);
    mg_response_header_add(conn, "Content-Security-Policy",
        "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
        "connect-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'", -1);
    if (mg_response_header_send(conn) >= 0)
        mg_write(conn, body, size);
    return status;
}

static int send_error(struct mg_connection *conn, int status, const char *error)
{
    char body[100];
    snprintf(body, sizeof(body), "{\"error\":\"%s\"}", error);
    return send_response(conn, status, json_type, body, strlen(body));
}

static bool host_allowed(const struct hdr210_remote *server, const char *host)
{
    if (host) {
        for (size_t i = 0; i < server->host_count; i++) {
            if (!strcasecmp(host, server->hosts[i]))
                return true;
        }
    }
    return false;
}

static bool authorized(struct mg_connection *conn, const char *token)
{
    const char *header = mg_get_header(conn, "Authorization");
    const size_t prefix = sizeof("Bearer ") - 1;
    const size_t length = 2 * TOKEN_BYTES;
    if (!header || strlen(header) != prefix + length || memcmp(header, "Bearer ", prefix))
        return false;
    unsigned difference = 0;
    for (size_t i = 0; i < length; i++)
        difference |= (unsigned char)header[prefix + i] ^ (unsigned char)token[i];
    return difference == 0;
}

static int exchange(struct mg_connection *conn, struct hdr210_remote *server,
                    struct exchange *job)
{
    mp_mutex_lock(&server->lock);
    if (server->stopping || server->pending) {
        const char *error = server->stopping ? "service_stopping" : "player_busy";
        mp_mutex_unlock(&server->lock);
        return send_error(conn, 503, error);
    }
    if (++server->sequence == 0)
        ++server->sequence;
    job->request.id = server->sequence;
    server->pending = job;
    const int64_t deadline = mp_time_ns_add(mp_time_ns(), 5);
    while (!job->reply && !server->stopping && mp_time_ns() < deadline)
        mp_cond_timedwait_until(&server->ready, &server->lock, deadline);
    bool stopping = server->stopping;
    server->pending = NULL;
    mp_mutex_unlock(&server->lock);

    if (!job->reply)
        return send_error(conn, stopping ? 503 : 504,
                          stopping ? "service_stopping" : "player_timeout");
    int status = send_response(conn, job->status, json_type, job->reply, job->reply_size);
    free(job->reply);
    return status;
}

static int request(struct mg_connection *conn)
{
    const struct mg_request_info *info = mg_get_request_info(conn);
    struct hdr210_remote *server = info->user_data;
    const char *host = mg_get_header(conn, "Host");
    if (!host_allowed(server, host))
        return send_error(conn, 403, "invalid_host");
    const char *path = info->local_uri;
    if (!path || info->query_string)
        return send_error(conn, 404, "unknown_endpoint");
    const char *method = info->request_method;
    bool get = !strcmp(method, "GET");
    static const struct {
        const char *path, *type, *body;
        size_t size;
    } assets[] = {
        {"/", "text/html; charset=utf-8", index_html, sizeof(index_html) - 1},
        {"/app.js", "text/javascript; charset=utf-8", app_js, sizeof(app_js) - 1},
        {"/hdr210.js", "text/javascript; charset=utf-8", hdr210_js, sizeof(hdr210_js) - 1},
        {"/style.css", "text/css; charset=utf-8", style_css, sizeof(style_css) - 1},
        {"/api/schema", json_type, schema_json, sizeof(schema_json) - 1},
    };
    if (get) {
        for (size_t i = 0; i < sizeof(assets) / sizeof(assets[0]); i++) {
            if (!strcmp(path, assets[i].path)) {
                return send_response(conn, 200, assets[i].type, assets[i].body,
                                     assets[i].size);
            }
        }
    }

    struct exchange job = {0};
    if (!strcmp(path, "/api/config") && get) {
        job.request.action = "snapshot";
    } else if (!strcmp(path, "/api/config") && !strcmp(method, "PATCH")) {
        job.request.action = "set";
    } else if (!strcmp(path, "/api/profiles") && !strcmp(method, "POST")) {
        job.request.action = "create";
    } else if (!strcmp(path, "/api/profiles/select") && !strcmp(method, "POST")) {
        job.request.action = "select";
    } else {
        return send_error(conn, 404, "unknown_endpoint");
    }
    const char *origin = mg_get_header(conn, "Origin");
    if (origin && (strncasecmp(origin, "http://", 7) || strcasecmp(origin + 7, host)))
        return send_error(conn, 403, "invalid_origin");
    if (strcmp(info->remote_addr, "127.0.0.1") && !authorized(conn, server->token))
        return send_error(conn, 401, "token_required");

    if (get) {
        memcpy(job.request.body, "{}", sizeof("{}"));
    } else {
        const char *type = mg_get_header(conn, "Content-Type");
        const size_t mime = sizeof("application/json") - 1;
        if (!type || strncasecmp(type, "application/json", mime) ||
            (type[mime] && type[mime] != ';'))
            return send_error(conn, 415, "json_required");
        if (info->content_length < 1 || info->content_length > HDR210_HTTP_BODY_MAX)
            return send_error(conn, 400, "invalid_request");
        int length = info->content_length;
        for (int offset = 0; offset < length;) {
            int received = mg_read(conn, job.request.body + offset, length - offset);
            if (received <= 0)
                return send_error(conn, 400, "invalid_request");
            offset += received;
        }
        if (memchr(job.request.body, 0, length))
            return send_error(conn, 400, "invalid_request");
        if (!strcmp(job.request.action, "create")) {
            memcpy(job.request.profile_id, "p-", 2);
            if (!random_hex(job.request.profile_id + 2, 12))
                return send_error(conn, 503, "player_unavailable");
        }
    }
    return exchange(conn, server, &job);
}

static void add_host(struct hdr210_remote *server, const char *name, int port)
{
    char host[sizeof(server->hosts[0])];
    snprintf(host, sizeof(host), "%s:%d", name, port);
    if (server->host_count < sizeof(server->hosts) / sizeof(server->hosts[0]) &&
        !host_allowed(server, host))
        strcpy(server->hosts[server->host_count++], host);
}

static void configure_hosts(struct hdr210_remote *server, int port)
{
    add_host(server, server->wildcard ? "127.0.0.1" : server->bind, port);
    if (server->wildcard || server->loopback)
        add_host(server, "localhost", port);

    const char *advertised = server->hosts[0];
    if (server->wildcard) {
        char hostname[256];
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
        struct addrinfo *addresses;
        if (!gethostname(hostname, sizeof(hostname)) &&
            !getaddrinfo(hostname, NULL, &hints, &addresses)) {
            for (struct addrinfo *entry = addresses; entry; entry = entry->ai_next) {
                struct sockaddr_in *network = (void *)entry->ai_addr;
                char ip[INET_ADDRSTRLEN];
                if (inet_ntop(AF_INET, &network->sin_addr, ip, sizeof(ip)) &&
                    strcmp(ip, "127.0.0.1")) {
                    add_host(server, ip, port);
                }
            }
            freeaddrinfo(addresses);
        }
        if (server->host_count > 2)
            advertised = server->hosts[2];
    }
    bool needs_token = strncmp(advertised, "127.0.0.1:", sizeof("127.0.0.1:") - 1) != 0;
    snprintf(server->url, sizeof(server->url), "http://%s/%s%s", advertised,
             needs_token ? "#" : "", needs_token ? server->token : "");
}

struct hdr210_remote *hdr210_remote_open(const char *bind, int port,
                                         const char **error)
{
    mp_exec_once(&civet_once, init_civet);
    struct in_addr address;
    if (port < 1024 || port > 65535 || inet_pton(AF_INET, bind, &address) != 1) {
        *error = "invalid_listen";
        return NULL;
    }
    struct hdr210_remote *server = talloc_zero(NULL, struct hdr210_remote);
    if (!random_hex(server->token, TOKEN_BYTES)) {
        *error = "random_unavailable";
        talloc_free(server);
        return NULL;
    }
    inet_ntop(AF_INET, &address, server->bind, sizeof(server->bind));
    server->loopback = !strcmp(server->bind, "127.0.0.1");
    server->wildcard = address.s_addr == INADDR_ANY;
    configure_hosts(server, port);
    char listen[sizeof(server->hosts[0])];
    snprintf(listen, sizeof(listen), "%s:%d", server->bind, port);
    mp_mutex_init(&server->lock);
    mp_cond_init(&server->ready);
    const struct mg_callbacks callbacks = {.begin_request = request};
    const char *options[] = {"listening_ports", listen, "num_threads", "4",
                             "request_timeout_ms", "3000", NULL};
    server->http = mg_start(&callbacks, server, options);
    if (!server->http) {
        *error = "listen_failed";
        hdr210_remote_close(server);
        return NULL;
    }
    return server;
}

const char *hdr210_remote_url(struct hdr210_remote *server)
{
    return server->url;
}

void hdr210_remote_close(struct hdr210_remote *server)
{
    if (!server)
        return;
    mp_mutex_lock(&server->lock);
    server->stopping = true;
    mp_cond_broadcast(&server->ready);
    mp_mutex_unlock(&server->lock);
    if (server->http)
        mg_stop(server->http);
    mp_cond_destroy(&server->ready);
    mp_mutex_destroy(&server->lock);
    talloc_free(server);
}

void hdr210_remote_poll(struct hdr210_remote *server, struct hdr210_request *request)
{
    if (!server)
        return;
    mp_mutex_lock(&server->lock);
    if (server->pending && !server->pending->taken) {
        *request = server->pending->request;
        server->pending->taken = true;
    }
    mp_mutex_unlock(&server->lock);
}

void hdr210_remote_reply(struct hdr210_remote *server, unsigned id, int status,
                         const char *body, size_t size)
{
    if (!server)
        return;
    mp_mutex_lock(&server->lock);
    struct exchange *job = server->pending;
    if (job && job->request.id == id && job->taken && !job->reply) {
        job->reply = malloc(size ? size : 1);
        if (job->reply) {
            memcpy(job->reply, body, size);
            job->reply_size = size;
            job->status = status;
            mp_cond_signal(&server->ready);
        }
    }
    mp_mutex_unlock(&server->lock);
}
