import socket
import struct

HOST = "127.0.0.1"
PORT = 8080

def receive_exact(conn, size):
    data = b""
    while len(data) < size:
        chunk = conn.recv(size - len(data))
        if not chunk:
            return None
        data += chunk
    return data

def receive_message(conn):
    header = receive_exact(conn, 8)
    if header is None:
        return None

    msg_type, length = struct.unpack("!II", header)
    payload = receive_exact(conn, length) if length else b""

    if payload is None:
        return None

    return msg_type, payload

def send_message(conn, msg_type, payload=b""):
    header = struct.pack("!II", msg_type, len(payload))
    conn.sendall(header + payload)

def main():
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind((HOST, PORT))
    server.listen(1)

    print(f"Mock scheduler listening on {HOST}:{PORT}")

    conn, address = server.accept()
    print("Client connected:", address)

    try:
        message = receive_message(conn)
        if message is None:
            return

        msg_type, payload = message
        print("Received login:", msg_type)

        if msg_type != 200:
            print("Expected MSG_LOGIN")
            return

        username = payload.split(b"\0", 1)[0].decode()
        print("Username:", username)

        # MSG_LOGIN_ACK = 201, RES_OK = 0
        send_message(conn, 201, struct.pack("<i", 0))
        print("Login accepted.")

        while True:
            message = receive_message(conn)
            if message is None:
                break

            msg_type, payload = message
            print(f"Received message type={msg_type}, payload={len(payload)} bytes")

            # MSG_SUBMIT_RESP
            if msg_type == 202:
                response = struct.pack("<iiii", 0, 1, 0, 1)
                send_message(conn, 203, response)
                print("Sent fake submission response for Job 1.")

            # Generic MSG_REPLY for other commands
            elif msg_type in (204, 205, 206, 211, 212, 213, 214):
                response = struct.pack("<i", 0) + b"Mock scheduler: request received.\n"
                send_message(conn, 215, response)

            elif msg_type == 207:  # MSG_LOGS_FOLLOW
                job_id = struct.unpack("<i", payload[:4])[0]
                print(f"Client requested log follow for Job {job_id}")

                output = struct.pack("<i", job_id) + b"Mock job output: running...\n"
                send_message(conn, 209, output)

                # Simulate the job finishing naturally.
                send_message(conn, 210, struct.pack("<i", job_id))
                print(f"Sent natural MSG_LOG_END for Job {job_id}")


            elif msg_type == 208:  # MSG_LOGS_UNFOLLOW
                job_id = struct.unpack("<i", payload[:4])[0]
                print(f"Client stopped following Job {job_id}")

                send_message(
                    conn,
                    210,
                    struct.pack("<i", job_id)
                )

                print(f"Sent MSG_LOG_END for Job {job_id}")

    except (ConnectionError, OSError) as error:
        print("Connection ended:", error)

    finally:
        conn.close()
        server.close()
        print("Mock scheduler stopped.")

if __name__ == "__main__":
    main()
