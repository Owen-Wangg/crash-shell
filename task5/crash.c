#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/types.h>

#define MAXLINE 1024
#define MAXJOBS 32
#define MSGLEN (MAXLINE + 128)

typedef struct {
    bool used;              //slot holds a live (running or suspended) job
    bool running;           //false if suspended
    pid_t pid;
    int job_id;
    char name[MAXLINE + 1]; //program name only, no arguments
} job_t;

//the job table is shared with the SIGCHLD handler: main code must block
//SIGCHLD around every access, and the handler only uses async-signal-safe calls
static job_t jobs[MAXJOBS];
static int next_job_id = 1;
static volatile sig_atomic_t foreground_pid = 0;

/* ---------- async-signal-safe output ---------- */

//append a string to buf at *len, truncating at MSGLEN - 1
static void buf_str(char *buf, size_t *len, const char *s) {
    while (*s && *len < MSGLEN - 1) {
        buf[(*len)++] = *s++;
    }
}

//append a non-negative integer without using printf
static void buf_int(char *buf, size_t *len, long n) {
    char digits[24];
    int i = 0;
    if (n < 0) {
        buf_str(buf, len, "-");
        n = -n;
    }
    do {
        digits[i++] = (char)('0' + n % 10);
        n /= 10;
    } while (n > 0);
    while (i > 0 && *len < MSGLEN - 1) {
        buf[(*len)++] = digits[--i];
    }
}

//write a whole message with one write() so it is atomic
static void emit(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        buf += n;
        len -= (size_t)n;
    }
}

//print "[id] (pid)  status  name"
static void print_job(const job_t *job, const char *status) {
    char buf[MSGLEN];
    size_t len = 0;
    buf_str(buf, &len, "[");
    buf_int(buf, &len, job->job_id);
    buf_str(buf, &len, "] (");
    buf_int(buf, &len, job->pid);
    buf_str(buf, &len, ")  ");
    buf_str(buf, &len, status);
    buf_str(buf, &len, "  ");
    buf_str(buf, &len, job->name);
    buf_str(buf, &len, "\n");
    emit(STDOUT_FILENO, buf, len);
}

//print "ERROR: <a><b>" to stderr
static void print_error(const char *a, const char *b) {
    char buf[MSGLEN];
    size_t len = 0;
    buf_str(buf, &len, "ERROR: ");
    buf_str(buf, &len, a);
    buf_str(buf, &len, b);
    buf_str(buf, &len, "\n");
    emit(STDERR_FILENO, buf, len);
}

static void print_error_num(const char *a, long n) {
    char buf[MSGLEN];
    size_t len = 0;
    buf_str(buf, &len, "ERROR: ");
    buf_str(buf, &len, a);
    buf_int(buf, &len, n);
    buf_str(buf, &len, "\n");
    emit(STDERR_FILENO, buf, len);
}

/* ---------- signal masking helpers ---------- */

static void block_sigchld(sigset_t *prev) {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &mask, prev);
}

static void restore_mask(const sigset_t *prev) {
    sigprocmask(SIG_SETMASK, prev, NULL);
}

/* ---------- job table (call with SIGCHLD blocked) ---------- */

static int find_job_by_pid(pid_t pid) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].used && jobs[i].pid == pid) return i;
    }
    return -1;
}

static int find_job_by_id(int job_id) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].used && jobs[i].job_id == job_id) return i;
    }
    return -1;
}

static int find_free_slot(void) {
    for (int i = 0; i < MAXJOBS; i++) {
        if (!jobs[i].used) return i;
    }
    return -1;
}

/* ---------- signal handlers ---------- */

//the only place children are reaped, so there is no race with the main loop
static void sigchld_handler(int sig) {
    (void)sig;
    int saved_errno = errno;
    pid_t pid;
    int status;

    while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
        int idx = find_job_by_pid(pid);
        if (idx == -1) continue;

        if (WIFEXITED(status)) {
            print_job(&jobs[idx], "finished");
            jobs[idx].used = false;
        } else if (WIFSIGNALED(status)) {
            print_job(&jobs[idx], WCOREDUMP(status) ? "killed (core dumped)" : "killed");
            jobs[idx].used = false;
        } else if (WIFSTOPPED(status)) {
            jobs[idx].running = false;
            print_job(&jobs[idx], "suspended");
        } else if (WIFCONTINUED(status)) {
            jobs[idx].running = true;
            print_job(&jobs[idx], "continued");
            continue; //a continued job does not end the foreground wait
        }

        //terminated or stopped: the foreground job (if this was it) is over
        if (pid == foreground_pid) foreground_pid = 0;
    }

    errno = saved_errno;
}

//forward a keyboard signal to the foreground job's process group
static void forward_handler(int sig) {
    int saved_errno = errno;
    pid_t fg = foreground_pid;
    if (fg > 0) {
        kill(-fg, sig);
    } else if (sig == SIGQUIT) {
        _exit(0); //Ctrl+\ with no foreground job exits the shell
    }
    errno = saved_errno;
}

/* ---------- foreground waiting ---------- */

//make pid the foreground job and sleep until it terminates or stops;
//must be called with SIGCHLD blocked (prev is the mask to sleep with)
static void wait_foreground(pid_t pid, const sigset_t *prev) {
    sigset_t wait_mask = *prev;
    sigdelset(&wait_mask, SIGCHLD);
    sigdelset(&wait_mask, SIGINT);
    sigdelset(&wait_mask, SIGQUIT);
    sigdelset(&wait_mask, SIGTSTP);

    foreground_pid = pid;
    while (foreground_pid == pid) {
        sigsuspend(&wait_mask); //atomically unblocks and sleeps: no lost SIGCHLD
    }
}

/* ---------- argument parsing ---------- */

//parse a job ID argument such as %7 (1..INT_MAX)
static bool parse_job_id(const char *arg, int *job_id) {
    if (arg[0] != '%' || arg[1] == '\0') return false;
    char *end;
    errno = 0;
    long id = strtol(arg + 1, &end, 10);
    if (errno != 0 || *end != '\0' || id <= 0 || id > INT_MAX) return false;
    *job_id = (int)id;
    return true;
}

//parse a process ID argument (0..INT_MAX)
static bool parse_pid(const char *arg, pid_t *pid) {
    if (arg[0] == '\0') return false;
    char *end;
    errno = 0;
    long id = strtol(arg, &end, 10);
    if (errno != 0 || *end != '\0' || id < 0 || id > INT_MAX) return false;
    *pid = (pid_t)id;
    return true;
}

//resolve a %job or PID argument to a job table index, printing any error;
//must be called with SIGCHLD blocked
static int resolve_job(const char *cmd, const char *arg) {
    int job_id;
    pid_t pid;
    if (arg[0] == '%') {
        if (!parse_job_id(arg, &job_id)) {
            char what[64];
            size_t len = 0;
            buf_str(what, &len, "bad argument for ");
            buf_str(what, &len, cmd);
            buf_str(what, &len, ": ");
            what[len] = '\0';
            print_error(what, arg);
            return -1;
        }
        int idx = find_job_by_id(job_id);
        if (idx == -1) print_error_num("no job ", job_id);
        return idx;
    }
    if (!parse_pid(arg, &pid)) {
        char what[64];
        size_t len = 0;
        buf_str(what, &len, "bad argument for ");
        buf_str(what, &len, cmd);
        buf_str(what, &len, ": ");
        what[len] = '\0';
        print_error(what, arg);
        return -1;
    }
    int idx = find_job_by_pid(pid);
    if (idx == -1) print_error_num("no PID ", pid);
    return idx;
}

/* ---------- built-in commands ---------- */

static void cmd_jobs(void) {
    sigset_t prev;
    block_sigchld(&prev);
    for (int i = 0; i < MAXJOBS; i++) {
        if (jobs[i].used) print_job(&jobs[i], jobs[i].running ? "running" : "suspended");
    }
    restore_mask(&prev);
}

static void cmd_nuke(const char **args) {
    sigset_t prev;
    block_sigchld(&prev);
    if (args[1] == NULL) {
        for (int i = 0; i < MAXJOBS; i++) {
            if (jobs[i].used) kill(jobs[i].pid, SIGKILL);
        }
    } else {
        for (int i = 1; args[i] != NULL; i++) {
            int idx = resolve_job("nuke", args[i]);
            if (idx != -1) kill(jobs[idx].pid, SIGKILL);
        }
    }
    restore_mask(&prev);
}

static void cmd_fg(const char **args) {
    if (args[1] == NULL || args[2] != NULL) {
        print_error("fg needs exactly one argument", "");
        return;
    }
    sigset_t prev;
    block_sigchld(&prev);
    int idx = resolve_job("fg", args[1]);
    if (idx != -1) {
        pid_t pid = jobs[idx].pid;
        if (!jobs[idx].running) kill(-pid, SIGCONT); //"continued" comes from the handler
        wait_foreground(pid, &prev);
    }
    restore_mask(&prev);
}

static void cmd_bg(const char **args) {
    if (args[1] == NULL) {
        print_error("bg needs some arguments", "");
        return;
    }
    sigset_t prev;
    block_sigchld(&prev);
    for (int i = 1; args[i] != NULL; i++) {
        int idx = resolve_job("bg", args[i]);
        if (idx != -1 && !jobs[idx].running) kill(-jobs[idx].pid, SIGCONT);
    }
    restore_mask(&prev);
}

/* ---------- launching programs ---------- */

static void launch(const char **toks, bool bg) {
    //block job-related signals so the child cannot be reaped before it is recorded
    sigset_t mask, prev;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGQUIT);
    sigaddset(&mask, SIGTSTP);
    sigprocmask(SIG_BLOCK, &mask, &prev);

    int slot = find_free_slot();
    if (slot == -1) {
        print_error("too many jobs", "");
        restore_mask(&prev);
        return;
    }

    pid_t pid = fork();
    if (pid == -1) {
        print_error("cannot run ", toks[0]);
        restore_mask(&prev);
        return;
    }

    if (pid == 0) {
        //child: own process group so terminal signals only reach the shell
        setpgid(0, 0);
        close(STDIN_FILENO);

        struct sigaction act;
        act.sa_handler = SIG_DFL;
        act.sa_flags = 0;
        sigemptyset(&act.sa_mask);
        sigaction(SIGCHLD, &act, NULL);
        sigaction(SIGINT, &act, NULL);
        sigaction(SIGQUIT, &act, NULL);
        sigaction(SIGTSTP, &act, NULL);
        sigprocmask(SIG_SETMASK, &prev, NULL);

        execvp(toks[0], (char *const *)toks);
        print_error("cannot run ", toks[0]);
        _exit(1);
    }

    //parent: also set the group here to close the race with the child
    setpgid(pid, pid);

    jobs[slot].used = true;
    jobs[slot].running = true;
    jobs[slot].pid = pid;
    jobs[slot].job_id = next_job_id++;
    strncpy(jobs[slot].name, toks[0], MAXLINE);
    jobs[slot].name[MAXLINE] = '\0';

    if (bg) {
        print_job(&jobs[slot], "running");
    } else {
        //keep SIGCHLD blocked; wait_foreground unblocks it atomically
        sigset_t chld_only = prev;
        sigaddset(&chld_only, SIGCHLD);
        sigprocmask(SIG_SETMASK, &chld_only, NULL);
        wait_foreground(pid, &prev);
    }
    restore_mask(&prev);
}

/* ---------- command dispatch ---------- */

void eval(const char **toks, bool bg) { // bg is true iff command ended with &
    assert(toks);
    if (*toks == NULL) return;
    if (strcmp(toks[0], "quit") == 0) {
        if (toks[1] != NULL) print_error("quit takes no arguments", "");
        else exit(0);
    } else if (strcmp(toks[0], "jobs") == 0) {
        if (toks[1] != NULL) print_error("jobs takes no arguments", "");
        else cmd_jobs();
    } else if (strcmp(toks[0], "nuke") == 0) {
        cmd_nuke(toks);
    } else if (strcmp(toks[0], "fg") == 0) {
        cmd_fg(toks);
    } else if (strcmp(toks[0], "bg") == 0) {
        cmd_bg(toks);
    } else {
        launch(toks, bg);
    }
}

void parse_and_eval(char *s) {
    assert(s);
    const char *toks[MAXLINE+1];

    while (*s != '\0') {
        bool end = false;
        bool bg = false;
        int t = 0;

        while (*s != '\0' && !end) {
            while (*s == '\n' || *s == '\t' || *s == ' ') ++s;
            if (*s != ';' && *s != '&' && *s != '\0') toks[t++] = s;
            while (strchr("&;\n\t ", *s) == NULL) ++s;
            switch (*s) {
            case '&':
                bg = true;
                end = true;
                break;
            case ';':
                end = true;
                break;
            }
            if (*s) *s++ = '\0';
        }
        toks[t] = NULL;
        eval(toks, bg);
    }
}

void prompt() {
    const char *prompt = "crash> ";
    emit(STDOUT_FILENO, prompt, strlen(prompt));
}

int repl() {
    char *buf = NULL;
    size_t len = 0;

    struct sigaction sa;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    sa.sa_handler = sigchld_handler;
    sigaction(SIGCHLD, &sa, NULL);

    //Ctrl+C, Ctrl+\, Ctrl+Z
    sa.sa_handler = forward_handler;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGTSTP, &sa, NULL);

    while (prompt(), getline(&buf, &len, stdin) != -1) {
        parse_and_eval(buf);
    }

    if (buf != NULL) free(buf);
    if (ferror(stdin)) {
        perror("ERROR");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    return repl();
}
