from pathlib import Path
import struct
import subprocess
import sys

if sys.argv[1:] == ["verify"]:
    raw = Path("build/ext2-after-qemu.raw")
    raw.write_bytes(Path("build/ext2-qemu.img").read_bytes()[1 << 20:])
    subprocess.run(["e2fsck", "-fn", raw], check=True)
    data = subprocess.check_output(["debugfs", "-R", "cat /home/other", raw])
    if data != b"from Ring 3":
        raise RuntimeError("ext2 user data did not persist")
    sys.exit(0)

root = Path("build/ext2-host-source" if sys.argv[1:] == ["host"] else "build/ext2-source")
(root / "sub").mkdir(parents=True, exist_ok=True)
(root / "sub/pattern").write_bytes(bytes(range(256)) * 65)
if sys.argv[1:] == ["host"]:
    for size in (1024, 2048, 4096):
        count = size // 4
        with (root / "sparse").open("wb") as stream:
            for i, index in enumerate((12, 12 + count, 12 + count + count**2)):
                stream.seek(index * size - 1)
                stream.write(bytes([10+i, 20+i]))
        raw = Path(f"build/ext2-{size}.raw")
        with raw.open("wb") as stream:
            stream.truncate(16 << 20)
        subprocess.run(["mke2fs", "-t", "ext2", "-q", "-F", "-b", str(size),
                        "-d", root, raw], check=True)
        subprocess.run(["build/test-ext2-host", raw], check=True)
        subprocess.run(["e2fsck", "-fn", raw], check=True)
    sys.exit(0)
program = root / "ext2_user.elf"
program.write_bytes(Path("build/ext2_user.elf").read_bytes())
program.chmod(0o755)
disk = Path("build/ext2.img")
with disk.open("wb") as stream:
    mbr = bytearray(512)
    mbr[450] = 0x83
    struct.pack_into("<II", mbr, 454, 2048, 32768)
    mbr[510:] = b"\x55\xaa"
    stream.write(mbr)
    stream.truncate(17 << 20)
subprocess.run(["mke2fs", "-t", "ext2", "-q", "-F", "-b", "1024", "-d", root,
                "-E", "offset=1048576", disk, "16384"], check=True)
