#ifndef SYN_H
#define SYN_H

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#include <sys/stat.h>
#include <sys/types.h>

#include <uv.h>

#define BACKGROUND 0
#define FOREGROUND 1
#define MAX_SENSORS 8
#define MAX_ENV_VARS 32
#define SUCCESS_STATUS 0
#define FAILURE_STATUS 1
#define DEFAULT_MAX_CONTEXT 32
#define DEFAULT_MAX_PROCESS 8
#define DEFAULT_INTERVAL_MS 2000
#define MIN_INTERVAL_MS 100
#define TICK_INTERVAL_MS 200
#define DEFAULT_LOG_PATH "synapse.log"
#define DEFAULT_CONFIGURATION_PATH "default.cfg"
#define DEFAULT_SWITCHER_PATH "/tmp/synapse.access"
#define DEFAULT_SWITCHER_HOST "0.0.0.0"
#define DEFAULT_SWITCHER_PORT 9460

typedef struct context_s context_t;

typedef enum {
    CTX_TYPE_DAEMON = 0,
    CTX_TYPE_ONESHOT = 1
} ctx_type_t;

typedef enum {
    CTX_RESTART_ALWAYS = 0,
    CTX_RESTART_ON_FAILURE = 1,
    CTX_RESTART_NEVER = 2
} ctx_restart_t;

typedef struct {
    char name[64];
    char* command_line;
    char** command_argv;
    int command_argc;
    char* state_line;
    char* sensors[MAX_SENSORS];
    int n_sensors;
    ctx_type_t type;
    ctx_restart_t restart;
    int restart_explicit;
    uint64_t interval_ms;
    char* workdir;
    char* group;
    char* env_vars[MAX_ENV_VARS];
    int n_env;
    int enabled;
} config_t;

typedef struct {
    uv_work_t req;
    context_t* context;
    int status;
    int worker_n;
    int in_flight;
    int orphaned;
    char worker_name[256];
    char* worker_args;
} worker_t;

typedef struct {
    uv_process_t uv_proc;
    context_t* context;
    uint64_t generation;
} proc_handle_t;

struct context_s {
    config_t config;
    void* data;
    int n_workers;
    worker_t** workers;
    proc_handle_t* active_proc;
    int running;
    int pid;
    int manual_stopped;
    int pending_restart;
    int has_run;
    int prev_state_ok;
    int64_t last_exit_status;
    int last_term_signal;
    uint64_t last_check_ms;
    uint64_t generation;
};

extern context_t* contexts;
extern int active_contexts;
extern int max_contexts;
extern char current_cfgpath[256];
extern char current_confdir[256];
extern uv_loop_t* loop;
extern int64_t counter;

typedef int (*init_sensor_function)(int args, char** buffer);

void async_start_sensor(uv_work_t* req_dyn);
void async_stop_sensor(uv_work_t* req, int status);
void async_schedule_sensor(context_t* context, int i);

void async_start_process(context_t* context, int i);
void async_stop_process(context_t* context);
void stop_all_processes(void);
void async_end_process(uv_process_t* child_req, int64_t exit_status, int term_signal);

context_t* find_context(const char* name);

void main_cycle(uv_timer_t* handle);

#endif /* SYN_H */
