#!/usr/bin/env python3
"""Loopback checks for Teammate B's scheduler handlers. Run after make scheduler."""

import os
import select
import signal
import socket
import struct
import subprocess
import time
from contextlib import ExitStack
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = struct.Struct("!II")
INT = struct.Struct("<i")
REGISTER = 100
REGISTER_ACK = 101
HEARTBEAT = 102
JOB_ASSIGN = 103
JOB_OUTPUT = 109
JOB_DONE = 110
KILL_JOB = 111
LOGIN = 200
LOGIN_ACK = 201
SUBMIT = 202
SUBMIT_RESP = 203
NODES = 204
STATUS = 205
LOGS = 206
LOGS_FOLLOW = 207
LOGS_UNFOLLOW = 208
LOG_CHUNK = 209
LOG_END = 210
CANCEL = 211
CRONS = 213
CANCEL_CRON = 214
REPLY = 215
EVENT = 216


def send(peer, kind, data=b""):
    peer.sendall(HEADER.pack(kind, len(data)) + data)


def read_exact(peer, length):
    data = bytearray()
    while len(data) < length:
        chunk = peer.recv(length - len(data))
        if not chunk:
            raise EOFError("scheduler closed the connection")
        data.extend(chunk)
    return bytes(data)


def expect(peer, wanted):
    while True:
        kind, length = HEADER.unpack(read_exact(peer, HEADER.size))
        data = read_exact(peer, length)
        if kind == wanted:
            return data
        if kind != EVENT:
            raise AssertionError(f"expected message {wanted}, got {kind}: {data[:100]!r}")


def free_port(kind):
    with socket.socket(socket.AF_INET, kind) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=3)


def login(port, name):
    peer = connect(port)
    send(peer, LOGIN, struct.pack("<32s", name))
    assert INT.unpack_from(expect(peer, LOGIN_ACK))[0] == 0
    return peer


def submit(peer, *, cores=1, group=0, interval=0, deps=b"", result=0):
    spec = struct.pack("<256s8i256s", b"true", cores, 32, 30, 2, 0, 0, group,
                       interval, deps)
    send(peer, SUBMIT, spec)
    code, job_id, cron_id, state = struct.unpack_from("<4i", expect(peer, SUBMIT_RESP))
    assert code == result, (code, result)
    return job_id, cron_id, state


def query(peer, kind, identifier=None, *, result=0):
    send(peer, kind, b"" if identifier is None else INT.pack(identifier))
    body = expect(peer, REPLY)
    code = INT.unpack_from(body)[0]
    assert code == result, body
    return body[4:]


def register(port, stack, name, *, cores, load):
    worker = stack.enter_context(connect(port))
    send(worker, REGISTER, struct.pack("<3i64s", cores, 512, 0, name))
    worker_id = INT.unpack(expect(worker, REGISTER_ACK))[0]
    send(worker, HEARTBEAT, struct.pack("<4i", load, 0, 0, 0))
    return worker, worker_id


def done(worker, job_id, *, exit_code=0, reason=0):
    send(worker, JOB_DONE,
         struct.pack("<6i2q256s", job_id, 1, exit_code, 0, reason, 0, 2048, 10, b""))


def assignment(worker, job_id):
    assert INT.unpack_from(expect(worker, JOB_ASSIGN))[0] == job_id


def wait_status(client, job_id, state):
    deadline = time.monotonic() + 3
    while True:
        status = query(client, STATUS, job_id)
        if b"Status: " + state in status:
            return status
        if time.monotonic() >= deadline:
            raise AssertionError(status)
        time.sleep(0.01)


def start_scheduler(stack):
    tcp = free_port(socket.SOCK_STREAM)
    udp = free_port(socket.SOCK_DGRAM)
    server = subprocess.Popen([str(ROOT / "build/scheduler"), str(tcp), "PRIORITY",
                               "-discovery-port", str(udp)],
                              stdout=subprocess.DEVNULL)

    def stop():
        server.terminate()
        try:
            server.wait(timeout=3)
        except subprocess.TimeoutExpired:
            server.kill()
            server.wait()

    stack.callback(stop)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(0.1)
        for _ in range(30):
            sock.sendto(b"OSN_DISCOVER", ("127.0.0.1", udp))
            try:
                reply, _ = sock.recvfrom(128)
            except (socket.timeout, ConnectionRefusedError):
                continue
            assert reply == f"OSN_SCHEDULER {tcp}".encode(), reply
            return tcp, udp
    raise AssertionError("UDP discovery did not respond")


def check_commands_and_logs():
    with ExitStack() as stack:
        port, _ = start_scheduler(stack)
        client = stack.enter_context(login(port, b"ananya"))
        assert b"No workers" in query(client, NODES)

        root, _, _ = submit(client, group=7)
        child, _, state = submit(client, deps=b"g7")
        assert state == 0
        grandchild, _, state = submit(client, deps=str(child).encode())
        assert state == 0
        submit(client, deps=b"g999", result=3)
        submit(client, interval=10, deps=b"1", result=2)
        waiting, _, state = submit(client, deps=str(root).encode())
        assert state == 0
        query(client, CANCEL, waiting)
        wait_status(client, waiting, b"CANCELLED")
        query(client, CANCEL, root)
        assert b"CANCELLED" in query(client, STATUS, child)
        assert b"CANCELLED" in query(client, STATUS, grandchild)
        late, _, _ = submit(client, deps=str(root).encode())
        assert b"CANCELLED" in query(client, STATUS, late)

        slow, slow_id = register(port, stack, b"slow", cores=4, load=80)
        worker, worker_id = register(port, stack, b"fast", cores=4, load=5)
        assert str(slow_id).encode() in query(client, NODES)
        assert str(worker_id).encode() in query(client, NODES)

        job, _, _ = submit(client, group=9)
        assignment(worker, job)
        assert b"User: ananya" in wait_status(client, job, b"RUNNING")
        send(client, LOGS_FOLLOW, INT.pack(job))
        query(client, NODES)  # scheduler has processed the follow request
        send(worker, JOB_OUTPUT, INT.pack(job) + b"A" * 65536 + b"last\n")
        assert expect(client, LOG_CHUNK)[4:].endswith(b"last\n")

        # Verify that an unsubscribe removes the live subscription.
        send(client, LOGS_UNFOLLOW, INT.pack(job))
        query(client, NODES)
        send(client, LOGS_FOLLOW, INT.pack(job))
        tail = expect(client, LOG_CHUNK)[4:]
        if len(tail) < 65536:
            tail += expect(client, LOG_CHUNK)[4:]
        assert tail == b"A" * (65536 - 5) + b"last\n"

        next_job, _, state = submit(client, deps=b"g9")
        assert state == 0
        done(worker, job)
        assert INT.unpack(expect(client, LOG_END))[0] == job
        assert b"Peak RAM" in wait_status(client, job, b"COMPLETED")
        send(client, LOGS, INT.pack(job))
        history = expect(client, LOG_CHUNK)[4:]
        if len(history) < 65536:
            history += expect(client, LOG_CHUNK)[4:]
        assert history == tail
        assignment(worker, next_job)
        query(client, CANCEL, next_job)
        assert struct.unpack("<2i", expect(worker, KILL_JOB)) == (next_job, 3)
        done(worker, next_job, reason=3)
        wait_status(client, next_job, b"CANCELLED")

        _, template, _ = submit(client, interval=2)
        assert f"Cron {template}: every 2s, runs: 1".encode() in query(client, CRONS)
        assignment(worker, next_job + 1)
        # The next copy must start while the first one is still running.
        deadline = time.monotonic() + 6
        while True:
            send(worker, HEARTBEAT, struct.pack("<4i", 5, 0, 0, 0))
            send(slow, HEARTBEAT, struct.pack("<4i", 80, 0, 0, 0))
            ready, _, _ = select.select([worker, slow], [], [], 0.25)
            if ready:
                assignment(ready[0], next_job + 2)
                break
            if time.monotonic() >= deadline:
                raise AssertionError("Second cron job was not assigned")
        assert b"runs: 2" in query(client, CRONS)
        query(client, CANCEL_CRON, template)
        assert b"RUNNING" in query(client, STATUS, next_job + 1)
        assert b"No active cron" in query(client, CRONS)
        query(client, CANCEL_CRON, template, result=5)
        assert not select.select([slow], [], [], 0)[0]


def check_quota():
    with ExitStack() as stack:
        port, _ = start_scheduler(stack)
        alice = stack.enter_context(login(port, b"alice"))
        bob = stack.enter_context(login(port, b"bob"))
        worker, _ = register(port, stack, b"quota", cores=4, load=0)

        first, _, _ = submit(alice, cores=3)
        assignment(worker, first)
        # Hold all cores, then queue both users' jobs before releasing one core.
        # The extra job can start since Bob has no queued work yet.
        extra, _, _ = submit(alice)
        assignment(worker, extra)
        alice_waiting, _, _ = submit(alice)
        bob_waiting, _, _ = submit(bob)
        done(worker, extra)
        assignment(worker, bob_waiting)
        assert b"QUEUED" in query(alice, STATUS, alice_waiting)
        done(worker, first)
        assignment(worker, alice_waiting)


def check_client_follow():
    with ExitStack() as stack:
        tcp, udp = start_scheduler(stack)
        worker, _ = register(tcp, stack, b"logs", cores=2, load=0)
        with subprocess.Popen(
            [str(ROOT / "build/client"), "127.0.0.1", str(tcp),
             "-user", "ananya", "-discovery-port", str(udp)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        ) as client:
            try:
                output = bytearray()

                def wait_for(text):
                    deadline = time.monotonic() + 3
                    while text not in output:
                        left = deadline - time.monotonic()
                        if left <= 0 or not select.select([client.stdout], [], [], left)[0]:
                            raise AssertionError((text, bytes(output)))
                        data = os.read(client.stdout.fileno(), 8192)
                        if not data:
                            raise AssertionError((text, bytes(output)))
                        output.extend(data)
                    del output[:output.index(text) + len(text)]

                def command(line):
                    client.stdin.write(line + b"\n")
                    client.stdin.flush()

                wait_for(b"client> ")
                command(b"submit true -cores 1 -ram 32 -time 30 -prio 2")
                assignment(worker, 1)
                wait_for(b"RUNNING on Worker")
                command(b"logs 1 -f")
                wait_for(b"Press Ctrl+C to stop.")
                client.send_signal(signal.SIGINT)
                wait_for(b"Stopped following job 1.")
                wait_for(b"client> ")

                command(b"logs 1 -f")
                wait_for(b"Press Ctrl+C to stop.")
                done(worker, 1)
                wait_for(b"-- Job 1 finished --")
                wait_for(b"client> ")

                command(b"logs 9999 -f")
                wait_for(b"Unknown job 9999")
                wait_for(b"client> ")
                command(b"quit")
                assert client.wait(timeout=3) == 0
            finally:
                if client.poll() is None:
                    client.kill()


if __name__ == "__main__":
    check_commands_and_logs()
    check_quota()
    check_client_follow()
    print("PASS: discovery, nodes, status, load-aware choice, cancellation, dependencies, logs, cron, and quota")