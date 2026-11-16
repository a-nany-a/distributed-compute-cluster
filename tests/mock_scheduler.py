#!/usr/bin/env python3
"""Multi-client mock Scheduler for testing the OSN Zenith Client.

Run from the repository root:
    python3 tests/mock_scheduler.py

Optional:
    python3 tests/mock_scheduler.py --host 127.0.0.1 --port 8080 \
        --discovery-port 9999 --follow-delay 12

This is a test-only Scheduler, not a replacement for the real Scheduler.
"""

import argparse
import socket
import struct
import threading

# Client <-> Scheduler message IDs from common/proto.h
MSG_LOGIN = 200
MSG_LOGIN_ACK = 201
MSG_SUBMIT = 202
MSG_SUBMIT_RESP = 203
MSG_NODES = 204
MSG_STATUS = 205
MSG_LOGS = 206
MSG_LOGS_FOLLOW = 207
MSG_LOGS_UNFOLLOW = 208
MSG_LOG_CHUNK = 209
MSG_LOG_END = 210
MSG_CANCEL = 211
MSG_MIGRATE = 212
MSG_CRONS = 213
MSG_CANCEL_CRON = 214
MSG_REPLY = 215
MSG_ERROR = 217

RES_OK = 0
HEADER = struct.Struct("!II")
INT32 = struct.Struct("<i")
RESULT = struct.Struct("<i")
SUBMIT_RESPONSE = struct.Struct("<iiii")

DISCOVERY_REQUEST = b"OSN_DISCOVER"
DISCOVERY_REPLY = "OSN_SCHEDULER"


def receive_exact(conn, size):
    chunks = bytearray()

    while len(chunks) < size:
        chunk = conn.recv(size - len(chunks))
        if not chunk:
            return None
        chunks.extend(chunk)

    return bytes(chunks)


def receive_message(conn):
    header = receive_exact(conn, HEADER.size)

    if header is None:
        return None

    msg_type, length = HEADER.unpack(header)

    if length > 64 * 1024 * 1024:
        raise ValueError(f"Payload too large: {length}")

    payload = receive_exact(conn, length) if length else b""

    if payload is None:
        return None

    return msg_type, payload


def udp_discovery_server(tcp_port, discovery_port, stop_event):
    """Listen for UDP discovery requests and advertise the TCP port."""

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)

    try:
        sock.bind(("0.0.0.0", discovery_port))
    except OSError:
        sock.close()
        raise

    sock.settimeout(1.0)

    print(
        f"[Mock Scheduler] UDP discovery listening on port "
        f"{discovery_port}",
        flush=True
    )

    try:
        while not stop_event.is_set():
            try:
                data, address = sock.recvfrom(1024)
            except socket.timeout:
                continue

            if data.strip() != DISCOVERY_REQUEST:
                continue

            response = f"{DISCOVERY_REPLY} {tcp_port}".encode()

            try:
                sock.sendto(response, address)
                print(
                    f"[Mock Scheduler] Discovery reply sent to "
                    f"{address}: {response.decode()}",
                    flush=True
                )
            except OSError as error:
                print(
                    f"[Mock Scheduler] UDP reply failed: {error}",
                    flush=True
                )
    finally:
        sock.close()
        print("[Mock Scheduler] UDP discovery stopped.", flush=True)


class ClientSession:
    def __init__(self, conn, address, follow_delay):
        self.conn = conn
        self.address = address
        self.follow_delay = follow_delay

        self.send_lock = threading.Lock()
        self.follow_lock = threading.Lock()
        self.follow_events = {}
        self.closed = threading.Event()

    def send_message(self, msg_type, payload=b""):
        packet = HEADER.pack(msg_type, len(payload)) + payload

        with self.send_lock:
            if self.closed.is_set():
                return False

            try:
                self.conn.sendall(packet)
                return True
            except (ConnectionError, OSError):
                self.closed.set()
                return False

    def send_reply(self, text="Mock scheduler: request received.\n"):
        self.send_message(
            MSG_REPLY,
            RESULT.pack(RES_OK) + text.encode()
        )

    def start_follow(self, payload):
        if len(payload) < INT32.size:
            self.send_message(
                MSG_ERROR,
                RESULT.pack(1) + b"Invalid job reference\n"
            )
            return

        job_id = INT32.unpack_from(payload)[0]
        stop_event = threading.Event()

        with self.follow_lock:
            previous = self.follow_events.get(job_id)

            if previous is not None:
                previous.set()

            self.follow_events[job_id] = stop_event

        output = INT32.pack(job_id) + (
            f"Mock job {job_id}: following output...\n".encode()
        )

        self.send_message(MSG_LOG_CHUNK, output)

        print(
            f"[{self.address}] Following logs for job {job_id}; "
            f"completion in {self.follow_delay:g}s unless unfollowed.",
            flush=True
        )

        def finish_later():
            if not stop_event.wait(self.follow_delay):
                self.send_message(
                    MSG_LOG_CHUNK,
                    INT32.pack(job_id) +
                    b"Mock job is still running...\n"
                )

                self.send_message(
                    MSG_LOG_END,
                    INT32.pack(job_id)
                )

                print(
                    f"[{self.address}] Sent natural MSG_LOG_END "
                    f"for job {job_id}.",
                    flush=True
                )

            with self.follow_lock:
                if self.follow_events.get(job_id) is stop_event:
                    self.follow_events.pop(job_id, None)

        threading.Thread(
            target=finish_later,
            daemon=True
        ).start()

    def stop_follow(self, payload):
        if len(payload) < INT32.size:
            return

        job_id = INT32.unpack_from(payload)[0]

        with self.follow_lock:
            event = self.follow_events.pop(job_id, None)

        if event is not None:
            event.set()

        self.send_message(
            MSG_LOG_END,
            INT32.pack(job_id)
        )

        print(
            f"[{self.address}] Received unfollow for job {job_id}.",
            flush=True
        )

    def run(self):
        try:
            first = receive_message(self.conn)

            if first is None:
                return

            msg_type, payload = first

            if msg_type != MSG_LOGIN:
                print(
                    f"[{self.address}] Expected MSG_LOGIN, got {msg_type}.",
                    flush=True
                )
                return

            username = payload.split(b"\0", 1)[0].decode(
                "utf-8", "replace"
            )

            print(
                f"[{self.address}] Login from username={username!r}.",
                flush=True
            )

            self.send_message(
                MSG_LOGIN_ACK,
                RESULT.pack(RES_OK)
            )

            while not self.closed.is_set():
                message = receive_message(self.conn)

                if message is None:
                    break

                msg_type, payload = message

                print(
                    f"[{self.address}] Received type={msg_type}, "
                    f"payload={len(payload)} bytes.",
                    flush=True
                )

                if msg_type == MSG_SUBMIT:
                    response = SUBMIT_RESPONSE.pack(
                        RES_OK, 1, 0, 1
                    )
                    self.send_message(MSG_SUBMIT_RESP, response)

                elif msg_type in (
                    MSG_NODES,
                    MSG_STATUS,
                    MSG_LOGS,
                    MSG_CANCEL,
                    MSG_MIGRATE,
                    MSG_CRONS,
                    MSG_CANCEL_CRON
                ):
                    self.send_reply()

                    if msg_type == MSG_LOGS and len(payload) >= INT32.size:
                        job_id = INT32.unpack_from(payload)[0]

                        self.send_message(
                            MSG_LOG_CHUNK,
                            INT32.pack(job_id) +
                            b"Mock one-shot log output.\n"
                        )

                        self.send_message(
                            MSG_LOG_END,
                            INT32.pack(job_id)
                        )

                elif msg_type == MSG_LOGS_FOLLOW:
                    self.start_follow(payload)

                elif msg_type == MSG_LOGS_UNFOLLOW:
                    self.stop_follow(payload)

                else:
                    self.send_message(
                        MSG_ERROR,
                        RESULT.pack(1) +
                        b"Unsupported mock request\n"
                    )

        except (ConnectionError, OSError, ValueError) as error:
            print(
                f"[{self.address}] Connection ended: {error}",
                flush=True
            )

        finally:
            self.closed.set()

            with self.follow_lock:
                for event in self.follow_events.values():
                    event.set()

                self.follow_events.clear()

            try:
                self.conn.close()
            except OSError:
                pass

            print(
                f"[{self.address}] Session closed.",
                flush=True
            )


def main():
    parser = argparse.ArgumentParser(
        description="OSN Zenith mock Scheduler"
    )

    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--discovery-port", type=int, default=9999)
    parser.add_argument(
        "--follow-delay",
        type=float,
        default=12.0,
        help="Seconds before a followed job naturally ends"
    )

    args = parser.parse_args()

    if not (1 <= args.port <= 65535):
        parser.error("--port must be between 1 and 65535")

    if not (1 <= args.discovery_port <= 65535):
        parser.error("--discovery-port must be between 1 and 65535")

    if args.follow_delay < 0:
        parser.error("--follow-delay cannot be negative")

    stop_event = threading.Event()

    # Start UDP discovery before accepting TCP clients.
    discovery_thread = threading.Thread(
        target=udp_discovery_server,
        args=(args.port, args.discovery_port, stop_event),
        daemon=True
    )

    try:
        discovery_thread.start()
    except OSError as error:
        parser.error(f"Could not start UDP discovery: {error}")

    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)

    try:
        server.bind((args.host, args.port))
        server.listen(16)

        print(
            f"[Mock Scheduler] TCP listening on "
            f"{args.host}:{args.port}",
            flush=True
        )

        print(
            "[Mock Scheduler] Supports multiple clients, UDP discovery, "
            "delayed log completion, and Ctrl+C unfollow testing.",
            flush=True
        )

        while True:
            conn, address = server.accept()

            print(
                f"Accepted client {address}.",
                flush=True
            )

            session = ClientSession(
                conn,
                address,
                args.follow_delay
            )

            threading.Thread(
                target=session.run,
                daemon=True
            ).start()

    except KeyboardInterrupt:
        print(
            "\n[Mock Scheduler] Stopping...",
            flush=True
        )

    finally:
        stop_event.set()
        server.close()
        discovery_thread.join(timeout=2)


if __name__ == "__main__":
    main()
