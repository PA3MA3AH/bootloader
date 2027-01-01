"""Rebuild both display profiles, check reproducibility and run the complete suite."""
import hashlib
import re
import shutil
import subprocess
from pathlib import Path


def digest(path):
    with path.open("rb") as f:
        h = hashlib.sha256()
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def disks():
    return {p: digest(p) for p in (Path("disk.img"), Path("users.img")) if p.exists()}


def main():
    version = re.search(r'^#define CFOS_VERSION "(\d+\.\d+)"$',
                        Path("common/version.h").read_text(), re.M)[1]
    out = Path("build/verified") / version
    out.mkdir(parents=True, exist_ok=True)
    boot = Path("image/EFI/BOOT/BOOTX64.EFI")
    kernel = Path("image/EFI/COREFORGE/KERNELS/KERNEL.ELF")
    before = disks()
    with (out / "checks.log").open("w") as log:
        def run(*args):
            print(version, *args, flush=True)
            print(*args, file=log, flush=True)
            result = subprocess.run(args, stdout=log, stderr=subprocess.STDOUT)
            if result.returncode:
                print("\n".join((out / "checks.log").read_text(errors="replace").splitlines()[-35:]))
                result.check_returncode()

        try:
            run("make", "-s", "-j5", "check-werror", "ROTATE180=1")
            rotated = out / "kernel-180.elf"
            shutil.copyfile(kernel, rotated)
            files = [boot, Path("build/libc.a"), Path("build/libm.a"),
                     *sorted(Path("build/user").glob("*.elf"))]
            first = {p: digest(p) for p in files}
            run("make", "-s", "-j5", "check-werror", "ROTATE180=0")
            if digest(kernel) == digest(rotated):
                raise SystemExit("rotation profiles produced identical kernels")
            for path, expected in first.items():
                if digest(path) != expected:
                    raise SystemExit(f"non-reproducible: {path}")
            run("make", "-s", "-j3", "test-host", "test-qemu", "ROTATE180=0")
            if tuple(map(int,version.split("."))) >= (0,9):
                run("make", "-s", "test-soak", "ROTATE180=0")
        finally:
            if disks() != before:
                raise SystemExit("persistent disk changed during tests")
    for path in (boot, kernel, Path("build/user/cc.elf")):
        shutil.copyfile(path, out / path.name)
    with (out / "SHA256SUMS").open("w") as sums:
        for path in (rotated, out / boot.name, out / kernel.name, out / "cc.elf"):
            print(digest(path), " " + path.name, file=sums)
    passes = sum(line.startswith("PASS:") for line in (out / "checks.log").read_bytes()
                 .decode(errors="replace").splitlines())
    print(f"{version}: both builds OK; {passes} PASS; persistent disks unchanged. Logs: {out}")


if __name__ == "__main__":
    main()
