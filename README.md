# Project Zenith

This OSN course project runs submitted jobs on a distributed compute cluster. The client submits jobs and displays status and logs. The scheduler assigns jobs to registered workers, and the workers execute them and report their results.

## Build

Run the commands from the repository root. The scheduler and worker require OpenSSL headers and libcrypto. Python 3 is required for the Teammate B loopback tests.

### Linux

```sh
make
```

### macOS with Homebrew OpenSSL

```sh
brew install openssl@3
zenith_openssl="$(brew --prefix openssl@3)"
make CFLAGS="-Wall -Wextra -g -Icommon -D_DARWIN_C_SOURCE= -I$zenith_openssl/include -L$zenith_openssl/lib"
```

## Local demo

Run one command per terminal, in this order:

| Terminal | Command |
|---|---|
| Scheduler | `./build/scheduler 18081 PRIORITY -discovery-port 20001` |
| Worker | `./build/worker 127.0.0.1 18081 -cores 2 -ram 512 -discovery-port 20001` |
| Client | `./build/client 127.0.0.1 18081 -user ananya -discovery-port 20001` |

The client and worker try UDP discovery first. The host and TCP port supplied on the command line are the fallback. Use the same discovery port for all three processes.

## Teammate A — Worker

**Contributor:** Avani

- **Discovery and registration:** The worker discovers the scheduler over UDP, falls back to the configured TCP address, and registers its CPU, RAM, and GPU capacity. Periodic heartbeats report CPU load and per-job resource usage.
- **Job execution and output:** Each job runs in a child process with its own working directory and resource limits. The worker drops privileges when running as root, streams standard output and standard error to the scheduler, and cleans up after the job exits.
- **Monitoring and diagnosis:** The worker tracks memory usage, CPU time, and page faults. It enforces wall-clock limits and reports why a job stopped, including nonzero exit codes, signals, timeouts, cancellation, and preemption.
- **Executable caching:** The worker verifies transferred executables using SHA-256 and reuses cached copies on later submissions. It evicts least-recently-used entries when the cache fills and reports its inventory to the scheduler after registration.
- **Checkpointing and migration:** Jobs can save progress in OSN_CHECKPOINT_DIR. The worker forwards checkpoint data to the scheduler and restores it when a job resumes on another worker. During migration, the source worker gives the job a grace period to write a final checkpoint.
- **Draining and reconnection:** Entering drain or pressing Ctrl+C in the worker terminal stops new assignments and lets active jobs finish. If the scheduler connection drops, the worker cleans up jobs from the old session and attempts to reconnect.

### Check worker execution

With the local demo running, enter these commands at the client prompt:
```bash
nodes
submit uname -cores 1 -ram 64 -time 5 -prio 1
```

`nodes` should show the worker as `ALIVE`. After the completion event, use the job ID returned by `submit`:
```bash
status <job_id>
logs <job_id>
```

`status` should show `COMPLETED` and peak RAM usage. `logs` should show `Linux` or `Darwin`, depending on the worker host.

## Teammate B — Client and scheduler-facing features

**Contributor:** Ananya

- **Discovery and login:** The client discovers the scheduler over UDP, accepts a configured TCP fallback, and reuses the login name when reconnecting.
- **Job commands and events:** Users can list workers, submit jobs, inspect status, request cancellation, and receive job events while the prompt is idle.
- **Streaming logs:** The scheduler retains the latest 64 KiB of output per job. logs <job_id> -f follows new output. Ctrl+C stops following and returns to the prompt.
- **Scheduling features:** Load aware selection compares CPU load and running job count after idle and cache preferences. Dependencies and groups determine when jobs become eligible. Fair-share quotas govern scheduling when users compete for cores, and cron templates create recurring jobs.

### Client commands

Enter these at the client> prompt:

```text
nodes
submit uname -cores 1 -ram 64 -time 5 -prio 1
status 1
logs 1
```

Use the job ID returned by submit in place of 1. Wait for the completion event before checking the final status and output.

| Feature | Client syntax |
|---|---|
| Follow logs | `logs <job_id> -f` |
| Cancel a job | `cancel <job_id>` |
| Add a job to a group | Append `-group 7` to a submit command |
| Wait for jobs or groups | Append `-depends-on 1,2` or `-depends-on g7` to a submit command |
| Register a recurring job | Append `-every 30` to a submit command to run it every 30 seconds |
| List recurring templates | `crons` |
| Cancel future runs | `cancel-cron <template_id>` |

Cron template IDs are separate from job IDs. `-every` cannot be combined with `-depends-on`.

### Teammate B loopback checks

After building the scheduler and client, run:

```sh
python3 tests/test_teammate_b.py
```

The loopback suite passed on macOS and Linux. It uses simulated workers to check discovery, worker listing, status, worker choice, cancellation, dependencies, logs, cron, and quota behavior.

## Teammate C — Scheduler core

<!-- Scheduler teammate: add your section here. -->

## Full-cluster integration results

<!-- Add the team's final real-worker test results and known limitations here. -->
