# crash — A Minimal UNIX Shell

`crash` is a small job-control shell written in C on top of POSIX processes and signals. It
launches programs in the foreground or background, tracks up to 32 concurrent jobs, forwards
keyboard signals (`Ctrl+C`, `Ctrl+Z`, `Ctrl+\`) to the foreground job, and supports `jobs`, `fg`,
`bg`, and `nuke`. It was built in five stages, from background process launching to full
suspend/resume job control.

## Contents

- [Usage](#usage)
- [Commands](#commands)
- [Output Format](#output-format)
- [Design](#design)
- [Project Stages](#project-stages)
- [Building](#building)
- [Known Issues](#known-issues)
- [Acknowledgements](#acknowledgements)

## Usage

```console
$ cd task5 && make && ./crash
crash> sleep 30 &
[1] (48211)  running  sleep
crash> sleep 60 & sleep 90 &
[2] (48212)  running  sleep
[3] (48213)  running  sleep
crash> jobs
[1] (48211)  running  sleep
[2] (48212)  running  sleep
[3] (48213)  running  sleep
crash> nuke %2
[2] (48212)  killed  sleep
crash> fg %3
^Z[3] (48213)  suspended  sleep
crash> bg %3
[3] (48213)  continued  sleep
crash> quit
```

Commands on one line are separated by `;` or `&`. A command ending in `&` runs in the
background. Whitespace is any mix of spaces and tabs.

## Commands

| Command | Description |
| --- | --- |
| `prog args...` | Run `prog` in the foreground, searching `PATH` (via `execvp`) |
| `prog args... &` | Run `prog` in the background |
| `jobs` | List running and suspended jobs |
| `fg %N` / `fg PID` | Bring a job to the foreground, resuming it if suspended |
| `bg %N ...` / `bg PID ...` | Resume one or more suspended jobs in the background |
| `nuke` | Send `SIGKILL` to every job |
| `nuke %N ...` / `nuke PID ...` | Send `SIGKILL` to specific jobs |
| `quit` | Exit the shell |

`fg`, `bg`, and `nuke` only act on jobs started by this shell; they never signal outside processes.

### Keyboard signals

| Key | With a foreground job | Without a foreground job |
| --- | --- | --- |
| `Ctrl+C` | `SIGINT` to the job | Ignored |
| `Ctrl+Z` | `SIGTSTP` to the job | Ignored |
| `Ctrl+\` | `SIGQUIT` to the job | Exit with status 0 |
| `Ctrl+D` | Ignored | Exit with status 0 |

## Output Format

Job status messages go to standard output; errors go to standard error.

```
[1] (12345)  running  sleep
[1] (12345)  suspended  sleep
[1] (12345)  continued  sleep
[1] (12345)  finished  sleep
[1] (12345)  killed  sleep
[1] (12345)  killed (core dumped)  sleep
```

```
ERROR: cannot run foo
ERROR: too many jobs
ERROR: no job 7
ERROR: no PID 12345
ERROR: bad argument for fg: %abc
ERROR: fg needs exactly one argument
ERROR: bg needs some arguments
ERROR: quit takes no arguments
```

## Design

### Job table

Jobs live in 32 fixed slots, each holding the PID, job number, program name (without arguments),
and running/suspended state. Job numbers increase monotonically from 1 and are never reused
within a session. Nothing is allocated or moved, so the `SIGCHLD` handler can update the table
safely; the main code blocks `SIGCHLD` whenever it reads or changes the table.

### Process creation

Before `fork`, the shell blocks `SIGCHLD`, `SIGINT`, `SIGQUIT`, and `SIGTSTP` so a child cannot
exit and be reaped before it has been added to the job table. The child then:

1. moves into its own process group with `setpgid(0, 0)`, so terminal-generated signals reach
   only the shell, which decides whether to forward them;
2. closes standard input and restores default signal dispositions and the original signal mask; and
3. calls `execvp`, printing `ERROR: cannot run <prog>` and exiting if it fails.

The parent also calls `setpgid(pid, pid)` to close the race with the child, then records the job.

### Signal handling

| Signal | Handler behaviour |
| --- | --- |
| `SIGCHLD` | Loop on `waitpid(-1, ..., WNOHANG \| WUNTRACED \| WCONTINUED)` and report each child that finished, was killed (with core-dump detection), stopped, or continued. This is the **only** place children are reaped. |
| `SIGINT` / `SIGTSTP` | Forward to the foreground job's process group with `kill(-pgid, sig)`; ignored if there is none |
| `SIGQUIT` | Forward to the foreground job, or exit the shell with `_exit(0)` if there is none |

Handlers use only async-signal-safe calls and save and restore `errno`. All output, from handlers
and from the main loop, goes through a small `write()`-based formatter, so every message is
printed atomically.

### Foreground jobs

A foreground launch (or `fg`) records the job's PID as `foreground_pid` and sleeps in
`sigsuspend` until the `SIGCHLD` handler sees the job terminate or stop and clears it.
`sigsuspend` unblocks signals and sleeps in one atomic step, so a `SIGCHLD` that arrives just
before the wait cannot be missed, and the main loop never competes with the handler to reap
the child.

## Project Stages

Each `taskN/` folder is a standalone snapshot that builds on the previous one:

| Folder | What it adds |
| --- | --- |
| [`task1/`](task1) | Background launching with `fork`/`execvp`, `quit`, `Ctrl+D` |
| [`task2/`](task2) | Job table and the `jobs` command |
| [`task3/`](task3) | `SIGCHLD` reaping, termination messages (including core dumps), `nuke` |
| [`task4/`](task4) | Foreground jobs, `fg`, `bg`, signal forwarding, suspend/resume (waits with `sigsuspend`) |
| [`task5/`](task5) | Race-free signal handling with `sigsuspend`, async-signal-safe output, and spec-compliant messages |

## Building

Requires a POSIX system (Linux or macOS) and a C compiler.

```bash
cd task5
make
./crash
```

## Known Issues

- `task1` to `task4` are earlier snapshots and keep their original bugs. In particular, `task4`
  calls `printf` and `free` from its signal handler.
- `bg` prints only the `continued` message for a resumed job, not an additional `running` line.

## Acknowledgements

Built for UBC CPEN 212 (Computing Systems II), Lab 5. The command-line parser and the `quit`
command were provided in the course template. The original handout is in
[`docs/lab-handout.rst`](docs/lab-handout.rst).
