#include "switcher.h"
#include "utils.h"
#include <stdarg.h>

#define SWITCHER_BACKLOG 128
#define SWITCHER_MAX_CMD 512

static uv_pipe_t server_pipe;
static uvsock_server_t tcp_server;
static int tcp_enabled = 0;
static uint16_t active_tcp_port = 0;
static char active_auth_token[256] = "";
static uv_loop_t* switcher_loop;

typedef struct {
    uv_write_t req;
    uv_buf_t buf;
} write_req_t;

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} strbuf_t;

static void sb_init(strbuf_t* sb)
{
    sb->cap = 512;
    sb->len = 0;
    sb->data = (char*) malloc(sb->cap);
    if (sb->data) {
        sb->data[0] = '\0';
    }
}

static void sb_ensure(strbuf_t* sb, size_t extra)
{
    if (sb->data == NULL) {
        return;
    }
    if (sb->len + extra + 1 <= sb->cap) {
        return;
    }
    size_t new_cap = sb->cap * 2;
    while (new_cap < sb->len + extra + 1) {
        new_cap *= 2;
    }
    char* grown = (char*) realloc(sb->data, new_cap);
    if (grown == NULL) {
        return;
    }
    sb->data = grown;
    sb->cap = new_cap;
}

static void sb_appendf(strbuf_t* sb, const char* fmt, ...)
{
    if (sb->data == NULL) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (needed <= 0) {
        return;
    }
    sb_ensure(sb, (size_t) needed);
    va_start(ap, fmt);
    vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, ap);
    va_end(ap);
    sb->len += (size_t) needed;
}

static void sb_append_json_str(strbuf_t* sb, const char* s)
{
    sb_appendf(sb, "\"");
    if (s != NULL) {
        for (const unsigned char* p = (const unsigned char*) s; *p != '\0'; p++) {
            switch (*p) {
                case '"':  sb_appendf(sb, "\\\""); break;
                case '\\': sb_appendf(sb, "\\\\"); break;
                case '\n': sb_appendf(sb, "\\n"); break;
                case '\r': sb_appendf(sb, "\\r"); break;
                case '\t': sb_appendf(sb, "\\t"); break;
                default:
                    if (*p < 0x20) {
                        sb_appendf(sb, "\\u%04x", (unsigned) *p);
                    } else {
                        sb_ensure(sb, 1);
                        sb->data[sb->len++] = (char) *p;
                        sb->data[sb->len] = '\0';
                    }
                    break;
            }
        }
    }
    sb_appendf(sb, "\"");
}

static const char* type_to_str(ctx_type_t t)
{
    return t == CTX_TYPE_ONESHOT ? "oneshot" : "daemon";
}

static const char* restart_to_str(ctx_restart_t r)
{
    switch (r) {
        case CTX_RESTART_ON_FAILURE: return "on-failure";
        case CTX_RESTART_NEVER:      return "never";
        case CTX_RESTART_ALWAYS:
        default:                     return "always";
    }
}

static int tokens_equal(const char* a, const char* b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la != lb) {
        return 0;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < la; i++) {
        diff |= (unsigned char) (a[i] ^ b[i]);
    }
    return diff == 0;
}

static char* handle_switcher_command(const char* raw_cmd, int require_auth)
{
    strbuf_t sb;
    sb_init(&sb);

    char command[SWITCHER_MAX_CMD];
    size_t len = strlen(raw_cmd);
    if (len >= sizeof(command)) {
        len = sizeof(command) - 1;
    }
    memcpy(command, raw_cmd, len);
    command[len] = '\0';

    while (len > 0 && (command[len - 1] == '\n' || command[len - 1] == '\r' || command[len - 1] == ' ')) {
        command[--len] = '\0';
    }

    char* cmd = command;
    if (require_auth && active_auth_token[0] != '\0') {
        if (strncmp(cmd, "AUTH ", 5) != 0) {
            sb_appendf(&sb, "synapse: unauthorized\n");
            return sb.data;
        }
        char* tok_start = cmd + 5;
        char* sp = strchr(tok_start, ' ');
        if (sp == NULL) {
            sb_appendf(&sb, "synapse: unauthorized\n");
            return sb.data;
        }
        *sp = '\0';
        if (!tokens_equal(tok_start, active_auth_token)) {
            sb_appendf(&sb, "synapse: unauthorized\n");
            return sb.data;
        }
        cmd = sp + 1;
        while (*cmd == ' ') {
            cmd++;
        }
    }

    int json_mode = 0;
    char* arg = strchr(cmd, ' ');
    if (arg != NULL) {
        *arg = '\0';
        arg++;
        while (*arg == ' ') {
            arg++;
        }
        if (strcmp(arg, "--json") == 0 || strcmp(arg, "json") == 0) {
            json_mode = 1;
            arg = NULL;
        }
    }

    if (strcmp(cmd, "status") == 0) {
        if (json_mode) {
            sb_appendf(&sb, "{\"status\":\"running\",\"contexts\":%d,\"unix\":", active_contexts);
            sb_append_json_str(&sb, DEFAULT_SWITCHER_PATH);
            sb_appendf(&sb, ",\"tcp_port\":%u,\"auth_required\":%s}\n",
                       (unsigned) active_tcp_port,
                       active_auth_token[0] ? "true" : "false");
        } else {
            sb_appendf(&sb,
                       "synapse: running (contexts=%d, unix=%s, tcp_port=%u, auth=%s)\n",
                       active_contexts,
                       DEFAULT_SWITCHER_PATH,
                       (unsigned) active_tcp_port,
                       active_auth_token[0] ? "on" : "off");
        }
    } else if (strcmp(cmd, "ping") == 0) {
        if (json_mode) {
            sb_appendf(&sb, "{\"pong\":true}\n");
        } else {
            sb_appendf(&sb, "synapse: pong\n");
        }
    } else if (strcmp(cmd, "list") == 0) {
        if (json_mode) {
            sb_appendf(&sb, "{\"contexts\":[");
            for (int i = 0; i < active_contexts; i++) {
                config_t* cfg = &contexts[i].config;
                int wstatus = -1;
                if (contexts[i].workers && contexts[i].n_workers > 0 && contexts[i].workers[0]) {
                    wstatus = contexts[i].workers[0]->status;
                }
                if (i > 0) {
                    sb_appendf(&sb, ",");
                }
                sb_appendf(&sb, "{\"name\":");
                sb_append_json_str(&sb, cfg->name);
                sb_appendf(&sb, ",\"type\":\"%s\",\"restart\":\"%s\",\"interval_ms\":%llu,\"enabled\":%s,\"running\":%s,\"pid\":%d,\"last_exit_status\":%lld,\"last_sensor_status\":%d",
                           type_to_str(cfg->type),
                           restart_to_str(cfg->restart),
                           (unsigned long long) cfg->interval_ms,
                           contexts[i].manual_stopped ? "false" : "true",
                           contexts[i].running ? "true" : "false",
                           contexts[i].pid,
                           (long long) contexts[i].last_exit_status,
                           wstatus);
                sb_appendf(&sb, ",\"group\":");
                if (cfg->group) {
                    sb_append_json_str(&sb, cfg->group);
                } else {
                    sb_appendf(&sb, "null");
                }
                sb_appendf(&sb, ",\"workdir\":");
                if (cfg->workdir) {
                    sb_append_json_str(&sb, cfg->workdir);
                } else {
                    sb_appendf(&sb, "null");
                }
                sb_appendf(&sb, ",\"command\":");
                sb_append_json_str(&sb, cfg->command_line ? cfg->command_line : "");
                sb_appendf(&sb, ",\"state\":");
                sb_append_json_str(&sb, cfg->state_line ? cfg->state_line : "");
                sb_appendf(&sb, "}");
            }
            sb_appendf(&sb, "]}\n");
        } else {
            sb_appendf(&sb, "contexts (%d):\n", active_contexts);
            for (int i = 0; i < active_contexts; i++) {
                config_t* cfg = &contexts[i].config;
                int wstatus = -1;
                if (contexts[i].workers && contexts[i].n_workers > 0 && contexts[i].workers[0]) {
                    wstatus = contexts[i].workers[0]->status;
                }
                sb_appendf(&sb,
                           "  [%s] type=%s group=%s enabled=%d running=%d pid=%d last_status=%d command=\"%s\" state=\"%s\"\n",
                           cfg->name[0] ? cfg->name : "unnamed",
                           type_to_str(cfg->type),
                           cfg->group ? cfg->group : "-",
                           contexts[i].manual_stopped ? 0 : 1,
                           contexts[i].running,
                           contexts[i].pid,
                           wstatus,
                           cfg->command_line ? cfg->command_line : "",
                           cfg->state_line ? cfg->state_line : "");
            }
        }
    } else if (strcmp(cmd, "start") == 0 && arg != NULL && arg[0] != '\0') {
        context_t* ctx = find_context(arg);
        if (ctx == NULL) {
            sb_appendf(&sb, "synapse: unknown context: %s\n", arg);
        } else {
            ctx->manual_stopped = 0;
            ctx->pending_restart = 0;
            async_start_process(ctx, 0);
            sb_appendf(&sb, "synapse: started %s (pid=%d)\n", ctx->config.name, ctx->pid);
        }
    } else if (strcmp(cmd, "stop") == 0 && arg != NULL && arg[0] != '\0') {
        context_t* ctx = find_context(arg);
        if (ctx == NULL) {
            sb_appendf(&sb, "synapse: unknown context: %s\n", arg);
        } else {
            ctx->manual_stopped = 1;
            ctx->pending_restart = 0;
            async_stop_process(ctx);
            sb_appendf(&sb, "synapse: stopped %s\n", ctx->config.name);
        }
    } else if (strcmp(cmd, "restart") == 0 && arg != NULL && arg[0] != '\0') {
        context_t* ctx = find_context(arg);
        if (ctx == NULL) {
            sb_appendf(&sb, "synapse: unknown context: %s\n", arg);
        } else {
            ctx->manual_stopped = 0;
            if (ctx->running) {
                ctx->pending_restart = 1;
                async_stop_process(ctx);
                sb_appendf(&sb, "synapse: restarting %s\n", ctx->config.name);
            } else {
                async_start_process(ctx, 0);
                sb_appendf(&sb, "synapse: started %s (pid=%d)\n", ctx->config.name, ctx->pid);
            }
        }
    } else if (strcmp(cmd, "switch") == 0 && arg != NULL && arg[0] != '\0') {
        context_t* target = find_context(arg);
        if (target == NULL) {
            sb_appendf(&sb, "synapse: unknown context: %s\n", arg);
        } else {
            int stopped_peers = 0;
            if (target->config.group != NULL && target->config.group[0] != '\0') {
                for (int i = 0; i < active_contexts; i++) {
                    context_t* peer = &contexts[i];
                    if (peer == target || peer->config.group == NULL) {
                        continue;
                    }
                    if (strcmp(peer->config.group, target->config.group) == 0) {
                        peer->manual_stopped = 1;
                        peer->pending_restart = 0;
                        if (peer->running) {
                            async_stop_process(peer);
                            stopped_peers++;
                        }
                    }
                }
            }
            target->manual_stopped = 0;
            target->pending_restart = 0;
            async_start_process(target, 0);
            sb_appendf(&sb, "synapse: switched to %s (pid=%d, stopped_peers=%d)\n",
                       target->config.name, target->pid, stopped_peers);
        }
    } else if (strcmp(cmd, "stop") == 0) {
        sb_appendf(&sb, "synapse: stopping\n");
        stop_all_processes();
        uv_stop(switcher_loop);
    } else if (strcmp(cmd, "reload") == 0) {
        if (current_cfgpath[0] != '\0' &&
            reload_config(current_cfgpath, current_confdir[0] ? current_confdir : NULL) == 0) {
            sb_appendf(&sb, "synapse: reloaded (%d contexts)\n", active_contexts);
        } else {
            sb_appendf(&sb, "synapse: reload failed (%s)\n", current_cfgpath);
        }
    } else {
        sb_appendf(&sb, "synapse: unknown command: %s\n", cmd);
    }

    return sb.data;
}

/* -------------------------------------------------------------------------
 * Local Unix Domain Pipe handlers
 * ---------------------------------------------------------------------- */

static void on_pipe_client_close(uv_handle_t* handle)
{
    free(handle);
}

static void on_pipe_write(uv_write_t* req, int status)
{
    uv_stream_t* handle = req->handle;
    write_req_t* wr = (write_req_t*) req;
    free(wr->buf.base);
    free(wr);
    if (status < 0) {
        fprintf(stderr, "Switcher pipe write error: %s\n", uv_strerror(status));
    }
    if (!uv_is_closing((uv_handle_t*) handle)) {
        uv_close((uv_handle_t*) handle, on_pipe_client_close);
    }
}

static void send_pipe_response(uv_stream_t* client, char* response)
{
    if (response == NULL) {
        uv_close((uv_handle_t*) client, on_pipe_client_close);
        return;
    }
    write_req_t* wr = (write_req_t*) malloc(sizeof(write_req_t));
    wr->buf = uv_buf_init(response, (unsigned int) strlen(response));
    uv_write((uv_write_t*) wr, client, &wr->buf, 1, on_pipe_write);
}

static void alloc_buffer(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf)
{
    (void) handle;
    buf->base = (char*) malloc(suggested_size);
    buf->len = suggested_size;
}

static void on_pipe_read(uv_stream_t* client, ssize_t nread, const uv_buf_t* buf)
{
    if (nread > 0) {
        char raw[SWITCHER_MAX_CMD];
        size_t len = (size_t) nread < sizeof(raw) - 1 ? (size_t) nread : sizeof(raw) - 1;
        memcpy(raw, buf->base, len);
        raw[len] = '\0';

        char* resp = handle_switcher_command(raw, 0);
        send_pipe_response(client, resp);
    } else if (nread < 0) {
        if (nread != UV_EOF) {
            fprintf(stderr, "Switcher pipe read error: %s\n", uv_strerror((int) nread));
        }
        uv_close((uv_handle_t*) client, on_pipe_client_close);
    }
    if (buf->base) {
        free(buf->base);
    }
}

static void on_new_pipe_connection(uv_stream_t* server, int status)
{
    if (status < 0) {
        fprintf(stderr, "Switcher pipe connection error: %s\n", uv_strerror(status));
        return;
    }

    uv_pipe_t* client = (uv_pipe_t*) malloc(sizeof(uv_pipe_t));
    uv_pipe_init(switcher_loop, client, 0);

    if (uv_accept(server, (uv_stream_t*) client) == 0) {
        uv_read_start((uv_stream_t*) client, alloc_buffer, on_pipe_read);
    } else {
        uv_close((uv_handle_t*) client, on_pipe_client_close);
    }
}

/* -------------------------------------------------------------------------
 * Remote TCP handlers via libsockets (uv_sockets.h)
 * ---------------------------------------------------------------------- */

static void on_tcp_client_closed(uvsock_client_t* client)
{
    free(client);
}

static void on_tcp_write_done(uvsock_client_t* client, int status)
{
    if (status < 0) {
        fprintf(stderr, "Switcher TCP write error: %s\n", uv_strerror(status));
    }
    uvsock_client_close(client, on_tcp_client_closed);
}

static void on_tcp_read(uvsock_client_t* client, const char* data, ssize_t length)
{
    if (length > 0 && data != NULL) {
        char raw[SWITCHER_MAX_CMD];
        size_t len = (size_t) length < sizeof(raw) - 1 ? (size_t) length : sizeof(raw) - 1;
        memcpy(raw, data, len);
        raw[len] = '\0';

        char* resp = handle_switcher_command(raw, 1);
        if (resp != NULL) {
            uvsock_write(client, resp, strlen(resp), on_tcp_write_done);
            free(resp);
        } else {
            uvsock_client_close(client, on_tcp_client_closed);
        }
    } else {
        uvsock_client_close(client, on_tcp_client_closed);
    }
}

static void on_new_tcp_connection(uvsock_server_t* server, uvsock_client_t* client, int status)
{
    (void) server;
    if (status < 0 || client == NULL) {
        fprintf(stderr, "Switcher TCP connection error: %s\n", uv_strerror(status));
        if (client) {
            free(client);
        }
        return;
    }
    uvsock_read_start(client, on_tcp_read);
}

/* -------------------------------------------------------------------------
 * Lifecycle
 * ---------------------------------------------------------------------- */

void start_switcher(uv_loop_t* lp, const char* tcp_host, uint16_t tcp_port, const char* auth_token)
{
    switcher_loop = lp;
    if (auth_token != NULL && auth_token[0] != '\0') {
        strncpy(active_auth_token, auth_token, sizeof(active_auth_token) - 1);
        active_auth_token[sizeof(active_auth_token) - 1] = '\0';
    } else {
        active_auth_token[0] = '\0';
    }

    uv_fs_t unlink_req;
    uv_fs_unlink(lp, &unlink_req, DEFAULT_SWITCHER_PATH, NULL);
    uv_fs_req_cleanup(&unlink_req);

    uv_pipe_init(lp, &server_pipe, 0);

    if (uv_pipe_bind(&server_pipe, DEFAULT_SWITCHER_PATH) == 0 &&
        uv_listen((uv_stream_t*) &server_pipe, SWITCHER_BACKLOG, on_new_pipe_connection) == 0) {
        fprintf(stderr, "Switcher listening on unix:%s\n", DEFAULT_SWITCHER_PATH);
    } else {
        fprintf(stderr, "Switcher: failed to listen on unix:%s\n", DEFAULT_SWITCHER_PATH);
    }

    if (tcp_port > 0) {
        const char* host = tcp_host ? tcp_host : "0.0.0.0";
        if (uvsock_server_init(&tcp_server, lp) == 0 &&
            uvsock_server_bind(&tcp_server, host, tcp_port) == 0 &&
            uvsock_server_listen(&tcp_server, SWITCHER_BACKLOG, on_new_tcp_connection) == 0) {
            tcp_enabled = 1;
            active_tcp_port = tcp_port;
            fprintf(stderr, "Switcher listening on tcp://%s:%u (via libsockets, auth=%s)\n",
                    host, (unsigned) tcp_port, active_auth_token[0] ? "token" : "none");
            if (strcmp(host, "0.0.0.0") == 0 && active_auth_token[0] == '\0') {
                fprintf(stderr, "Warning: TCP switcher bound to 0.0.0.0 without authentication token (-t / SYNAPSE_TOKEN)\n");
            }
        } else {
            fprintf(stderr, "Switcher: failed to bind/listen on tcp://%s:%u\n",
                    host, (unsigned) tcp_port);
        }
    }
}

void stop_switcher(void)
{
    uv_close((uv_handle_t*) &server_pipe, NULL);
    uv_fs_t unlink_req;
    uv_fs_unlink(switcher_loop, &unlink_req, DEFAULT_SWITCHER_PATH, NULL);
    uv_fs_req_cleanup(&unlink_req);

    if (tcp_enabled) {
        uvsock_server_close(&tcp_server);
        tcp_enabled = 0;
        active_tcp_port = 0;
    }
}
