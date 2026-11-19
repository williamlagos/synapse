#include "utils.h"
#include <ctype.h>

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
                if (quote == '"' && *p == '\\' && p[1] != '\0') {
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
    for (int i = 0; i < cfg->n_sensors && i < MAX_SENSORS; i++) {
        free(cfg->sensors[i]);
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

int load_config(const char* filename, context_t** out_contexts, int* out_count, int* out_cap)
{
    FILE* f = fopen(filename, "r");
    if (f == NULL) {
        fprintf(stderr, "Failed to open configuration file: %s\n", filename);
        return -1;
    }

    int cap = DEFAULT_MAX_CONTEXT;
    int count = 0;
    context_t* arr = (context_t*) calloc((size_t) cap, sizeof(context_t));
    if (arr == NULL) {
        fclose(f);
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
            if (count >= cap) {
                int new_cap = cap * 2;
                context_t* grown = (context_t*) realloc(arr, (size_t) new_cap * sizeof(context_t));
                if (grown == NULL) {
                    for (int i = 0; i < count; i++) {
                        free_config(&arr[i].config);
                    }
                    free(arr);
                    fclose(f);
                    return -1;
                }
                memset(grown + cap, 0, (size_t) (new_cap - cap) * sizeof(context_t));
                arr = grown;
                cap = new_cap;
            }
            r = &arr[count].config;
            memset(r, 0, sizeof(config_t));
            size_t sec_len = (size_t) (close_br - (line + 1));
            if (sec_len >= sizeof(r->name)) {
                sec_len = sizeof(r->name) - 1;
            }
            memcpy(r->name, line + 1, sec_len);
            r->name[sec_len] = '\0';
            count++;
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
        }
    }

    fclose(f);
    *out_contexts = arr;
    *out_count = count;
    if (out_cap) {
        *out_cap = cap;
    }
    return 0;
}

int reload_config(const char* filename)
{
    context_t* new_contexts = NULL;
    int new_count = 0;
    int new_cap = 0;

    if (load_config(filename, &new_contexts, &new_count, &new_cap) != 0) {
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
