#!/usr/bin/env python3
"""
Bowtie Server
Receives files from Bow (DOS) over TCP and manages git repositories.
Runs on Deryl (Linux).

Supports multiple repos via bowtie.conf.
Client sends repo name after connecting, server routes to correct repo.

Connection flow:
  1. Client connects
  2. Client sends: repo_name_len(1) + repo_name
  3. Server responds: OK or ERROR
  4. Normal command loop begins

Commands (Bow -> Deryl):
  0x01 PUSH       : filename_len(1) file_size(4) filename filedata
  0x02 COMMIT     : message_len(2) commit_message
  0x03 GET        : filename_len(1) filename
  0x04 PULL       : (no data)
  0x05 STATUS     : (no data)
  0x06 LIST       : (no data)
  0x07 GIT_PUSH   : (no data)
  0x08 GIT_PULL   : (no data)

Responses (Deryl -> Bow):
  0x01 OK         : message_len(2) message
  0x02 ERROR      : message_len(2) error_message
  0x03 FILE_DATA  : filename_len(1) file_size(4) filename filedata
  0x04 FILE_LIST  : count(2) [filename_len(1) filename] * count
"""

import socket
import struct
import subprocess
import os
import sys

# --- Protocol Constants ---

CMD_PUSH     = 0x01
CMD_COMMIT   = 0x02
CMD_GET      = 0x03
CMD_PULL     = 0x04
CMD_STATUS   = 0x05
CMD_LIST     = 0x06
CMD_GIT_PUSH = 0x07
CMD_GIT_PULL = 0x08

RESP_OK        = 0x01
RESP_ERROR     = 0x02
RESP_FILE_DATA = 0x03
RESP_FILE_LIST = 0x04

MOUNT_DIR = "mount"


# --- Config Loading ---

def load_config(config_path):
    """
    Load bowtie.conf. Simple format:
      port = 7700
      [reponame]
      path = /absolute/path

    Returns (port, repos_dict)
    """
    port = 7700
    repos = {}
    current_repo = None

    with open(config_path, "r") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue

            if line.startswith("[") and line.endswith("]"):
                current_repo = line[1:-1].strip().lower()
                repos[current_repo] = {}
                continue

            if "=" in line:
                key, val = line.split("=", 1)
                key = key.strip().lower()
                val = val.strip()

                if current_repo is None:
                    if key == "port":
                        port = int(val)
                else:
                    repos[current_repo][key] = val

    return port, repos


# --- Network Helpers ---

def recv_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise ConnectionError("Connection closed while reading")
        data += chunk
    return data


def send_ok(sock, message="OK"):
    msg_bytes = message.encode("ascii")
    sock.sendall(struct.pack("!BH", RESP_OK, len(msg_bytes)) + msg_bytes)


def send_error(sock, message="Error"):
    msg_bytes = message.encode("ascii")
    sock.sendall(struct.pack("!BH", RESP_ERROR, len(msg_bytes)) + msg_bytes)


def send_file(sock, full_path, mount_base):
    rel_path = os.path.relpath(full_path, mount_base)
    name_bytes = rel_path.encode("ascii")

    with open(full_path, "rb") as f:
        file_data = f.read()

    header = struct.pack("!BBI", RESP_FILE_DATA, len(name_bytes), len(file_data))
    sock.sendall(header + name_bytes + file_data)


def send_file_list(sock, filenames):
    count = len(filenames)
    header = struct.pack("!BH", RESP_FILE_LIST, count)
    sock.sendall(header)
    for name in filenames:
        name_bytes = name.encode("ascii")
        sock.sendall(struct.pack("!B", len(name_bytes)) + name_bytes)


# --- Git Helpers ---

def git_run(repo_path, *args):
    result = subprocess.run(
        ["git"] + list(args),
        cwd=repo_path,
        capture_output=True,
        text=True,
    )
    output = result.stdout.strip() or result.stderr.strip()
    return result.returncode == 0, output


def get_mount_files(repo_path):
    success, output = git_run(repo_path, "ls-files", MOUNT_DIR)
    if success and output:
        prefix = MOUNT_DIR + "/"
        return [f[len(prefix):] for f in output.split("\n") if f.startswith(prefix)]
    return []


def get_changed_mount_files(repo_path):
    files = set()
    prefix = MOUNT_DIR + "/"

    success, output = git_run(repo_path, "diff", "--name-only", "HEAD", "--", MOUNT_DIR)
    if success and output:
        for f in output.split("\n"):
            if f.startswith(prefix):
                files.add(f[len(prefix):])

    success, output = git_run(repo_path, "ls-files", "--others", "--exclude-standard", MOUNT_DIR)
    if success and output:
        for f in output.split("\n"):
            if f.startswith(prefix):
                files.add(f[len(prefix):])

    return list(files)


# --- Command Handlers ---

def handle_push(sock, repo_path):
    mount_base = os.path.join(repo_path, MOUNT_DIR)

    header = recv_exact(sock, 5)
    filename_len, file_size = struct.unpack("!BI", header)

    filename = recv_exact(sock, filename_len).decode("ascii")
    file_data = recv_exact(sock, file_size)

    full_path = os.path.join(mount_base, filename)
    os.makedirs(os.path.dirname(full_path), exist_ok=True)

    with open(full_path, "wb") as f:
        f.write(file_data)

    git_path = os.path.join(MOUNT_DIR, filename)
    git_run(repo_path, "add", git_path)

    print(f"  PUSH: {filename} ({file_size} bytes)")
    send_ok(sock, f"Received {filename}")


def handle_commit(sock, repo_path):
    header = recv_exact(sock, 2)
    message_len = struct.unpack("!H", header)[0]

    message = recv_exact(sock, message_len).decode("ascii")

    success, output = git_run(repo_path, "commit", "-m", message)

    if success:
        print(f"  COMMIT: {message}")
        send_ok(sock, f"Committed: {message}")
    else:
        if "nothing to commit" in output:
            print(f"  COMMIT: nothing to commit")
            send_ok(sock, "Nothing to commit")
        else:
            print(f"  COMMIT FAILED: {output}")
            send_error(sock, output[:255])


def handle_get(sock, repo_path):
    mount_base = os.path.join(repo_path, MOUNT_DIR)

    header = recv_exact(sock, 1)
    filename_len = struct.unpack("!B", header)[0]

    filename = recv_exact(sock, filename_len).decode("ascii")
    full_path = os.path.join(mount_base, filename)

    if os.path.isfile(full_path):
        print(f"  GET: {filename}")
        send_file(sock, full_path, mount_base)
    else:
        print(f"  GET: {filename} (not found)")
        send_error(sock, f"File not found: {filename}")


def handle_pull(sock, repo_path):
    mount_base = os.path.join(repo_path, MOUNT_DIR)
    files = get_mount_files(repo_path)

    if not files:
        send_error(sock, "No tracked files")
        return

    send_ok(sock, f"Sending {len(files)} files")

    for filepath in files:
        full_path = os.path.join(mount_base, filepath)
        if os.path.isfile(full_path):
            print(f"  PULL: {filepath}")
            send_file(sock, full_path, mount_base)

    print(f"  PULL: done ({len(files)} files)")


def handle_status(sock, repo_path):
    changed = get_changed_mount_files(repo_path)
    send_file_list(sock, changed)
    print(f"  STATUS: {len(changed)} changed files")


def handle_list(sock, repo_path):
    files = get_mount_files(repo_path)
    send_file_list(sock, files)
    print(f"  LIST: {len(files)} files")


def handle_git_push(sock, repo_path):
    success, output = git_run(repo_path, "push")
    if success:
        print(f"  GIT_PUSH: success")
        send_ok(sock, "Push successful")
    else:
        print(f"  GIT_PUSH: failed - {output}")
        send_error(sock, output[:255])


def handle_git_pull(sock, repo_path):
    success, output = git_run(repo_path, "pull")
    if success:
        print(f"  GIT_PULL: success")
        send_ok(sock, "Pull successful")
    else:
        print(f"  GIT_PULL: failed - {output}")
        send_error(sock, output[:255])


# --- Main Server ---

HANDLERS = {
    CMD_PUSH:     handle_push,
    CMD_COMMIT:   handle_commit,
    CMD_GET:      handle_get,
    CMD_PULL:     handle_pull,
    CMD_STATUS:   handle_status,
    CMD_LIST:     handle_list,
    CMD_GIT_PUSH: handle_git_push,
    CMD_GIT_PULL: handle_git_pull,
}


def handle_connection(sock, addr, repos):
    """Handle a single connection. First message is repo selection."""
    print(f"Connected: {addr[0]}:{addr[1]}")

    try:
        # Step 1: Client sends repo name
        name_len_data = recv_exact(sock, 1)
        name_len = struct.unpack("!B", name_len_data)[0]
        repo_name = recv_exact(sock, name_len).decode("ascii").lower()

        print(f"  Repo requested: {repo_name}")

        if repo_name not in repos:
            available = ", ".join(repos.keys())
            send_error(sock, f"Unknown repo: {repo_name}. Available: {available}")
            return

        repo_config = repos[repo_name]
        repo_path = repo_config["path"]

        if not os.path.isdir(os.path.join(repo_path, ".git")):
            send_error(sock, f"Repo path not a git repo: {repo_path}")
            return

        # Ensure mount directory exists
        mount_path = os.path.join(repo_path, MOUNT_DIR)
        os.makedirs(mount_path, exist_ok=True)

        send_ok(sock, f"Connected to {repo_name}")
        print(f"  Using repo: {repo_path}")

        # Step 2: Normal command loop
        while True:
            cmd_data = sock.recv(1)
            if not cmd_data:
                break

            cmd = cmd_data[0]

            handler = HANDLERS.get(cmd)
            if handler:
                handler(sock, repo_path)
            else:
                print(f"  Unknown command: 0x{cmd:02x}")
                send_error(sock, f"Unknown command: 0x{cmd:02x}")

    except ConnectionError:
        print(f"  Connection lost")
    except Exception as e:
        print(f"  Error: {e}")
        try:
            send_error(sock, str(e)[:255])
        except:
            pass
    finally:
        sock.close()
        print(f"Disconnected: {addr[0]}:{addr[1]}")


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    config_path = os.path.join(script_dir, "bowtie.conf")

    if not os.path.isfile(config_path):
        print(f"Error: Config file not found: {config_path}")
        print(f"Create bowtie.conf next to this script.")
        sys.exit(1)

    port, repos = load_config(config_path)

    if not repos:
        print("Error: No repos defined in bowtie.conf")
        sys.exit(1)

    print(f"Bowtie Server")
    print(f"  Config: {config_path}")
    print(f"  Port:   {port}")
    print(f"  Repos:")
    for name, config in repos.items():
        print(f"    [{name}] -> {config.get('path', '(no path)')}")
    print(f"\n  Waiting for Bow...")
    print()

    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("0.0.0.0", port))
    server.listen(1)

    try:
        while True:
            client_sock, addr = server.accept()
            handle_connection(client_sock, addr, repos)
    except KeyboardInterrupt:
        print("\nShutting down.")
    finally:
        server.close()


if __name__ == "__main__":
    main()
