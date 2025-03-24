#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <assert.h>
#include <sys/wait.h>
#include <sys/types.h>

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
pid_t foreground_pid = 0;

//find job index by pid
int find_job_by_pid(pid_t pid) {
    for (int i = 0; i < job_count; i++) {
        if (jobs[i].pid == pid) {
            return i;
        }
    }
    return -1;
}

//find job index by job id
int find_job_by_id(int job_id) {
    for (int i = 0; i < job_count; i++) {
        if (jobs[i].job_id == job_id) {
            return i;
        }
    }
    return -1;
}

void list_jobs() {
    for (int i = 0; i < job_count; i++) {
        const char *status = jobs[i].running ? "running" : "suspended";
        printf("[%d] (%d)  %s  %s\n", jobs[i].job_id, jobs[i].pid, status, jobs[i].command);
    }
}

//parse a job ID argument (e.g., %7)
bool parse_job_id(const char *arg, int *job_id) {
    if (arg[0] != '%') return false;
    
    //skip % char
    const char *id_str = arg + 1;
    
    //check if the rest is a valid integer
    char *endptr;
    long id = strtol(id_str, &endptr, 10);
    
    //make sure conversion succeeded and consumed the whole string
    if (*id_str == '\0' || *endptr != '\0' || id <= 0 || id > 1E99) {
        return false;
    }
    
    *job_id = (int)id;
    return true;
}

//parse a process ID argument
bool parse_pid(const char *arg, pid_t *pid) {
    //check if the string is a valid integer
    char *endptr;
    long id = strtol(arg, &endptr, 10);
    
    //make sure conversion succeeded and consumed the whole string
    if (*arg == '\0' || *endptr != '\0' || id < 0 || id > 1E99) {
        return false;
    }
    
    *pid = (pid_t)id;
    return true;
}

void nuke(const char **args) {
    //if no arguments kill all jobs
    if (args[1] == NULL) {
        for (int i = 0; i < job_count; i++) {
            kill(jobs[i].pid, SIGKILL);
        }
        return;
    }
    
    //process each argument
    for (int i = 1; args[i] != NULL; i++) {
        int job_id;
        pid_t pid;
        int job_idx = -1;
        
        //check if it's a job ID
        if(parse_job_id(args[i], &job_id)) {
            job_idx = find_job_by_id(job_id);
            if (job_idx == -1) {
                fprintf(stderr, "ERROR: no job %d\n", job_id);
                continue;
            }
            pid = jobs[job_idx].pid;
        }
        //check if it's a PID
        else if (parse_pid(args[i], &pid)) {
            job_idx = find_job_by_pid(pid);
            if (job_idx == -1) {
                fprintf(stderr, "ERROR: no PID %d\n", pid);
                continue;
            }
        } 
        else {
            fprintf(stderr, "ERROR: bad argument for nuke: %s\n", args[i]);
            continue;
        }
        
        //send SIGKILL to the process
        if (job_idx != -1) {
            kill(jobs[job_idx].pid, SIGKILL);
        }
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
    if(pid == foreground_pid) {
        foreground_pid = 0;
    }
}

void sigchld_handler(int sig) {
    pid_t pid;
    int status;
    
    //use waitpid with WNOHANG to avoid blocking
    while((pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
        int job_idx = find_job_by_pid(pid);
        if (job_idx != -1) {
            if (WIFEXITED(status)) {
                //normal termination
                printf("[%d] (%d)  finished  %s\n", jobs[job_idx].job_id, pid, jobs[job_idx].command);
                remove_job(pid);
                if (pid == foreground_pid) {
                    foreground_pid = 0;
                }
            } else if (WIFSIGNALED(status)) {
                //terminated by a signal
                if (WCOREDUMP(status)) {
                    printf("[%d] (%d)  killed (core dumped)  %s\n", jobs[job_idx].job_id, pid, jobs[job_idx].command);
                } else {
                    printf("[%d] (%d)  killed  %s\n", jobs[job_idx].job_id, pid, jobs[job_idx].command);
                }
                remove_job(pid);
                if (pid == foreground_pid) {
                    foreground_pid = 0;
                }
            } else if (WIFSTOPPED(status)) {
                //job suspended
                jobs[job_idx].running = false;
                printf("[%d] (%d)  suspended  %s\n", jobs[job_idx].job_id, pid, jobs[job_idx].command);
                if (pid == foreground_pid) {
                    foreground_pid = 0;
                }
            } else if (WIFCONTINUED(status)) {
                //job continued
                jobs[job_idx].running = true;
                printf("[%d] (%d)  continued  %s\n", jobs[job_idx].job_id, pid, jobs[job_idx].command);
            }
        }
    }
}

void sigint_handler(int sig) {
    if(foreground_pid > 0) {   //ignore if no fg process
        kill(-foreground_pid, SIGINT);
    }
}

void sigquit_handler(int sig) {
    if(foreground_pid > 0) {
        kill(-foreground_pid, SIGQUIT);
    }
    else {
        exit(0);    //exit w status 0 if no fg process
    }
}

void sigtstp_handler(int sig) {
    if(foreground_pid > 0) {
        kill(-foreground_pid, SIGTSTP);
    }
}

void to_fg(pid_t pid) {
    int job_idx = find_job_by_pid(pid);
    if (job_idx == -1) {
        return;
    }
    
    //set as foreground process
    foreground_pid = pid;
    
    //send SIGCONT if the job was suspended
    if(!jobs[job_idx].running) {
        printf("%s\n", jobs[job_idx].command);  // Print command when resuming
        jobs[job_idx].running = true;
        kill(-pid, SIGCONT);
    }
    
    int status;
    //wait for the process to either complete or get suspended
    while ((waitpid(pid, &status, WUNTRACED)) > 0) {
        if (WIFEXITED(status) || WIFSIGNALED(status)) {
            remove_job(pid);
            foreground_pid = 0;
            break;
        } else if (WIFSTOPPED(status)) {
            foreground_pid = 0;
            break;
        }
    }
}

void fg(const char **args) {
    //make sure only one argument
    if (args[1] == NULL || args[2] != NULL) {
        fprintf(stderr, "ERROR: fg needs exactly one argument\n");
        return;
    }
    
    int job_id;
    pid_t pid;
    
    if (parse_job_id(args[1], &job_id)) {
        int job_idx = find_job_by_id(job_id);
        if (job_idx == -1) {
            fprintf(stderr, "ERROR: no job %d\n", job_id);
            return;
        }
        pid = jobs[job_idx].pid;
    }
    
    else if (parse_pid(args[1], &pid)) {
        int job_idx = find_job_by_pid(pid);
        if (job_idx == -1) {
            fprintf(stderr, "ERROR: no PID %d\n", pid);
            return;
        }
    }
    else {
        fprintf(stderr, "ERROR: bad argument for fg: %s\n", args[1]);
        return;
    }
    
    to_fg(pid);//bring job to fg
}

void bg_cmd(const char **args) {
    //make sure at least one argument
    if (args[1] == NULL) {
        fprintf(stderr, "ERROR: bg needs some arguments\n");
        return;
    }
    
    //process each argument
    for (int i = 1; args[i] != NULL; i++) {
        int job_id;
        pid_t pid;
        int job_idx = -1;
        
        if (parse_job_id(args[i], &job_id)) {
            job_idx = find_job_by_id(job_id);
            if (job_idx == -1) {
                fprintf(stderr, "ERROR: no job %d\n", job_id);
                continue;
            }
            pid = jobs[job_idx].pid;
        }
        else if (parse_pid(args[i], &pid)) {
            job_idx = find_job_by_pid(pid);
            if (job_idx == -1) {
                fprintf(stderr, "ERROR: no PID %d\n", pid);
                continue;
            }
        }
        else {
            fprintf(stderr, "ERROR: bad argument for bg: %s\n", args[i]);
            continue;
        }
        
        if (job_idx != -1) {
            //only continue if job was suspended
            if (!jobs[job_idx].running) {
                jobs[job_idx].running = true;
                kill(pid, SIGCONT);
            }
        }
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
    else if(strcmp(toks[0], "nuke") == 0) {
        nuke(toks);
    }
    else if(strcmp(toks[0], "fg") == 0) {
        fg(toks);
    }
    else if(strcmp(toks[0], "bg") == 0) {
        bg_cmd(toks);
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
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGQUIT);
        sigaddset(&mask, SIGTSTP);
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

            setpgid(0, 0);
            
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

            setpgid(pid, pid);

            if (bg) {

                char cmd[MAXLINE] = "";
                for (int i = 0; toks[i] != NULL; i++) {
                    if (i > 0) strcat(cmd, " ");
                    strcat(cmd, toks[i]);
                }
                add_job(pid, cmd);  //pass full command
                
                //restore signal mask
                sigprocmask(SIG_SETMASK, &prev_mask, NULL);
            }
            else {
                //foreground job
                char cmd[MAXLINE] = "";
                for (int i = 0; toks[i] != NULL; i++) {
                    if (i > 0) strcat(cmd, " ");
                    strcat(cmd, toks[i]);
                }
                add_job(pid, cmd);
                
                //restore signal mask
                sigprocmask(SIG_SETMASK, &prev_mask, NULL);
                
                if (!bg) {
                    //foreground job handling
                    foreground_pid = pid;
                    // while (foreground_pid == pid) {
                    //     sigsuspend(&prev_mask);  //wait for a signal
                    // }
                    int status;
                    
                    waitpid(pid, &status, WUNTRACED);
                    
                    if (WIFEXITED(status) || WIFSIGNALED(status)) {
                        remove_job(pid);
                        foreground_pid = 0;
                    } else if (WIFSTOPPED(status)) {
                        int job_idx = find_job_by_pid(pid);
                        if (job_idx != -1) {
                            jobs[job_idx].running = false;
                            printf("[%d] (%d)  suspended  %s\n", 
                                   jobs[job_idx].job_id, pid, jobs[job_idx].command);
                            foreground_pid = 0;
                        }
                    }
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

    struct sigaction sa;
    
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    // SIGCHLD handler
    sa.sa_handler = sigchld_handler;
    sigaction(SIGCHLD, &sa, NULL);
    
    //Ctrl+C
    sa.sa_handler = sigint_handler;
    sigaction(SIGINT, &sa, NULL);
    
    //"Ctrl+\"
    sa.sa_handler = sigquit_handler;
    sigaction(SIGQUIT, &sa, NULL);

    //Ctrl+Z
    sa.sa_handler = sigtstp_handler;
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
