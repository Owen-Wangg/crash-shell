#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <assert.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <signal.h>

#define MAXLINE 1024
#define MAXJOBS 32

typedef struct {
    pid_t pid;
    char *command;
    bool running;
    int job_id;
} job_t;

job_t jobs[MAXJOBS];
int job_count = 0;
int next_job_id = 1;

//find job index by pid
int find_job_by_pid(pid_t pid) {
    for (int i = 0; i < job_count; i++) {
        if (jobs[i].pid == pid) {
            return i;
        }
    }
    return -1;
}

void list_jobs() {
    for (int i = 0; i < job_count; i++) {
        const char *status = jobs[i].running ? "running" : "suspended";
        printf("[%d] (%d)  %s  %s\n", 
               jobs[i].job_id, jobs[i].pid, status, jobs[i].command);
    }
}

void add_job(pid_t pid, const char *command) {
    if (job_count >= MAXJOBS) {
        const char *msg = "ERROR: too many jobs\n";
        write(STDERR_FILENO, msg, strlen(msg));
        return;
    }
    
    jobs[job_count].pid = pid;
    jobs[job_count].job_id = next_job_id++;
    jobs[job_count].command = strdup(command);
    jobs[job_count].running = true;
    
    printf("[%d] (%d)  running  %s\n", jobs[job_count].job_id, pid, command);
    
    job_count++;
}

void remove_job(pid_t pid) {
    int job_idx = find_job_by_pid(pid);
    if (job_idx != -1) {
        free(jobs[job_idx].command);

        //shift jobs array
        for (int j = job_idx; j < job_count-1; j++) {
            jobs[j] = jobs[j+1];
        }
        job_count--;
    }
}

void eval(const char **toks, bool bg) { // bg is true iff command ended with &
    assert(toks);
    if(*toks == NULL) return;
    if(strcmp(toks[0], "quit") == 0) {
        if (toks[1] != NULL) {
            const char *msg = "ERROR: quit takes no arguments\n";
            write(STDERR_FILENO, msg, strlen(msg));
        } 
        else {
            exit(0);
        }
    }
    else if(strcmp(toks[0], "jobs") == 0) {
        if (toks[1] != NULL) {
            const char *msg = "ERROR: jobs takes no arguments\n";
            write(STDERR_FILENO, msg, strlen(msg));
        }
        else {
            list_jobs();
        }
    }
    else {

        //check if we have too many jobs
        if(job_count >= MAXJOBS) {
            const char *msg = "ERROR: too many jobs\n";
            write(STDERR_FILENO, msg, strlen(msg));
            return;
        }

        //block signals during fork to prevent race conditions
        sigset_t mask, prev_mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGCHLD);
        sigprocmask(SIG_BLOCK, &mask, &prev_mask);

        pid_t pid = fork();
        if(pid == -1) {
            //fork failed
            const char *msg = "ERROR: cannot run ";
            write(STDERR_FILENO, msg, strlen(msg));
            write(STDERR_FILENO, toks[0], strlen(toks[0]));
            write(STDERR_FILENO, "\n", 1);
            
            //restore signal mask
            sigprocmask(SIG_SETMASK, &prev_mask, NULL);
            return;
        }
        
        if(pid == 0) {
            //child process

            struct sigaction act;
            act.sa_handler = SIG_DFL;
            act.sa_flags = SA_RESTART;
            sigemptyset(&act.sa_mask);         

            //restore default signal handlers and unmask signals
            sigaction(SIGINT, &act, NULL);
            sigaction(SIGTSTP, &act, NULL);
            sigaction(SIGQUIT, &act, NULL);
            sigprocmask(SIG_SETMASK, &prev_mask, NULL);
            
            execvp(toks[0], (char *const *) toks);
            
            //if execvp returns, it must have failed
            char msg[MAXLINE];
            sprintf(msg, "ERROR: cannot run %s\n", toks[0]);
            write(STDERR_FILENO, msg, strlen(msg));
            exit(1);
        }
        else {
            //parent process
            if (bg) {
                //background job
                add_job(pid, toks[0]);
                
                //restore signal mask
                sigprocmask(SIG_SETMASK, &prev_mask, NULL);
            } else {
                //foreground job
                int status;
                
                //restore signal mask
                sigprocmask(SIG_SETMASK, &prev_mask, NULL);
                
                //wait for the child process to complete
                if (waitpid(pid, &status, 0) < 0) {
                    perror("waitpid error");
                }
            }
        }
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
    ssize_t nbytes = write(STDOUT_FILENO, prompt, strlen(prompt));
}

int repl() {
    char *buf = NULL;
    size_t len = 0;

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
