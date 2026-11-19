#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#define DEFAULT_COMMAND_PATH "cat worked.file"
#define IMPULSE_MAX_CMD 1024
#define VERSION "0.2"

int start(int max, char** buffer)
{
    char cmd[IMPULSE_MAX_CMD];
    cmd[0] = '\0';

    if (max < 2 && max > 0) {
        snprintf(cmd, sizeof(cmd), "%s", DEFAULT_COMMAND_PATH);
    } else if (max == 0) {
        if (buffer == NULL || buffer[0] == NULL || buffer[0][0] == '\0') {
            return EXIT_FAILURE;
        }
        snprintf(cmd, sizeof(cmd), "%s", buffer[0]);
    } else {
        size_t offset = 0;
        for (int i = 1; i < max && offset < sizeof(cmd) - 1; i++) {
            if (buffer[i] == NULL) {
                continue;
            }
            int written = snprintf(cmd + offset, sizeof(cmd) - offset, "%s%s",
                                   (i > 1) ? " " : "", buffer[i]);
            if (written < 0) {
                break;
            }
            if ((size_t) written >= sizeof(cmd) - offset) {
                offset = sizeof(cmd) - 1;
                break;
            }
            offset += (size_t) written;
        }
    }

    FILE* f = popen(cmd, "r");
    if (f == NULL) {
        fprintf(stderr, "impulse: failed to run command: %s\n", cmd);
        return EXIT_FAILURE;
    }

    /* Drain output to avoid SIGPIPE in the child process */
    char drain[256];
    while (fread(drain, 1, sizeof(drain), f) > 0) {
    }

    int pstatus = pclose(f);
    if (pstatus == -1) {
        return EXIT_FAILURE;
    }
    if (WIFEXITED(pstatus)) {
        return WEXITSTATUS(pstatus);
    }
    return EXIT_FAILURE;
}
