"""Use a fresh ext2 source volume and boot the guest-produced kernel with OVMF."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

disk = Path("build/selfhost.img")
start = 1 << 20
raw = Path("build/selfhost.raw")
if sys.argv[1] == "prepare":
    with tempfile.TemporaryDirectory(dir="build") as d:
        root = Path(d)
        paths = []
        for obj in map(Path, sys.argv[2:]):
            src = obj.with_suffix(".c")
            paths.append(src if src.exists() else obj)
        for name in ("common", "kernel", "user/lib", "tests", "build"):
            (root / name).mkdir(parents=True)
        paths.append(Path("user/lib/va_arg.c"))
        for path in [*paths, *Path("kernel").glob("*.h"), *Path("common").glob("*.h"),
                     *Path("kernel/lwip").rglob("*.h"), *Path("vendor/lwip/src/include").rglob("*.h"),
                     Path("tests/check.h"), Path("tests/native_main.c")]:
            (root / path.parent).mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, root / path)
        shutil.copyfile("build/user/cc.elf", root / "cc.elf")
        (root / "cc.elf").chmod(0o755)
        (root / "probe.c").write_text("#include <unistd.h>\nint main(void){return getpid()>0?42:1;}\n")
        names = "-I/sd1p1/kernel/lwip\n-I/sd1p1/vendor/lwip/src/include\n"
        names += "".join(f"/sd1p1/{p}\n" for p in paths)
        (root / "kernel.list").write_text(names)
        (root / "test.list").write_text(names.replace("/kernel/kernel.c", "/tests/native_main.c"))
        with raw.open("wb") as stream:
            stream.truncate(64 << 20)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-d", root, raw], check=True)
        with disk.open("wb") as stream:
            mbr = bytearray(512)
            mbr[450] = 0x83
            struct.pack_into("<II", mbr, 454, start // 512, raw.stat().st_size // 512)
            mbr[510:] = b"\x55\xaa"
            stream.write(mbr)
            stream.seek(start)
            with raw.open("rb") as f:
                shutil.copyfileobj(f, stream)
    sys.exit(0)

def boot():
    result = subprocess.run(sys.argv[1:])
    if result.returncode != 33:
        raise SystemExit(result.returncode or 1)

boot()
with disk.open("rb") as f, raw.open("wb") as stream:
    f.seek(start)
    shutil.copyfileobj(f, stream)
subprocess.run(["e2fsck", "-fn", raw], check=True)
data = subprocess.check_output(["debugfs", "-R", "cat /rebuilt.elf", raw])
if data[:4] != b"\x7fELF":
    raise SystemExit("missing kernel")
Path("build/test-selfhost/EFI/COREFORGE/KERNELS/KERNEL.ELF").write_bytes(data)
boot()
sys.exit(33)
