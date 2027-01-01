"""Use real QEMU HID reports, including more than a full transfer/event ring."""
import json
import socket
import subprocess
import sys
import tempfile
import time


def command(name, **args):
    qmp.sendall(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
    while True:
        message = json.loads(replies.readline())
        if "error" in message:
            raise RuntimeError(message)
        if "return" in message:
            return


text = (" " * 85 + "rotate 90\nclear\n↑↑\nrotate 18↑↓0\n"
        "clear --history\n↑rotate 240\nrotate 270\nrotate 360\n"
        "rotate\nrotate\nclear -a\n↑exit 44\b3\n")
with tempfile.TemporaryDirectory(dir="build") as tmp, socket.socket(socket.AF_UNIX) as server:
    path = tmp + "/qmp"
    server.bind(path)
    server.listen(1)
    server.settimeout(10)
    proc = subprocess.Popen([*sys.argv[1:], "-qmp", "unix:" + path], stdout=subprocess.PIPE)
    try:
        with server.accept()[0] as qmp, qmp.makefile("rb") as replies:
            assert "QMP" in json.loads(replies.readline())
            command("qmp_capabilities")
            for i, ch in enumerate(text):
                token = proc.stdout.read(1)
                if token != b">":
                    raise RuntimeError(token + proc.stdout.read())
                if i == 160:
                    command("device_del", id="kbd")
                    time.sleep(0.25)
                    command("device_add", driver="usb-kbd", id="kbd2", bus="xhci.0")
                    time.sleep(0.6)
                key = {" ": "spc", "\n": "ret", "\b": "backspace", "-": "minus",
                       "↑": "up", "↓": "down"}.get(ch, ch)
                command("send-key", keys=[{"type": "qcode", "data": key}], **{"hold-time": 12})
                # The guest can wake up before QEMU releases a key.
                time.sleep(0.035)
            output = proc.stdout.read()
            print(output.decode(), end="")
            if proc.wait() != 33 or not output.startswith(b"PASS:"):
                raise SystemExit(1)
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait()
sys.exit(33)
