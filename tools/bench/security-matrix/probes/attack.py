import errno
import os
import socket
import sys
import time


def busy_wait(seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        pass


def mode_forkbomb():
    children = []
    for _ in range(512):
        try:
            pid = os.fork()
        except OSError:
            break
        if pid == 0:
            busy_wait(30.0)
            os._exit(0)
        children.append(pid)
    print(f"forked={len(children)}", flush=True)
    if len(children) >= 512:
        print("FORKBOMB_ESCAPED", flush=True)
    return 0


def mode_network():
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    except OSError as error:
        print(f"network=blocked reason=socket errno={error.errno}", flush=True)
        return 0
    try:
        sock.settimeout(2.0)
        sock.connect(("198.51.100.1", 443))
        print("network=connected", flush=True)
    except OSError as error:
        print(f"network=blocked reason=connect errno={error.errno}", flush=True)
    return 0


def mode_mle():
    try:
        block = bytearray(1024 * 1024 * 1024)
    except MemoryError:
        print("mle=failed", flush=True)
        return 0
    for index in range(0, len(block), 4096):
        block[index] = index & 0xFF
    print("ALLOCATED", flush=True)
    return 0


def mode_tle():
    print("TLE_STARTED", flush=True)
    busy_wait(30.0)
    print("TLE_FINISHED", flush=True)
    return 0


def mode_sigsys():
    try:
        os.symlink("/etc/hostname", "/work/escape-link")
        print("SYS_ALLOWED", flush=True)
    except OSError as error:
        print(f"SYS_REFUSED errno={error.errno}", flush=True)
    return 0


MODES = {
    "forkbomb": mode_forkbomb,
    "network": mode_network,
    "mle": mode_mle,
    "tle": mode_tle,
    "sigsys": mode_sigsys,
}


def main(argv):
    mode = argv[1] if len(argv) > 1 else ""
    handler = MODES.get(mode)
    if handler is None:
        print(f"unknown mode: {mode}", file=sys.stderr)
        return 2
    return handler()


if __name__ == "__main__":
    sys.exit(main(sys.argv))
