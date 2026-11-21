#include "utils.h"
#include "switcher.h"

context_t* contexts = NULL;
int active_contexts = 0;
int max_contexts = 0;
char current_cfgpath[256] = DEFAULT_CONFIGURATION_PATH;
char current_confdir[256] = "";
uv_loop_t* loop = NULL;
int64_t counter = 0;

static char bind_host[64] = DEFAULT_SWITCHER_HOST;
static uint16_t bind_port = DEFAULT_SWITCHER_PORT;
static char auth_token[256] = "";

static int should_auto_spawn(const context_t* ctx)
{
    if (ctx->running) {
        return 0;
    }
    if (!ctx->has_run) {
        return 1;
    }
    if (!ctx->prev_state_ok) {
        return 1;
    }
    switch (ctx->config.restart) {
        case CTX_RESTART_ALWAYS:
            return 1;
        case CTX_RESTART_ON_FAILURE:
            return (ctx->last_exit_status != 0 || ctx->last_term_signal != 0);
        case CTX_RESTART_NEVER:
        default:
            return 0;
    }
}

void main_cycle(uv_timer_t* handle)
{
    (void) handle;
    uint64_t now = uv_now(loop);

    for (int i = 0; i < active_contexts; i++) {
        context_t* context = &contexts[i];
        config_t* r = &(context->config);
        if (r->name[0] == '\0') {
            continue;
        }
        if (context->manual_stopped) {
            continue;
        }
        if (context->last_check_ms != 0 && (now - context->last_check_ms) < r->interval_ms) {
            continue;
        }
        context->last_check_ms = now;

        int all_ok = 1;
        int any_checked = 0;

        if (r->n_sensors <= 0) {
            any_checked = 1;
            all_ok = 1;
        } else {
            if (context->workers == NULL) {
                context->n_workers = r->n_sensors;
                context->workers = (worker_t**) calloc((size_t) context->n_workers, sizeof(worker_t*));
                if (context->workers == NULL) {
                    continue;
                }
            }

            for (int s = 0; s < r->n_sensors; s++) {
                worker_t* worker = context->workers[s];
                if (worker == NULL) {
                    worker = (worker_t*) calloc(1, sizeof(worker_t));
                    if (worker == NULL) {
                        all_ok = 0;
                        continue;
                    }
                    worker->context = context;
                    worker->status = -10;
                    worker->worker_n = s;
                    worker->worker_args = strdup(r->state_line ? r->state_line : "");
                    strncpy(worker->worker_name, r->sensors[s], sizeof(worker->worker_name) - 1);
                    worker->worker_name[sizeof(worker->worker_name) - 1] = '\0';
                    context->workers[s] = worker;
                } else if (worker->status != -10) {
                    any_checked = 1;
                    if (worker->status != SUCCESS_STATUS) {
                        all_ok = 0;
                    }
                } else {
                    all_ok = 0;
                }

                if (!worker->in_flight) {
                    async_schedule_sensor(context, s);
                }
            }
        }

        if (any_checked) {
            if (all_ok) {
                if (should_auto_spawn(context)) {
                    async_start_process(context, i);
                }
                context->prev_state_ok = 1;
            } else {
                context->prev_state_ok = 0;
                if (context->running) {
                    async_stop_process(context);
                }
            }
        }
    }
}

void signal_handler(uv_signal_t* req, int signum)
{
    (void) signum;
    fprintf(stdout, "Stopping synapse service.\n");
    stop_all_processes();
    stop_switcher();
    uv_signal_stop(req);
    uv_stop(loop);
}

int event_loop(void)
{
    loop = uv_default_loop();

    uv_signal_t sigint, sigterm;
    uv_signal_init(loop, &sigint);
    uv_signal_start(&sigint, signal_handler, SIGINT);
    uv_signal_init(loop, &sigterm);
    uv_signal_start(&sigterm, signal_handler, SIGTERM);

    uv_timer_t timer_req;
    uv_timer_init(loop, &timer_req);
    uv_timer_start(&timer_req, main_cycle, TICK_INTERVAL_MS, TICK_INTERVAL_MS);

    start_switcher(loop, bind_host, bind_port, auth_token[0] ? auth_token : NULL);

    return uv_run(loop, UV_RUN_DEFAULT);
}

int main(int argc, char** argv)
{
    int state = BACKGROUND;
    char logpath[256] = DEFAULT_LOG_PATH;

    const char* env_token = getenv("SYNAPSE_TOKEN");
    if (env_token != NULL && env_token[0] != '\0') {
        strncpy(auth_token, env_token, sizeof(auth_token) - 1);
        auth_token[sizeof(auth_token) - 1] = '\0';
    }
    const char* env_host = getenv("SYNAPSE_BIND_HOST");
    if (env_host != NULL && env_host[0] != '\0') {
        strncpy(bind_host, env_host, sizeof(bind_host) - 1);
        bind_host[sizeof(bind_host) - 1] = '\0';
    }

    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            switch (argv[i][1]) {
                case 'f':
                    fprintf(stdout, "Starting synapse service on foreground.\n");
                    state = FOREGROUND;
                    break;
                case 'l':
                    if (i + 1 < argc) {
                        strncpy(logpath, argv[++i], sizeof(logpath) - 1);
                        logpath[sizeof(logpath) - 1] = '\0';
                    }
                    break;
                case 'c':
                    if (i + 1 < argc) {
                        strncpy(current_cfgpath, argv[++i], sizeof(current_cfgpath) - 1);
                        current_cfgpath[sizeof(current_cfgpath) - 1] = '\0';
                    }
                    break;
                case 'd':
                    if (i + 1 < argc) {
                        strncpy(current_confdir, argv[++i], sizeof(current_confdir) - 1);
                        current_confdir[sizeof(current_confdir) - 1] = '\0';
                    }
                    break;
                case 'n':
                    /* Kept for CLI compatibility; contexts now grow dynamically */
                    if (i + 1 < argc) {
                        ++i;
                    }
                    break;
                case 'b':
                    if (i + 1 < argc) {
                        strncpy(bind_host, argv[++i], sizeof(bind_host) - 1);
                        bind_host[sizeof(bind_host) - 1] = '\0';
                    }
                    break;
                case 'p':
                    if (i + 1 < argc) {
                        bind_port = (uint16_t) atoi(argv[++i]);
                    }
                    break;
                case 't':
                    if (i + 1 < argc) {
                        strncpy(auth_token, argv[++i], sizeof(auth_token) - 1);
                        auth_token[sizeof(auth_token) - 1] = '\0';
                    }
                    break;
                default:
                    fprintf(stderr, "Usage: %s [-f] [-c <cfg>] [-d <conf.d>] [-l <log>] [-b <host>] [-p <port>] [-t <token>]\n", argv[0]);
                    exit(EXIT_FAILURE);
            }
        }
    }

    if (state == BACKGROUND) {
        pid_t process_id = fork();
        if (process_id < 0) exit(EXIT_FAILURE);
        if (process_id > 0) {
            fprintf(stderr, "Starting synapse service at %d.\n", process_id);
            exit(EXIT_SUCCESS);
        }
        umask(0);
        if (setsid() < 0) exit(EXIT_FAILURE);
    }

    if (strcmp(logpath, "-") != 0) {
        freopen(logpath, "a", stderr);
    }
    fprintf(stderr, "Starting reading configuration on %s.\n", current_cfgpath);
    if (load_config(current_cfgpath, current_confdir[0] ? current_confdir : NULL,
                    &contexts, &active_contexts, &max_contexts) != 0) {
        exit(EXIT_FAILURE);
    }
    return event_loop();
}
