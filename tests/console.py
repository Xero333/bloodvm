"""Exercise both exit paths over a real PTY, including termios restoration."""
import os
import pty
import select
import subprocess
import termios
import time


def exercise(disconnect):
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    output = bytearray()
    deadline = time.monotonic() + 20

    def expect(token):
        while token not in output:
            if time.monotonic() > deadline or vm.poll() is not None:
                raise RuntimeError(f"Missing {token!r}: {output[-800:]!r}")
            if select.select([master], [], [], 0.1)[0]:
                output.extend(os.read(master, 4096))

    try:
        with subprocess.Popen(["./build/bloodvm"], stdin=slave, stdout=slave) as vm:
            try:
                expect(b"Type exit")
                expect(b"~ #")
                assert b"Alpine Linux" in output
                os.write(master, b"fastfetch --version\r")
                expect(b"fastfetch 2.")
                os.write(master, b"\x1d" if disconnect else b"exit\r")
                assert vm.wait(timeout=5) == 0
                assert termios.tcgetattr(slave) == original
            finally:
                if vm.poll() is None:
                    vm.kill()
    finally:
        os.close(master)
        os.close(slave)
    print("Shell, fastfetch and terminal restoration passed:", "Ctrl+]" if disconnect else "exit")


if __name__ == "__main__":
    exercise(False)
    exercise(True)
