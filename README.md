# Project Zenith

This OSN course project runs submitted jobs on a distributed compute cluster. The client submits jobs and displays status and logs. The scheduler assigns jobs to registered workers, and the workers execute them and report their results.

## Build

Run the commands from the repository root. No external libraries are needed; executables are hashed with the bundled `common/sha256.c`. Python 3 is required for the Teammate B loopback tests.
 
### Linux
 
```sh
make
```
 
### macOS
 
```sh
make CFLAGS="-Wall -Wextra -g -Icommon -D_DARWIN_C_SOURCE="
```
 
The binaries are written to `build/`. The sample programs used in the checks below are built with:
 
```sh
make -C sample_test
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

**Contributor:** Tanisha
 
- **Startup and event loop:** The scheduler accepts `<port> <FIFO|PRIORITY> [-discovery-port <port>]` and runs a single-threaded `poll()` event loop over the listening socket, the discovery socket, and every client and worker connection. All sockets are non-blocking, and each connection buffers partial messages, so a slow peer never stalls the scheduler and `status` or `nodes` never waits behind a scheduling decision.
- **Registration and job queue:** Workers receive IDs starting at 1001, and clients identify themselves with their first message. Submissions are validated, and the queue holds at most 1024 jobs. A full queue returns `QUEUE_FULL` immediately. Jobs the scheduler requeues itself (rescue, preemption, migration) are never dropped.
- **Scheduling pass:** A pass runs after every relevant event and at least once per second. FIFO starts jobs strictly in submission order, so the oldest job blocks those behind it. PRIORITY orders by effective priority, which improves by 1 for every 10 seconds a job waits, then by submission order. Each improvement is logged as `Job <id> aged: priority <old> -> <new>`. Jobs start only on `ALIVE` workers with enough free cores, RAM, and GPUs, and the pass follows the handout's order: preemption hold, quota, match, choose, preemption.
- **Job lifecycle:** The scheduler reserves resources when a job starts and returns them exactly once when the worker reports the result. It turns the worker's report into `COMPLETED`, `FAILED` with the worker's diagnosis, `CANCELLED`, or a requeue, and ignores late reports about jobs that have already moved.
- **Heartbeats and fault tolerance:** A heartbeat more than a second late counts as missed. One missed heartbeat makes a worker `SUSPECTED`, and three in a row (about 7 seconds) make it `DEAD`. A dropped connection marks the worker `SUSPECTED` at once. Jobs on a dead worker move `RUNNING -> LOST -> QUEUED` and run elsewhere. After 3 attempts a job becomes `FAILED_PERMANENT`. Affected users receive warning events at each step.
- **Preemption:** When a priority 1 job finds no worker, the scheduler picks the worker that needs the fewest kills and stops just enough `-preemptible` jobs, lowest priority first and newest first among equals. Preempted jobs return to the queue without using an attempt and wait until the priority 1 job has started. The hold is released if that job is cancelled or fails first.
- **Checkpoints and migration:** The scheduler keeps the latest checkpoint for each job and sends it whenever the job starts again, whether after migration, preemption, or a dead worker. `migrate <job_id>` asks the worker to stop the job with `SIGTERM`, then `SIGKILL` after 2 seconds. The job returns to the queue without using an attempt and avoids its previous worker when another one qualifies. `status` reports the checkpoint number, size, and age.
### Check scheduling and fault tolerance
 
Build the sample programs once:
 
```sh
make -C sample_test
```
 
Start the scheduler as in the local demo, then start two workers in separate terminals. Each worker needs its own cache folder:
 
```sh
sudo env OSN_CACHE_DIR=cache1 ./build/worker 127.0.0.1 18081 -cores 2 -ram 512 -discovery-port 20001
sudo env OSN_CACHE_DIR=cache2 ./build/worker 127.0.0.1 18081 -cores 2 -ram 512 -discovery-port 20001
```
 
Enter this at the client prompt:
 
```text
submit ./sample_test/nap -cores 1 -ram 64 -time 60 -prio 2
```
 
Note which worker the job runs on, then stop that worker with Ctrl+Z. Within about 7 seconds the client should show the worker as `SUSPECTED` and then `DEAD`, followed by `Job 1 (attempt 1) moved back to QUEUED.` and `Job 1 (attempt 2) RUNNING on Worker ...`. Enter `fg` in the stopped worker's terminal afterwards.
 
| Feature | How to check it |
|---|---|
| FIFO head-of-line blocking | Start the scheduler with `FIFO`. Submit a job with `-cores 8`, then one with `-cores 1`. Neither job starts. |
| Priority aging | Start the scheduler with `PRIORITY` and one worker. Submit `./sample_test/hold` with `-prio 1`, then `./sample_test/quick` with `-prio 3`. When the scheduler logs `Job 2 aged: priority 3 -> 2`, submit `./sample_test/quick` with `-prio 2`. Jobs complete in submission order. |
| Queue limit | The 1025th waiting submission is rejected with `QUEUE_FULL`. `test_queue` below checks this directly. |
| Preemption | Fill a worker with two 1-core `-preemptible -prio 3` jobs, then submit a `-prio 1` job that needs the whole worker. The scheduler log shows which jobs were preempted, and both return to the queue and run again once the priority 1 job has started. |
| Migration | Submit `./sample_test/counter`, wait about 10 seconds, run `status <job_id>` to see the checkpoint number, then run `migrate <job_id>`. The job's log shows `RESUMED from saved step ...` on the other worker. |
| Retry limit | Start three workers. Stop the worker running a job with Ctrl+Z each time the job moves. After its third attempt the job ends as `FAILED_PERMANENT`. |
 
### Scheduler unit and loopback checks
 
```sh
gcc -Wall -Wextra -Icommon -Ischeduler -o build/test_queue tests/test_queue.c scheduler/queue.c common/log.c
./build/test_queue
gcc -Wall -Icommon -o build/fake_worker tests/fake_worker.c
```
 
`test_queue` checks the 1024-job limit, forced requeues, duplicates, and removal. `fake_worker` stands in for a real worker when testing the scheduler alone. It finishes jobs after 2 seconds, fails jobs whose name contains `fail`, keeps jobs whose name contains `long` running, and sends checkpoints for jobs whose name contains `ckpt`.
 

## Full-cluster integration results

<!-- Add the team's final real-worker test results and known limitations here. -->

The scheduler, workers, and clients were run together across laptops on one network: the scheduler and workers on Linux, and a client on macOS. Clients and workers found the scheduler through UDP discovery. The scenarios follow `sample_test/TEST.md`, using the programs in `sample_test`.
 
| Area | Scenario | Result |
|---|---|---|
| Setup (Sections 2, 3, 6) | Discovery, login, `nodes`, `submit`, `logs <id> -f` with live output and the finish footer, Ctrl+C returning to the prompt, `status` | Pass |
| FIFO (4B) | Five jobs on one 1-core worker: the first three run in submission order, the 4-core job blocks the fifth, and cancelling it lets the fifth run | Pass |
| PRIORITY (4B) | The same five jobs complete in the order 1, 3, 5, 2, and the 4-core job stays queued | Pass |
| Aging (4B) | `hold`, `quick -prio 3`, then `quick -prio 2` complete in the order A, B, C, and the scheduler logs `Job 2 aged: priority 3 -> 2 (waited 10s)` | Pass |
| Heartbeats (4C) | Killing a worker during a job: `SUSPECTED (connection lost)`, then `DEAD`, then `RUNNING -> LOST -> QUEUED` and attempt 2 on another worker. Three failures end in `FAILED_PERMANENT` | Pass |
| Load-aware choice (4D) | Two jobs on two idle workers land on different workers, and each choice is logged with its reason | Pass |
| Diagnosis (5E) | `segv` reports SIGSEGV, `exit3` reports exit code 3, a missing program reports exit code 127, and `status` shows live RAM, page faults, and CPU time | Pass |
| Time and memory limits (5A) | `spin` with `-time 3` reports `Wall-clock timeout exceeded (3s limit)`. `leak` with `-ram 100` reports `Memory limit exceeded (100 MB limit)` | Pass |
| Cancel (5C) | Cancelling queued and running jobs and cancelling a finished or unknown job gives a clear message | Pass |
| Dependencies (8) | `-depends-on`, groups with `g<id>`, the cancellation cascade after a failed dependency, and rejection of unknown jobs and groups | Pass |
| Drain (9) | `drain` shows the worker as `DRAINING`. It finishes its job and exits without a rescue | Pass |
| Preemption (10) | A `-prio 1` job preempts the `-preemptible -prio 3` job, runs, and the preempted job resumes | Pass |
| Fair share (11) | A user holding more than half the cores is skipped in favour of another user's job, and the skip is logged | Pass |
| Cron (12) | `-every 5` injects runs, `crons` lists the template, `cancel-cron` stops it, and unknown or repeated cancels are reported | Pass |
| Caching (13) | Full transfer then cache hit. An idle worker is preferred over a busy cached one and a busy cached worker is preferred over a busy uncached one. LRU eviction with `OSN_CACHE_SIZE_MB=2` | Pass |
| Large executable (13) | A 30 MB executable transfers and runs, and a second submission is a cache hit | Pass |
| Migration (14) | `counter` migrated after about 10 seconds resumes on the other worker from its saved step | Pass |
| Rescue with checkpoint (14) | Killing the worker running `counter` resumes it on another worker from its saved step | Pass |



### Known limitations

- **Memory limit on Linux:** `RLIMIT_AS` makes `malloc` fail rather than ending the job, and a job's code and libraries count towards the limit, so the worker ends a job once its resident memory passes 90% of `-ram` on Linux. On macOS it ends the job when resident memory passes `-ram`.
- **Workers and binaries:** The scheduler sends the executable it reads to the worker, so every worker must run the same operating system and CPU type as the scheduler's machine.
- **Scheduler restarts:** Scheduler state is kept in memory. After a restart, clients and workers reconnect automatically, but queued and running jobs are lost.
- **Pasting commands on macOS:** Pasting several lines into the client at once can split a line. Therefore, enter commands one at a time.
- **Fallback address:** If discovery gets no reply and the fallback address is wrong or unreachable, each reconnect attempt can wait about 75 seconds for the connection to time out.