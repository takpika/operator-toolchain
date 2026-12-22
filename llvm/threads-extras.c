// liboperator-threads.a: what programs built for wasm32-wasip1-threads (-pthread) get on top of wasi-sdk's libc, which
// leaves out temporary files ("WASI has no temp directories"); the app's folder has room for them, as the wasm32-wasip3
// libc's programs do. Linked into every such program by entry.cpp; data.sh declares them in its stdlib.h.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

// Replaces the six X before `suffix` characters at the end of `name`; -1 (EINVAL) if they aren't there.
static int fill(char *name, int suffix) {
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    size_t length = strlen(name);
    if (suffix < 0 || length < (size_t)suffix + 6 || memcmp(name + length - suffix - 6, "XXXXXX", 6) != 0) {
        errno = EINVAL;
        return -1;
    }
    unsigned char random[6];
    if (getentropy(random, sizeof random) != 0)
        return -1;
    char *x = name + length - suffix - 6;
    for (int i = 0; i < 6; i++)
        x[i] = letters[random[i] % (sizeof letters - 1)];
    return 0;
}

int mkostemps(char *name, int suffix, int flags) {
    size_t length = strlen(name);
    for (int tries = 0; tries < 100; tries++) {
        if (fill(name, suffix) != 0)
            return -1;
        int fd = open(name, O_RDWR | O_CREAT | O_EXCL | flags, 0600);
        if (fd >= 0 || errno != EEXIST)
            return fd;
        memcpy(name + length - suffix - 6, "XXXXXX", 6);
    }
    errno = EEXIST;
    return -1;
}

int mkstemp(char *name) { return mkostemps(name, 0, 0); }
int mkostemp(char *name, int flags) { return mkostemps(name, 0, flags); }
int mkstemps(char *name, int suffix) { return mkostemps(name, suffix, 0); }

char *mkdtemp(char *name) {
    size_t length = strlen(name);
    for (int tries = 0; tries < 100; tries++) {
        if (fill(name, 0) != 0)
            return NULL;
        if (mkdir(name, 0700) == 0)
            return name;
        if (errno != EEXIST)
            return NULL;
        memcpy(name + length - 6, "XXXXXX", 6);
    }
    errno = EEXIST;
    return NULL;
}
