#include "syn.h"

extern char** environ;

context_t* find_context(const char* name)
{
    if (contexts == NULL || name == NULL || name[0] == '\0') {
        return NULL;
    }
    for (int i = 0; i < active_contexts; i++) {
        if (strcmp(contexts[i].config.name, name) == 0) {
            return &contexts[i];
        }
    }
    return NULL;
}

static char** build_merged_env(const config_t* cfg)
{
    if (cfg->n_env <= 0) {
        return NULL;
    }

    size_t base_count = 0;
    if (environ != NULL) {
        while (environ[base_count] != NULL) {
            base_count++;
        }
    }

    char** env = (char**) calloc(base_count + (size_t) cfg->n_env + 1, sizeof(char*));
    if (env == NULL) {
        return NULL;
    }

    size_t out = 0;
    for (size_t i = 0; i < base_count; i++) {
        env[out++] = strdup(environ[i]);
    }

    for (int j = 0; j < cfg->n_env; j++) {
        const char* kv = cfg->env_vars[j];
        const char* eq = strchr(kv, '=');
        if (eq == NULL) {
            continue;
        }
        size_t key_len = (size_t) (eq - kv);
        int replaced = 0;
        for (size_t i = 0; i < out; i++) {
            if (strncmp(env[i], kv, key_len) == 0 && env[i][key_len] == '=') {
                free(env[i]);
                env[i] = strdup(kv);
                replaced = 1;
                break;
            }
        }
        if (!replaced) {
            env[out++] = strdup(kv);
        }
    }
    env[out] = NULL;
    return env;
}

static void free_env(char** env)
{
    if (env == NULL) {
        return;
    }
    for (size_t i = 0; env[i] != NULL; i++) {
        free(env[i]);
    }
    free(env);
}

static void on_proc_close(uv_handle_t* handle)
{
    proc_handle_t* ph = (proc_handle_t*) handle->data;
    free(ph);
}

void async_end_process(uv_process_t* child_req, int64_t exit_status, int term_signal)
{
    proc_handle_t* ph = (proc_handle_t*) child_req->data;
    context_t* restart_ctx = NULL;

    if (ph != NULL && ph->context != NULL && ph->context->active_proc == ph) {
        context_t* ctx = ph->context;
        fprintf(stderr, "[%s] Process (pid=%d) exited with status %lld, signal %d\n",
                ctx->config.name,
                ctx->pid,
                (long long) exit_status,
                term_signal);
        ctx->running = 0;
        ctx->pid = 0;
        ctx->active_proc = NULL;
        ctx->last_exit_status = exit_status;
        ctx->last_term_signal = term_signal;
        if (ctx->pending_restart) {
            ctx->pending_restart = 0;
            restart_ctx = ctx;
        }
    } else {
        fprintf(stderr, "Process exited with status %lld, signal %d\n",
                (long long) exit_status, term_signal);
    }

    uv_close((uv_handle_t*) child_req, on_proc_close);

    if (restart_ctx != NULL && !restart_ctx->manual_stopped) {
        async_start_process(restart_ctx, 0);
    }
}

void async_start_process(context_t* context, int i)
{
    (void) i;
    if (context == NULL) {
        return;
    }
    if (context->running || context->active_proc != NULL) {
        return;
    }

    config_t* cfg = &context->config;
    if (cfg->command_argv == NULL || cfg->command_argc <= 0 || cfg->command_argv[0] == NULL) {
        return;
    }

    proc_handle_t* ph = (proc_handle_t*) calloc(1, sizeof(proc_handle_t));
    if (ph == NULL) {
        return;
    }
    ph->context = context;
    ph->generation = ++context->generation;
    ph->uv_proc.data = ph;

    char** merged_env = build_merged_env(cfg);

    uv_process_options_t options;
    memset(&options, 0, sizeof(options));
    options.exit_cb = async_end_process;
    options.file = cfg->command_argv[0];
    options.args = cfg->command_argv;
    if (cfg->workdir != NULL && cfg->workdir[0] != '\0') {
        options.cwd = cfg->workdir;
    }
    if (merged_env != NULL) {
        options.env = merged_env;
    }

    int r = uv_spawn(loop, &ph->uv_proc, &options);
    free_env(merged_env);

    if (r != 0) {
        fprintf(stderr, "[%s] Spawn error (%s): %s\n",
                cfg->name, cfg->command_argv[0], uv_strerror(r));
        free(ph);
        return;
    }

    context->active_proc = ph;
    context->running = 1;
    context->has_run = 1;
    context->pid = ph->uv_proc.pid;
    fprintf(stderr, "[%s] Launched process with PID %d: %s\n",
            cfg->name, context->pid, cfg->command_line ? cfg->command_line : cfg->command_argv[0]);
}

void async_stop_process(context_t* context)
{
    if (context == NULL || context->active_proc == NULL) {
        return;
    }
    fprintf(stderr, "[%s] Stopping process PID %d\n", context->config.name, context->pid);
    uv_process_kill(&context->active_proc->uv_proc, SIGTERM);
}

void stop_all_processes(void)
{
    if (contexts == NULL) {
        return;
    }
    for (int i = 0; i < active_contexts; i++) {
        if (contexts[i].active_proc != NULL) {
            uv_process_kill(&contexts[i].active_proc->uv_proc, SIGTERM);
        }
    }
}
