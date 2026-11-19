#include "syn.h"

static void on_proc_close(uv_handle_t* handle)
{
    proc_handle_t* ph = (proc_handle_t*) handle->data;
    free(ph);
}

void async_end_process(uv_process_t* child_req, int64_t exit_status, int term_signal)
{
    proc_handle_t* ph = (proc_handle_t*) child_req->data;
    if (ph != NULL && ph->context != NULL && ph->context->active_proc == ph) {
        fprintf(stderr, "[%s] Process (pid=%d) exited with status %lld, signal %d\n",
                ph->context->config.name,
                ph->context->pid,
                (long long) exit_status,
                term_signal);
        ph->context->running = 0;
        ph->context->pid = 0;
        ph->context->active_proc = NULL;
        ph->context->last_exit_status = exit_status;
        ph->context->last_term_signal = term_signal;
    } else {
        fprintf(stderr, "Process exited with status %lld, signal %d\n",
                (long long) exit_status, term_signal);
    }
    uv_close((uv_handle_t*) child_req, on_proc_close);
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

    uv_process_options_t options;
    memset(&options, 0, sizeof(options));
    options.exit_cb = async_end_process;
    options.file = cfg->command_argv[0];
    options.args = cfg->command_argv;

    int r = uv_spawn(loop, &ph->uv_proc, &options);
    if (r != 0) {
        fprintf(stderr, "[%s] Spawn error (%s): %s\n",
                cfg->name, cfg->command_argv[0], uv_strerror(r));
        free(ph);
        return;
    }

    context->active_proc = ph;
    context->running = 1;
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
