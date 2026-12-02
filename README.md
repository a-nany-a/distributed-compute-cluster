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

## Teammate C — Scheduler core

**Contributor:** Tanisha

- **Startup and event loop:** The scheduler accepts `<port> <FIFO|PRIORITY> [-discovery-port <port>]` and runs a single-threaded `poll()` event loop over the listening socket, the discovery socket, and every client and worker connection. All sockets are non-blocking, and each connection buffers partial messages, so a slow peer never stalls the scheduler and `status` or `nodes` never waits behind a scheduling decision.
- **Registration and job queue:** Workers receive IDs starting at 1001, and clients identify themselves with their first message. Submissions are validated, and the queue holds at most 1024 jobs; a full queue returns `QUEUE_FULL` immediately. Jobs the scheduler requeues itself (rescue, preemption, migration) are never dropped.
- **Scheduling pass:** A pass runs after every relevant event and at least once per second. FIFO starts jobs strictly in submission order, so the oldest job blocks those behind it. PRIORITY orders by effective priority, which improves by 1 for every 10 seconds a job waits, then by submission order. Jobs start only on `ALIVE` workers with enough free cores, RAM, and GPUs, and the pass follows the handout's order: preemption hold, quota, match, choose, preemption.
- **Job lifecycle:** The scheduler reserves resources when a job starts and returns them exactly once when the worker reports the result. It turns the worker's report into `COMPLETED`, `FAILED` with the worker's diagnosis, `CANCELLED`, or a requeue, and ignores late reports about jobs that have already moved.
- **Heartbeats and fault tolerance:** One missed heartbeat makes a worker `SUSPECTED`, and three in a row (about 6 seconds) make it `DEAD`. A dropped connection is treated the same way. Jobs on a dead worker move `RUNNING -> LOST -> QUEUED` and run elsewhere; after 3 attempts a job becomes `FAILED_PERMANENT`. Affected users receive warning events at each step.
- **Preemption:** When a priority 1 job finds no worker, the scheduler picks the worker that needs the fewest kills and stops just enough `-preemptible` jobs, lowest priority first and newest first among equals. Preempted jobs return to the queue without using an attempt and wait until the priority 1 job has started. The hold is released if that job is cancelled or fails first.
- **Checkpoints and migration:** The scheduler keeps the latest checkpoint for each job and sends it whenever the job starts again, whether after migration, preemption, or a dead worker. `migrate <job_id>` asks the worker to stop the job with `SIGTERM`, then `SIGKILL` after 2 seconds. The job returns to the queue without using an attempt and avoids its previous worker when another one qualifies. `status` reports the checkpoint number, size, and age.

### Check scheduling and fault tolerance

Start the scheduler as in the local demo, then start two workers in separate terminals:

```sh
sudo ./build/worker 127.0.0.1 18081 -cores 2 -ram 512 -discovery-port 20001
sudo ./build/worker 127.0.0.1 18081 -cores 2 -ram 512 -discovery-port 20001
```

Enter these at the client prompt:

```text
submit ./tests/infinite_loop -cores 1 -ram 64 -time 60 -prio 2
```

Note which worker the job runs on, then stop that worker with Ctrl+Z. Within about 6 seconds the client should show the worker as `SUSPECTED` and then `DEAD`, followed by `Job 1 (attempt 1) moved back to QUEUED.` and `Job 1 (attempt 2) RUNNING on Worker ...`. Enter `fg` in the stopped worker's terminal afterwards.

| Feature | How to check it |
|---|---|
| FIFO head-of-line blocking | Start the scheduler with `FIFO`. Submit a job with `-cores 8`, then one with `-cores 1`. Neither job starts. |
| Priority aging | Start the scheduler with `PRIORITY`. Fill every worker, queue a `-prio 3` job, and keep submitting `-prio 1` jobs. After about 20 seconds the `-prio 3` job starts ahead of newer `-prio 1` jobs. |
| Queue limit | The 1025th waiting submission is rejected with `QUEUE_FULL`. |
| Preemption | Fill a worker with two `-preemptible -prio 3` jobs, then submit a `-prio 1` job that needs the whole worker. The scheduler log shows which jobs were preempted, and both return to the queue. |
| Migration | Submit `./tests/checkpoint_counter`, wait for a few checkpoints, then run `migrate <job_id>`. The job continues on the other worker from its last checkpoint. |
| Retry limit | Stop the worker running a job three times in a row. The job ends as `FAILED_PERMANENT`. |

### Scheduler unit and loopback checks

```sh
gcc -Wall -Wextra -Icommon -Ischeduler -o build/test_queue tests/test_queue.c scheduler/queue.c common/log.c
./build/test_queue
gcc -Wall -Icommon -o build/fake_worker tests/fake_worker.c
```

`test_queue` checks the 1024-job limit, forced requeues, duplicates, and removal. `fake_worker` stands in for a real worker when testing the scheduler alone. It finishes jobs after 2 seconds, fails jobs whose name contains `fail`, keeps jobs whose name contains `long` running, and sends checkpoints for jobs whose name contains `ckpt`.

## Full-cluster integration results

<!-- Add the team's final real-worker test results and known limitations here. -->
