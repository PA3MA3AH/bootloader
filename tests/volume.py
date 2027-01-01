"""Generate separate MBR/FAT32 volumes under build/ for QEMU snapshots."""
from pathlib import Path
import struct
import subprocess
import sys

kind = sys.argv[1] if len(sys.argv) > 1 else "process"
if kind not in ("system", "process", "sources", "net"):
    raise SystemExit("expected system, process, sources or net")
disk = Path("build") / f"{kind}.img"
start, sectors = 2048, 131072
with disk.open("wb") as stream:
    mbr = bytearray(512)
    mbr[450] = 0x0C
    struct.pack_into("<II", mbr, 454, start, sectors)
    mbr[510:] = b"\x55\xaa"
    stream.write(mbr)
    stream.truncate((start + sectors) * 512)
subprocess.run(["mkfs.fat", "-F", "32", "-s", "1", "--offset", str(start), disk], check=True)

# Only this freshly formatted fixture is modified. Populate the short names
# directly so tests require neither loop devices nor a mounted filesystem.
with disk.open("r+b") as stream:
    def write(lba, offset, data):
        stream.seek((start + lba) * 512 + offset)
        stream.write(data)

    stream.seek(start * 512)
    boot = stream.read(512)
    fat = struct.unpack_from("<H", boot, 14)[0]
    stride, _, root, info, backup = struct.unpack_from("<IIIHH", boot, 36)
    assert boot[13] == 1 and boot[16] == 2 and root == 2
    data_lba = fat + 2 * stride
    files = [
        ("hello", "c", "tests/hello.c"),
        ("greet", "h", "tests/greet.h"),
        ("child", "elf", "build/child.elf"),
        ("parent", "elf", "build/parent.elf"),
        ("key", "elf", "build/echo.elf"),
        ("libtest", "elf", "build/libc-test.elf"),
        ("proc", "elf", "build/proctest.elf"),
        ("init", "elf", "build/user/init.elf"),
        ("sh", "elf", "build/user/sh.elf"),
        ("cfe", "elf", "build/user/cfe.elf"),
        ("cc", "elf", "build/user/cc.elf"),
        ("ls", "elf", "build/user/ls.elf"),
        ("cat", "elf", "build/user/cat.elf"),
        ("echo", "elf", "build/user/echo.elf"),
        ("mkdir", "elf", "build/user/mkdir.elf"),
        ("rm", "elf", "build/user/rm.elf"),
        ("dmesg", "elf", "build/user/dmesg.elf"),
        *((name, "elf", f"build/user/{name}.elf") for name in ("ps", "top", "free", "uname")),
        *((name, "elf", f"build/user/{name}.elf") for name in ("cp", "mv", "touch", "grep")),
        ("sh_test", "sh", "tests/sh_test.sh"),
        ("sh_root", "sh", "tests/sh_root.sh"),
        ("sh_root2", "sh", "tests/sh_root2.sh"),
        ("sh_ls", "sh", "tests/sh_ls.sh"),
        ("sh_cat", "sh", "tests/sh_cat.sh"),
        ("sh_echo", "sh", "tests/sh_echo.sh"),
        ("sh_mkdir", "sh", "tests/sh_mkdir.sh"),
        ("sh_rm", "sh", "tests/sh_rm.sh"),
        ("sh_rmdir", "sh", "tests/sh_rmdir.sh"),
        ("note", "txt", "tests/note.txt"),
    ]
    if kind in ("system", "net"):
        files = [(Path(p).stem, "elf", p) for p in sys.argv[2:]]
    elif kind == "sources":
        files = [entry for entry in files if entry[1] in ("c", "h")]
        files.append(("libc", "c", "tests/libc.c"))
        files.append(("libans", "a", "build/libans.a"))
    entries_per_cluster = 512 // 32
    root_clusters = max(1, (len(files) + entries_per_cluster - 1) // entries_per_cluster)
    for cluster in range(2, 2 + root_clusters):
        entry = cluster + 1 if cluster + 1 < 2 + root_clusters else 0x0FFFFFFF
        for mirror in (fat, fat + stride):
            write(mirror, cluster * 4, struct.pack("<I", entry))
    first = 2 + root_clusters
    for index, (name, extension, source) in enumerate(files):
        assert 1 <= len(name) <= 8 and len(extension) <= 3, source
        image = Path(source).read_bytes()
        end = first + (len(image) + 511) // 512
        assert end - 2 < sectors - data_lba
        for cluster in range(first, end):
            entry = cluster + 1 if cluster + 1 < end else 0x0FFFFFFF
            for mirror in (fat, fat + stride):
                write(mirror, cluster * 4, struct.pack("<I", entry))
        write(data_lba + first - 2, 0, image)
        record = struct.pack("<11sB14xHI",
                             f"{name.upper():8}{extension.upper():3}".encode(),
                             32, first, len(image))
        dir_cluster = 2 + index // entries_per_cluster
        dir_offset = (index % entries_per_cluster) * 32
        write(data_lba + dir_cluster - 2, dir_offset, record)
        first = end
    for sector in (info, backup + info):
        write(sector, 488, struct.pack("<II", sectors - data_lba - (first - 2), first))
