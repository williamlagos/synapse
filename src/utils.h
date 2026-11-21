#ifndef UTILS_H
#define UTILS_H

#include "syn.h"

void signal_handler(uv_signal_t* req, int signum);
char** parse_command_argv(const char* cmdline, int* out_argc);
void free_argv(char** argv);
void free_config(config_t* cfg);
void free_context_workers(context_t* ctx);
int load_config(const char* filename, const char* confdir, context_t** out_contexts, int* out_count, int* out_cap);
int reload_config(const char* filename, const char* confdir);

#endif /* UTILS_H */
