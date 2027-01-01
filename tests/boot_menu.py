"""Use the OVMF serial console to select an EFI application on a second ESP."""
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile
import time


def expect(proc, text):
    deadline = time.monotonic() + 40
    data = bytearray()
    while not data.endswith(text):
        timeout = deadline - time.monotonic()
        if timeout <= 0 or not select.select([proc.stdout], [], [], timeout)[0]:
            raise RuntimeError(f"Expected {text!r}, got {data[-1200:]!r}")
        ch = os.read(proc.stdout.fileno(), 1)
        if not ch:
            raise RuntimeError(data[-1200:])
        data.extend(ch)
    return data


with tempfile.TemporaryDirectory(dir="build") as tmp:
    root = Path(tmp)
    for file in ("BOOT/BOOTX64.EFI", "COREFORGE/KERNELS/KERNEL.ELF"):
        dest = root / "cfos/EFI" / file
        dest.parent.mkdir(parents=True)
        shutil.copyfile(Path("image/EFI") / file, dest)
    for file in ("GRUB/grubx64.efi", "BOOT/BOOTX64.EFI", "systemd/systemd-bootx64.efi"):
        dest = root / "other/EFI" / file
        dest.parent.mkdir(parents=True)
        if file.startswith("GRUB/"):
            dest.write_bytes(b"invalid EFI image")
        else:
            shutil.copyfile("build/efi_child.efi", dest)
    shutil.copyfile(sys.argv[2], root / "vars.fd")
    args = ["qemu-system-x86_64", "-machine", "q35,accel=tcg", "-m", "256",
            "-display", "none", "-serial", "stdio", "-monitor", "none", "-nic", "none",
            "-drive", f"if=pflash,format=raw,readonly=on,file={sys.argv[1]}",
            "-drive", f"if=pflash,format=raw,file={root}/vars.fd"]
    for i, disk in enumerate(("cfos", "other")):
        args += ["-drive", f"file=fat:rw:{root}/{disk},format=raw,if=none,id={disk}",
                 "-device", f"ide-hd,drive={disk},bus=ide.{i},bootindex={i+1}"]
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0) as proc:
        try:
            menu = expect(proc, b"Current selection: 0")
            for label in (b"0: CoreForge", b"1: systemd-boot", b"2: GRUB"):
                assert label in menu, menu[-1200:]
            assert b"UEFI fallback" not in menu
            proc.stdin.write(b"\x1b[B")
            expect(proc, b"Current selection: 1")
            proc.stdin.write(b"\r")
            expect(proc, b"Child verified")
            expect(proc, b"Press Enter to return to the menu.")
            proc.stdin.write(b"\r")
            expect(proc, b"Current selection: 0")
            proc.stdin.write(b"\x1b[A")
            expect(proc, b"Current selection: 2")
            proc.stdin.write(b"\r")
            error = expect(proc, b"Press Enter to return to the menu.")
            assert b"Child verified" not in error
            proc.stdin.write(b"\r")
            expect(proc, b"Current selection: 0")
            proc.stdin.write(b"\r")
            expect(proc, b"Selected ELF kernel loaded successfully")
            print("PASS: UEFI loader discovery, cross-volume launch, return and CoreForge boot")
        finally:
            proc.terminate()
