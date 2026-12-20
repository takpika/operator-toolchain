// Shell commands for the tools (system, popen, kati's recipes): each runs in the app's shell (`sh -c`: sh is an alias
// of its operator-sh, mvdan.cc/sh, of which any number run at once) as an ios_system command of its own.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

int ios_system(const char *command);
pid_t ios_fork(void);
int ios_getCommandStatus(void);
pthread_t ios_getThreadId(pid_t pid);
void ios_releaseThreadId(pid_t pid);
void ios_storeThreadId(pthread_t thread);
pid_t ios_currentPid(void);
void ios_setStreams(FILE *input, FILE *output, FILE *errors);
extern __thread FILE *thread_stdin;
extern __thread FILE *thread_stdout;
extern __thread FILE *thread_stderr;

/// ios_waitpid without spinning on a core: sleeps between checks. A pid still not started after 2 seconds belongs to a
/// command that never will be. ios_fork holds ios_system's pid lock until a command stores its thread there, so this
/// thread is stored in its place (which unlocks) before the pid ends.
static void wait_for(pid_t pid) {
    for (int unstarted = 0; ios_getThreadId(pid) != 0; usleep(1000)) {
        if ((long)ios_getThreadId(pid) == -1 && ++unstarted > 2000) {
            if (ios_currentPid() == pid) ios_storeThreadId(pthread_self());
            ios_releaseThreadId(pid);
            return;
        }
    }
}

static FILE *copy(FILE *stream, const char *mode) {
    fflush(stream);
    int descriptor = dup(fileno(stream));
    return descriptor < 0 ? NULL : fdopen(descriptor, mode);
}

/// Runs `command` in the shell with these streams and returns its exit code, on copies of them; `errors` may be
/// `output`.
int operator_run_shell(const char *command, FILE *input, FILE *output, FILE *errors) {
    // ios_system takes the text between two record separators (0x1e) as one literal argument.
    if (strchr(command, '\x1e')) return 127;
    // Named operator-sh, not sh: ios_system closes some of the streams of a command named sh itself, not all (two
    // descriptors stayed open a command; the app had 2048 open when a build of FFmpeg ended it). Under its own name it
    // closes none, so these copies are closed below, as the shell does for each command (shell/exec.c).
    size_t length = strlen(command) + sizeof("operator-sh -c \x1e\x1e");
    char *line = malloc(length);
    if (!line) return 127;
    snprintf(line, length, "operator-sh -c \x1e%s\x1e", command);
    FILE *in = copy(input, "r"), *out = copy(output, "w");
    FILE *err = errors == output ? out : copy(errors, "w");
    if (!in || !out || !err) {
        if (in) fclose(in);
        if (out) fclose(out);
        if (err && err != out) fclose(err);
        free(line);
        return 127;
    }
    FILE *savedIn = thread_stdin, *savedOut = thread_stdout, *savedErr = thread_stderr;
    // ios_system gives a command this thread's streams, and the session's to commands it starts.
    ios_setStreams(in, out, err);
    thread_stdin = in;
    thread_stdout = out;
    thread_stderr = err;
    // ios_system can return while the shell still runs: wait for it, then take its status (as ios_system does for &&).
    pid_t pid = ios_fork();
    ios_system(line);
    wait_for(pid);
    int code = ios_getCommandStatus();
    ios_setStreams(savedIn, savedOut, savedErr);
    thread_stdin = savedIn;
    thread_stdout = savedOut;
    thread_stderr = savedErr;
    fclose(in);
    fclose(out);
    if (err != out) fclose(err);
    free(line);
    return code;
}

/// Returns a wait status, as system() does.
int operator_system(const char *command) {
    if (!command) return 1;
    int code = operator_run_shell(command, thread_stdin, thread_stdout, thread_stderr);
    return (code & 0xff) << 8;
}

/// Reading only: the command runs to completion first, its output in a temporary file, so a shell still finishing in
/// the background (as with ios_popen) cannot overlap the next one.
FILE *operator_popen(const char *command, const char *mode) {
    if (mode[0] != 'r') return NULL;
    FILE *output = tmpfile();
    if (!output) return NULL;
    operator_run_shell(command, thread_stdin, output, thread_stderr);
    rewind(output);
    return output;
}

/// The exit status is not kept.
int operator_pclose(FILE *stream) { return fclose(stream) == 0 ? 0 : -1; }
