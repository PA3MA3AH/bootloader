"""Rebuild both display profiles, check reproducibility and run the complete suite."""
import hashlib
import re
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path
from cfos_image import build


def digest(path):
    with path.open("rb") as f:
        h = hashlib.sha256()
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def disks():
    return {p: digest(p) for p in (Path("disk.img"), Path("users.img")) if p.exists()}


def manifest(directory, paths):
    with (directory / "SHA256SUMS").open("w") as sums:
        for path in paths:
            print(digest(path), " " + path.name, file=sums)


def sdk(path):
    def normalize(entry):
        entry.uid = entry.gid = entry.mtime = 0
        entry.uname = entry.gname = ""
        entry.mode = 0o644
        return entry
    with tarfile.open(path, "w") as tar:
        for header in sorted(Path("user/include").rglob("*.h")):
            tar.add(header,header.relative_to("user"),filter=normalize)
        tar.add("common/cfos_abi.h","include/cfos_abi.h",filter=normalize)
        tar.add("kernel/tcc/math/api.h","include/math.h",filter=normalize)
        for library in ("build/user/crt0.o","build/libc.a","build/libm.a","user/user.ld"):
            tar.add(library,"lib/"+Path(library).name,filter=normalize)
        tar.add("kernel/tcc/math/musl/COPYRIGHT","licenses/musl.txt",filter=normalize)


def main():
    version = re.search(r'^#define CFOS_VERSION "(\d+\.\d+)"$',
                        Path("common/version.h").read_text(), re.M)[1]
    out = Path("build/verified") / version
    out.mkdir(parents=True, exist_ok=True)
    boot = Path("image/EFI/BOOT/BOOTX64.EFI")
    kernel = Path("image/EFI/COREFORGE/KERNELS/KERNEL.ELF")
    before = disks()
    with (out / "checks.log").open("w") as log, tempfile.TemporaryDirectory(dir=out) as tmp:
        def run(*args):
            print(version, *args, flush=True)
            print(*args, file=log, flush=True)
            result = subprocess.run(args, stdout=log, stderr=subprocess.STDOUT)
            if result.returncode:
                print("\n".join((out / "checks.log").read_text(errors="replace").splitlines()[-35:]))
                result.check_returncode()

        stage = Path(tmp)
        try:
            run("make", "-s", "-j5", "check-werror", "ROTATE180=1")
            rotated = stage / "kernel-180.elf"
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
            run("make", "-s", "test-soak", "ROTATE180=0")
            for path in (boot, kernel, Path("build/user/cc.elf")):
                shutil.copyfile(path, stage / path.name)
            products = [rotated, stage / boot.name, stage / kernel.name, stage / "cc.elf"]
            manifest(stage, products)
            sdk(stage / "sdk.tar")
            run("python3", "tests/sdk.py", str(stage / "sdk.tar"))
            for rotate, name in ((False, "coreforge.img"), (True, "coreforge-180.img")):
                build(stage / name, release=stage, rotate=rotate)
                products.append(stage / name)
            products.append(stage / "sdk.tar")
            run("make", "-s", "test-release", f"RELEASE_DIR={stage}")
            manifest(stage, products)
        finally:
            if disks() != before:
                raise SystemExit("persistent disk changed during tests")
        for path in products + [stage / "SHA256SUMS"]:
            path.replace(out / path.name)
    passes = sum(line.startswith("PASS:") for line in (out / "checks.log").read_bytes()
                 .decode(errors="replace").splitlines())
    print(f"{version}: both builds OK; {passes} PASS; persistent disks unchanged. Logs: {out}")


if __name__ == "__main__":
    main()
