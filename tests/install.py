"""Boot the unmodified installation with OVMF, write uname in sh, restart."""
import json
import os
from pathlib import Path
import re
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, "scripts")
from cfos_image import build, partition, START, ESP


def command(qmp, replies, operation, **args):
    qmp.sendall(json.dumps({"execute": operation, "arguments": args}).encode()+b"\n")
    while True:
        message = json.loads(replies.readline())
        if "error" in message:
            raise RuntimeError(message)
        if "return" in message:
            return


def boot(root, image, ram, name):
    variables = root / (name+".fd")
    shutil.copyfile(sys.argv[2], variables)
    with socket.socket(socket.AF_UNIX) as server:
        path = str(root/name)
        server.bind(path)
        server.listen(1)
        server.settimeout(15)
        args = ["qemu-system-x86_64", "-machine","q35,accel=tcg","-cpu","max","-m",str(ram),
                "-display","none","-monitor","none","-serial","stdio","-nic","none",
                "-qmp","unix:"+path,"-no-reboot",
                "-drive",f"if=pflash,format=raw,readonly=on,file={sys.argv[1]}",
                "-drive",f"if=pflash,format=raw,file={variables}",
                "-drive",f"file={image},if=none,id=os,format=raw",
                "-device","ide-hd,drive=os,bus=ide.0,bootindex=1"]
        with subprocess.Popen(args,stdin=subprocess.PIPE,stdout=subprocess.PIPE,bufsize=0) as proc:
            try:
                with server.accept()[0] as qmp, qmp.makefile("rb") as replies:
                    qmp.settimeout(10)
                    assert "QMP" in json.loads(replies.readline())
                    command(qmp,replies,"qmp_capabilities")
                    output = bytearray()
                    deadline = time.monotonic()+45
                    while b"Selected ELF kernel loaded successfully" not in output:
                        remaining = deadline-time.monotonic()
                        if remaining <= 0 or not select.select([proc.stdout],[],[],remaining)[0]:
                            raise RuntimeError(output[-1200:])
                        data = os.read(proc.stdout.fileno(),4096)
                        if not data:
                            raise RuntimeError(output[-1200:])
                        output.extend(data)
                    # Let the normal F5 window expire before typing into Ring 3.
                    time.sleep(5)
                    for ch in f"uname > /sd0p1/{name}.txt\nexit\nr":
                        key = {" ":"spc",">":"dot","/":"slash",".":"dot","\n":"ret"}.get(ch,ch)
                        keys = ["shift",key] if ch == ">" else [key]
                        command(qmp,replies,"send-key",
                                keys=[{"type":"qcode","data":k} for k in keys], **{"hold-time":18})
                        time.sleep(0.06 if ch != "\n" else 0.4)
                    assert proc.wait(timeout=15) == 0
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait()


def rejected(path, **kwargs):
    try:
        build(path,**kwargs)
    except ValueError:
        return
    raise AssertionError(f"accepted invalid image {path}")


with tempfile.TemporaryDirectory(dir="build") as tmp:
    root = Path(tmp)
    first, second, back = (root/name for name in ("first.img","second.img","back.img"))
    release = Path(sys.argv[3]) if len(sys.argv) > 3 else None
    if release:
        shutil.copyfile(release/"coreforge.img",first)
    else:
        build(first)
    rejected(first)
    boot(root,first,256,"first")
    version = re.search(rb'#define CFOS_VERSION "([^"]+)"',Path("common/version.h").read_bytes())[1]
    original = partition(first,START)
    assert b"CoreForge "+version+b" " in original and b"FIRST   TXT" in original
    build(second,current=first,release=release,rotate=bool(release))
    assert partition(second,START) == original
    if release:
        assert partition(second,ESP) == partition(release/"coreforge-180.img",ESP)
        assert partition(first,ESP) != partition(second,ESP)
    boot(root,second,512,"second")
    latest = partition(second,START)
    assert b"SECOND  TXT" in latest and b"FIRST   TXT" in latest
    assert latest.count(b"CoreForge "+version+b" ") >= 2
    build(back,current=second,previous=first)
    assert partition(back,START) == latest and partition(back,ESP) == partition(first,ESP)
    with back.open("r+b") as f:
        f.seek(ESP+510)
        f.write(b"\0")
    rejected(root/"broken.img",current=back)
    assert not (root/"broken.img").exists()
    print("PASS: " + ("release images 0/180" if release else "install") +
          ", OVMF boots at 256/512 MiB, shell writes, update, rollback and damaged ESP")
