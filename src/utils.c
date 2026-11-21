#include "utils.h"
#include <ctype.h>
#include <dirent.h>
#include <libgen.h>

#define MAX_LINE_LEN 1024

static const char* resolve_impulse_sensor(void)
{
    static char resolved[512];

    const char* plugin_dir = getenv("SYNAPSE_PLUGIN_DIR");
    if (plugin_dir != NULL && plugin_dir[0] != '\0') {
        const char* exts[] = { "so", "dylib" };
        for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
            snprintf(resolved, sizeof(resolved), "%s/libimpulse.%s", plugin_dir, exts[i]);
            if (access(resolved, R_OK) == 0) {
                return resolved;
            }
        }
    }

    const char* candidates[] = {
        "./libimpulse.so",
        "./libimpulse.dylib",
#ifdef SYNAPSE_LIBDIR
        SYNAPSE_LIBDIR "/libimpulse.so",
        SYNAPSE_LIBDIR "/libimpulse.dylib",
#endif
        "/usr/local/lib/libimpulse.so",
        "/usr/local/lib/libimpulse.dylib",
        "/usr/lib/libimpulse.so",
        "/usr/lib64/libimpulse.so",
        "/usr/lib/aarch64-linux-gnu/libimpulse.so",
        "/usr/lib/arm-linux-gnueabihf/libimpulse.so",
    };

    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (access(candidates[i], R_OK) == 0) {
            return candidates[i];
        }
    }

#ifdef __APPLE__
    return "libimpulse.dylib";
#else
    return "libimpulse.so";
#endif
}

static char* trim_whitespace(char* str)
{
    while (*str && isspace((unsigned char) *str)) {
        str++;
    }
    size_t len = strlen(str);
    while (len > 0 && isspace((unsigned char) str[len - 1])) {
        str[--len] = '\0';
    }
    return str;
}

static void init_config_defaults(config_t* cfg, const char* name)
{
    memset(cfg, 0, sizeof(config_t));
    strncpy(cfg->name, name, sizeof(cfg->name) - 1);
    cfg->name[sizeof(cfg->name) - 1] = '\0';
    cfg->type = CTX_TYPE_DAEMON;
    cfg->restart = CTX_RESTART_ALWAYS;
    cfg->restart_explicit = 0;
    cfg->interval_ms = DEFAULT_INTERVAL_MS;
    cfg->enabled = 1;
}

char** parse_command_argv(const char* cmdline, int* out_argc)
{
    if (out_argc) {
        *out_argc = 0;
    }
    if (cmdline == NULL) {
        return NULL;
    }

    int cap = 8;
    int argc = 0;
    char** argv = (char**) calloc((size_t) cap, sizeof(char*));
    if (argv == NULL) {
        return NULL;
    }

    const char* p = cmdline;
    while (*p != '\0') {
        while (*p && isspace((unsigned char) *p)) {
            p++;
        }
        if (*p == '\0') {
            break;
        }

        size_t buf_cap = 64;
        size_t buf_len = 0;
        char* tok = (char*) malloc(buf_cap);
        if (tok == NULL) {
            free_argv(argv);
            return NULL;
        }

        char quote = '\0';
        while (*p != '\0') {
            if (quote != '\0') {
                if (*p == quote) {
                    quote = '\0';
                    p++;
                    continue;
                }
                if (quote == '"' && *p == '\\' && (p[1] == '"' || p[1] == '\\')) {
                    p++;
                }
            } else {
                if (isspace((unsigned char) *p)) {
                    break;
                }
                if (*p == '\'' || *p == '"') {
                    quote = *p++;
                    continue;
                }
                if (*p == '\\' && p[1] != '\0') {
                    p++;
                }
            }

            if (buf_len + 1 >= buf_cap) {
                buf_cap *= 2;
                char* grown = (char*) realloc(tok, buf_cap);
                if (grown == NULL) {
                    free(tok);
                    free_argv(argv);
                    return NULL;
                }
                tok = grown;
            }
            tok[buf_len++] = *p++;
        }
        tok[buf_len] = '\0';

        if (argc + 2 > cap) {
            cap *= 2;
            char** grown = (char**) realloc(argv, (size_t) cap * sizeof(char*));
            if (grown == NULL) {
                free(tok);
                free_argv(argv);
                return NULL;
            }
            argv = grown;
        }
        argv[argc++] = tok;
        argv[argc] = NULL;
    }

    if (argc == 0) {
        free(argv);
        return NULL;
    }

    if (out_argc) {
        *out_argc = argc;
    }
    return argv;
}

void free_argv(char** argv)
{
    if (argv == NULL) {
        return;
    }
    for (int i = 0; argv[i] != NULL; i++) {
        free(argv[i]);
    }
    free(argv);
}

void free_config(config_t* cfg)
{
    if (cfg == NULL) {
        return;
    }
    free(cfg->command_line);
    free_argv(cfg->command_argv);
    free(cfg->state_line);
    free(cfg->workdir);
    free(cfg->group);
    for (int i = 0; i < cfg->n_sensors && i < MAX_SENSORS; i++) {
        free(cfg->sensors[i]);
    }
    for (int i = 0; i < cfg->n_env && i < MAX_ENV_VARS; i++) {
        free(cfg->env_vars[i]);
    }
    memset(cfg, 0, sizeof(config_t));
}

void free_context_workers(context_t* ctx)
{
    if (ctx == NULL || ctx->workers == NULL) {
        return;
    }
    for (int s = 0; s < ctx->n_workers; s++) {
        worker_t* w = ctx->workers[s];
        if (w == NULL) {
            continue;
        }
        if (w->in_flight) {
            w->orphaned = 1;
            w->context = NULL;
        } else {
            free(w->worker_args);
            free(w);
        }
    }
    free(ctx->workers);
    ctx->workers = NULL;
    ctx->n_workers = 0;
}

static int parse_bool(const char* value)
{
    if (strcmp(value, "1") == 0 || strcmp(value, "true") == 0 ||
        strcmp(value, "yes") == 0 || strcmp(value, "on") == 0) {
        return 1;
    }
    return 0;
}

static int parse_config_file(const char* filename, context_t** arr_ptr, int* count_ptr, int* cap_ptr)
{
    FILE* f = fopen(filename, "r");
    if (f == NULL) {
        return -1;
    }

    config_t* r = NULL;
    char line_buf[MAX_LINE_LEN];

    while (fgets(line_buf, sizeof(line_buf), f) != NULL) {
        char* line = trim_whitespace(line_buf);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') {
            continue;
        }

        if (line[0] == '[') {
            char* close_br = strchr(line, ']');
            if (close_br == NULL || close_br <= line + 1) {
                continue;
            }
            char sec_name[64];
            size_t sec_len = (size_t) (close_br - (line + 1));
            if (sec_len >= sizeof(sec_name)) {
                sec_len = sizeof(sec_name) - 1;
            }
            memcpy(sec_name, line + 1, sec_len);
            sec_name[sec_len] = '\0';

            /* Override existing section with same name if present */
            int existing = -1;
            for (int i = 0; i < *count_ptr; i++) {
                if (strcmp((*arr_ptr)[i].config.name, sec_name) == 0) {
                    existing = i;
                    break;
                }
            }

            if (existing >= 0) {
                r = &(*arr_ptr)[existing].config;
                free_config(r);
                init_config_defaults(r, sec_name);
            } else {
                if (*count_ptr >= *cap_ptr) {
                    int new_cap = (*cap_ptr) * 2;
                    context_t* grown = (context_t*) realloc(*arr_ptr, (size_t) new_cap * sizeof(context_t));
                    if (grown == NULL) {
                        fclose(f);
                        return -1;
                    }
                    memset(grown + (*cap_ptr), 0, (size_t) (new_cap - (*cap_ptr)) * sizeof(context_t));
                    *arr_ptr = grown;
                    *cap_ptr = new_cap;
                }
                r = &(*arr_ptr)[*count_ptr].config;
                init_config_defaults(r, sec_name);
                (*count_ptr)++;
            }
            continue;
        }

        if (r == NULL) {
            continue;
        }

        char* eq = strchr(line, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        char* key = trim_whitespace(line);
        char* value = trim_whitespace(eq + 1);

        if (strcmp(key, "command") == 0) {
            free(r->command_line);
            free_argv(r->command_argv);
            r->command_line = strdup(value);
            r->command_argv = parse_command_argv(value, &r->command_argc);
        } else if (strcmp(key, "sensors") == 0) {
            for (int i = 0; i < r->n_sensors; i++) {
                free(r->sensors[i]);
                r->sensors[i] = NULL;
            }
            int s_count = 0;
            char* dup = strdup(value);
            if (dup != NULL) {
                char* saveptr = NULL;
                char* v = strtok_r(dup, ",", &saveptr);
                while (v != NULL && s_count < MAX_SENSORS) {
                    char* trimmed = trim_whitespace(v);
                    if (trimmed[0] != '\0') {
                        r->sensors[s_count++] = strdup(trimmed);
                    }
                    v = strtok_r(NULL, ",", &saveptr);
                }
                free(dup);
            }
            r->n_sensors = s_count;
        } else if (strcmp(key, "state") == 0) {
            free(r->state_line);
            r->state_line = strdup(value);
            if (r->n_sensors == 0) {
                r->sensors[0] = strdup(resolve_impulse_sensor());
                r->n_sensors = 1;
            }
        } else if (strcmp(key, "type") == 0) {
            if (strcmp(value, "oneshot") == 0) {
                r->type = CTX_TYPE_ONESHOT;
                if (!r->restart_explicit) {
                    r->restart = CTX_RESTART_NEVER;
                }
            } else {
                r->type = CTX_TYPE_DAEMON;
                if (!r->restart_explicit) {
                    r->restart = CTX_RESTART_ALWAYS;
                }
            }
        } else if (strcmp(key, "restart") == 0) {
            r->restart_explicit = 1;
            if (strcmp(value, "never") == 0 || strcmp(value, "no") == 0) {
                r->restart = CTX_RESTART_NEVER;
            } else if (strcmp(value, "on-failure") == 0) {
                r->restart = CTX_RESTART_ON_FAILURE;
            } else {
                r->restart = CTX_RESTART_ALWAYS;
            }
        } else if (strcmp(key, "interval") == 0) {
            long ms = atol(value);
            if (ms < MIN_INTERVAL_MS) {
                ms = MIN_INTERVAL_MS;
            }
            r->interval_ms = (uint64_t) ms;
        } else if (strcmp(key, "workdir") == 0) {
            free(r->workdir);
            r->workdir = strdup(value);
        } else if (strcmp(key, "group") == 0) {
            free(r->group);
            r->group = strdup(value);
        } else if (strcmp(key, "env") == 0) {
            if (strchr(value, '=') != NULL && r->n_env < MAX_ENV_VARS) {
                r->env_vars[r->n_env++] = strdup(value);
            }
        } else if (strcmp(key, "enabled") == 0) {
            r->enabled = parse_bool(value);
        }
    }

    fclose(f);
    return 0;
}

static int compare_strings(const void* a, const void* b)
{
    const char* sa = *(const char* const*) a;
    const char* sb = *(const char* const*) b;
    return strcmp(sa, sb);
}

static void load_conf_d(const char* confdir, context_t** arr_ptr, int* count_ptr, int* cap_ptr)
{
    if (confdir == NULL || confdir[0] == '\0') {
        return;
    }
    DIR* dir = opendir(confdir);
    if (dir == NULL) {
        return;
    }

    char** files = NULL;
    size_t n_files = 0;
    size_t cap_files = 0;

    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL) {
        const char* name = ent->d_name;
        size_t len = strlen(name);
        if (len < 5 || strcmp(name + len - 4, ".cfg") != 0) {
            continue;
        }
        if (n_files >= cap_files) {
            cap_files = cap_files == 0 ? 16 : cap_files * 2;
            char** grown = (char**) realloc(files, cap_files * sizeof(char*));
            if (grown == NULL) {
                break;
            }
            files = grown;
        }
        files[n_files++] = strdup(name);
    }
    closedir(dir);

    if (n_files > 1) {
        qsort(files, n_files, sizeof(char*), compare_strings);
    }

    for (size_t i = 0; i < n_files; i++) {
        char fullpath[512];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", confdir, files[i]);
        fprintf(stderr, "Loading drop-in configuration: %s\n", fullpath);
        parse_config_file(fullpath, arr_ptr, count_ptr, cap_ptr);
        free(files[i]);
    }
    free(files);
}

int load_config(const char* filename, const char* confdir, context_t** out_contexts, int* out_count, int* out_cap)
{
    int cap = DEFAULT_MAX_CONTEXT;
    int count = 0;
    context_t* arr = (context_t*) calloc((size_t) cap, sizeof(context_t));
    if (arr == NULL) {
        return -1;
    }

    if (parse_config_file(filename, &arr, &count, &cap) != 0) {
        fprintf(stderr, "Failed to open configuration file: %s\n", filename);
        for (int i = 0; i < count; i++) {
            free_config(&arr[i].config);
        }
        free(arr);
        return -1;
    }

    char derived_dir[512];
    const char* effective_confdir = confdir;
    if (effective_confdir == NULL || effective_confdir[0] == '\0') {
        char* path_copy = strdup(filename);
        if (path_copy != NULL) {
            char* dir = dirname(path_copy);
            snprintf(derived_dir, sizeof(derived_dir), "%s/conf.d", dir);
            effective_confdir = derived_dir;
            free(path_copy);
        }
    }
    load_conf_d(effective_confdir, &arr, &count, &cap);

    for (int i = 0; i < count; i++) {
        if (!arr[i].config.enabled) {
            arr[i].manual_stopped = 1;
        }
    }

    *out_contexts = arr;
    *out_count = count;
    if (out_cap) {
        *out_cap = cap;
    }
    return 0;
}

int reload_config(const char* filename, const char* confdir)
{
    context_t* new_contexts = NULL;
    int new_count = 0;
    int new_cap = 0;

    if (load_config(filename, confdir, &new_contexts, &new_count, &new_cap) != 0) {
        return -1;
    }

    if (contexts != NULL) {
        for (int i = 0; i < active_contexts; i++) {
            if (contexts[i].active_proc != NULL) {
                contexts[i].active_proc->context = NULL;
                uv_process_kill(&contexts[i].active_proc->uv_proc, SIGTERM);
                contexts[i].active_proc = NULL;
                contexts[i].running = 0;
                contexts[i].pid = 0;
            }
            free_context_workers(&contexts[i]);
            free_config(&contexts[i].config);
        }
        free(contexts);
    }

    contexts = new_contexts;
    active_contexts = new_count;
    max_contexts = new_cap;
    return 0;
}
