#!/usr/bin/env python3
"""Exercise manifest validation and the private lifecycle protocol."""

import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

HELLO, START, STOP, STATUS, SHUTDOWN, END_SESSION, END_USER = range(1, 8)
NEXT_EVENT = 8
VERSION = 4
STOPPED, STARTING, READY = range(3)
UID = os.getuid() or 65534
GID = os.getgid() or 65534


def exercise_peer(fd):
    with socket.socket(fileno=fd) as channel:
        channel.settimeout(3)

        def packet(operation, name="", owner=0, session=0):
            channel.sendall(struct.pack("!BB32sII", VERSION, operation, name.encode(), owner, session))
            message = channel.recv(54)
            assert len(message) == 54 and message[0] == VERSION
            return message

        def request(operation, name="", owner=0, session=0):
            return tuple(packet(operation, name, owner, session)[1:4])

        def wait(name, state, owner=0, session=0):
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if request(STATUS, name, owner, session)[:2] == (0, state):
                    return
                time.sleep(0.05)
            raise AssertionError(f"{name} {owner}/{session} did not reach state {state}")

        try:
            assert request(HELLO)[0] == 0
            assert request(STATUS, "missing")[0] == 2
            assert request(START, "desktop", UID)[0] == 1
            assert request(START, "desktop", UID, 1)[0] == 0
            assert request(START, "desktop", UID, 2)[0] == 0
            wait("bus", READY, UID)
            wait("desktop", READY, UID, 1)
            wait("desktop", READY, UID, 2)
            assert request(END_SESSION, owner=UID, session=1)[0] == 0
            wait("desktop", STOPPED, UID, 1)
            wait("desktop", READY, UID, 2)
            wait("bus", READY, UID)
            assert request(END_USER, owner=UID)[0] == 0
            wait("desktop", STOPPED, UID, 2)
            wait("bus", STOPPED, UID)
            cursor = 0
            events = []
            while True:
                message = packet(NEXT_EVENT, owner=cursor >> 32, session=cursor & 0xffffffff)
                if message[1] == 2:
                    break
                assert message[1] == 0
                sequence = struct.unpack_from("!Q", message, 12)[0]
                assert sequence == cursor + 1
                cursor = sequence
                events.append((message[2], message[20], message[22:].split(b"\0")[0]))
            assert any(state == READY and name == b"desktop" for state, _, name in events)
            assert any(state == STOPPED and exit_kind == 2 and name == b"desktop"
                       for state, exit_kind, name in events)
            assert packet(NEXT_EVENT, owner=0xffffffff, session=0xffffffff)[1] == 4
            print("garnet scope checks passed", flush=True)
        finally:
            request(SHUTDOWN)


def definition(name, scope, requires):
    return "\t".join(
        [name, scope, str(UID), str(GID), "manual", "exec", "2000",
         "1000", "0", "60000", requires, "/bin/sleep", "20"]
    )


def check(binary):
    with tempfile.TemporaryDirectory(prefix="garnet-") as temp:
        path = Path(temp)
        peer = path / "peer"
        shutil.copyfile(__file__, peer)
        peer.chmod(0o700)
        manifest = path / "services.tsv"
        rows = [definition("bus", "user", "-"), definition("desktop", "session", "bus")]
        manifest.write_text("garnet-v1\n" + "\n".join(rows) + "\n")
        subprocess.run([binary, "--check", manifest], check=True)

        invalid = path / "invalid.tsv"
        for rows in (
            [definition("a", "system", "b"), definition("b", "system", "a")],
            [definition("a", "system", "missing")],
            [definition("a", "system", "-"), definition("a", "system", "-")],
            [definition("a", "system", "b"), definition("b", "session", "-")],
        ):
            invalid.write_text("garnet-v1\n" + "\n".join(rows) + "\n")
            result = subprocess.run([binary, "--check", invalid], capture_output=True)
            assert result.returncode == 1, result

        failed_boot = definition("boot", "system", "-").replace(
            "\tmanual\t", "\tcritical\t"
        ).replace("/bin/sleep\t20", "/missing-program")
        invalid.write_text("garnet-v1\n" + failed_boot + "\n")
        result = subprocess.run(
            [binary, "--process-groups", "/bin/true", invalid],
            capture_output=True, text=True, timeout=5,
        )
        assert result.returncode == 1 and "restart budget exhausted" in result.stderr

        with subprocess.Popen(
            [binary, "--process-groups", peer, manifest],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        ) as process:
            try:
                output, _ = process.communicate(timeout=20)
            except subprocess.TimeoutExpired:
                process.terminate()
                output, _ = process.communicate(timeout=10)
                raise AssertionError(output) from None
            assert process.returncode == 0 and "garnet scope checks passed" in output, output
            print(output, end="")


if __name__ == "__main__":
    if "GARNET_CONTROL_FD" in os.environ:
        exercise_peer(int(os.environ["GARNET_CONTROL_FD"]))
    else:
        check(Path(sys.argv[1]).resolve())
