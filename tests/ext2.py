from pathlib import Path
import struct
import subprocess

root = Path("build/ext2-source")
(root / "sub").mkdir(parents=True, exist_ok=True)
(root / "sub/pattern").write_bytes(bytes(range(256)) * 65)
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
