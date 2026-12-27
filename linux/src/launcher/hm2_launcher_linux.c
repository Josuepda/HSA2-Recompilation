/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_launcher_linux.c — Native Linux x86_64 ELF Launcher Executable
 *
 * Resolves its own directory via /proc/self/exe and launches the GTK3
 * configuration & mod manager UI (tools/hm2_launcher_ui.py).
 */
#if defined(__linux__)

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    char exe_path[PATH_MAX] = {0};
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (n <= 0) {
        fprintf(stderr, "[HM2 LAUNCHER] Failed to resolve /proc/self/exe\n");
        return 1;
    }
    exe_path[n] = '\0';

    char *slash = strrchr(exe_path, '/');
    if (slash) *slash = '\0';

    char ui_script[PATH_MAX];
    snprintf(ui_script, sizeof(ui_script), "%s/tools/hm2_launcher_ui.py", exe_path);

    if (access(ui_script, R_OK) != 0) {
        fprintf(stderr, "[HM2 LAUNCHER] Missing UI script: %s\n", ui_script);
        return 1;
    }

    char *py_argv[] = { "python3", ui_script, NULL };
    execvp("python3", py_argv);
    perror("[HM2 LAUNCHER] Failed to execute python3");
    return 1;
}

#endif /* __linux__ */
