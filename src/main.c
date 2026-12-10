#include <stdio.h>

#include "fastdedup/cli.h"
#include "fastdedup/platform.h"

int main(int argc, char **argv) {
    fd_console_init();
    int uargc;
    char **uargv;
    if (fd_utf8_argv(argc, argv, &uargc, &uargv) != FD_OK) {
        fputs("fastdedup: cannot read the command line\n", stderr);
        return FD_EXIT_USAGE;
    }
    return fd_app_main(uargc, uargv);
}
