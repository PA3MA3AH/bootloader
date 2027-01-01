"""Install or update a CFOS image offline. Only publish new regular files."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import tempfile

START = 1 << 20
SIZE = 64 << 20
ESP = START + SIZE
TOTAL = ESP + SIZE
MAGIC = b"CFOS-IMG-1\0"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def mbr():
    sector = bytearray(512)
    for i, (kind, offset) in enumerate(((0x0c, START), (0xef, ESP))):
        struct.pack_into("<B3sB3sII", sector, 446+i*16, 0, b"\xfe\xff\xff", kind,
                         b"\xfe\xff\xff", offset//512, SIZE//512)
    sector[510:] = b"\x55\xaa"
    return sector


def regular(path):
    require(stat.S_ISREG(path.lstat().st_mode), f"expected regular file: {path}")
    return path


def partition(image, offset):
    with regular(image).open("rb") as f:
        require(os.fstat(f.fileno()).st_size == TOTAL and f.read(512) == mbr(),
                "unknown disk layout")
        require(f.read(len(MAGIC)) == MAGIC, "not a CFOS installation")
        expected = f.read(32)
        f.seek(ESP)
        boot = f.read(SIZE)
        require(len(boot) == SIZE and hashlib.sha256(boot).digest() == expected,
                "boot partition changed or damaged")
        if offset == ESP:
            return boot
        f.seek(START)
        data = f.read(SIZE)
        require(len(data) == SIZE, "short data partition")
        return data


def format_fat(path, start):
    with path.open("xb") as f:
        f.truncate(SIZE)
    subprocess.run(["mkfs.fat", "--invariant", "-F", "32", "-s", "1",
                    "-h", str(start//512), path], check=True)


def record(name, cluster, size=0, directory=True):
    require(len(name) == 11, "expected FAT short name")
    return struct.pack("<11sB8xH4xHI", name, 16 if directory else 32,
                       cluster >> 16, cluster & 65535, size)


def coreforge_name():
    short = b"COREFO~1   "
    checksum = 0
    for c in short:
        checksum = ((checksum >> 1) + ((checksum & 1) << 7) + c) & 255
    name = "COREFORGE\0\uffff\uffff\uffff".encode("utf-16le")
    return struct.pack("<B10sBBB12sH4s", 0x41, name[:10], 15, 0, checksum,
                       name[10:22], 0, name[22:]) + record(short, 5)


def populate(path, loader, kernel):
    """Fixed directory tree, one cluster per directory, mirrored FATs."""
    efi = regular(loader).read_bytes()
    elf = regular(kernel).read_bytes()
    require(efi.startswith(b"MZ") and elf.startswith(b"\x7fELF\x02\x01"), "bad boot files")
    with path.open("r+b") as f:
        boot = f.read(512)
        fat = struct.unpack_from("<H", boot, 14)[0]
        stride, _, root, info, backup = struct.unpack_from("<IIIHH", boot, 36)
        require(boot[13] == 1 and boot[16] == 2 and root == 2, "unexpected FAT geometry")
        data = fat+2*stride
        entries = bytearray(stride*512)
        f.seek(fat*512)
        entries[:8] = f.read(8)

        def put(cluster, blob):
            count = (len(blob)+511)//512
            end = cluster+count
            require(end-2 < SIZE//512-data, "boot files exceed ESP")
            for i in range(cluster,end):
                struct.pack_into("<I",entries,i*4,i+1 if i+1 < end else 0x0fffffff)
            f.seek((data+cluster-2)*512)
            f.write(blob)
            return end

        def directory(cluster, parent, items):
            put(cluster, record(b".          ",cluster)+record(b"..         ",parent)+items)

        first = put(7,efi)
        end = put(first,elf)
        put(2,record(b"EFI        ",3))
        directory(3,0,record(b"BOOT       ",4)+coreforge_name())
        directory(4,3,record(b"BOOTX64 EFI",7,len(efi),False))
        directory(5,3,record(b"KERNELS    ",6))
        directory(6,5,record(b"KERNEL  ELF",first,len(elf),False))
        for sector in (fat,fat+stride):
            f.seek(sector*512)
            f.write(entries)
        for sector in (info,backup+info):
            f.seek(sector*512+488)
            f.write(struct.pack("<II",SIZE//512-data-(end-2),end))


def build(output, current=None, previous=None, release=None, rotate=False):
    require(output.suffix == ".img" and not os.path.lexists(output), "expected a NEW .img path")
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        root = Path(tmp)
        data, boot = root/"data.fat", root/"boot.fat"
        if current:
            data.write_bytes(partition(current, START))
        else:
            format_fat(data, START)
        if previous:
            boot.write_bytes(partition(previous, ESP))
        else:
            format_fat(boot, ESP)
            if release:
                loader = release/"BOOTX64.EFI"
                kernel = release/("kernel-180.elf" if rotate else "KERNEL.ELF")
                sums = regular(release/"SHA256SUMS").read_text().splitlines()
                for p in (loader,kernel):
                    digest = hashlib.sha256(regular(p).read_bytes()).hexdigest()
                    require(f"{digest}  {p.name}" in sums, f"checksum mismatch for {p}")
            else:
                require(not rotate, "--rotate requires --release")
                loader = Path("image/EFI/BOOT/BOOTX64.EFI")
                kernel = Path("image/EFI/COREFORGE/KERNELS/KERNEL.ELF")
            populate(boot,loader,kernel)
        for path in (data,boot):
            subprocess.run(["fsck.fat","-n",path],check=True)
        dest = root/"installed.img"
        with dest.open("xb") as f:
            f.write(mbr())
            f.write(MAGIC + hashlib.sha256(boot.read_bytes()).digest())
            f.seek(START)
            for part in (data,boot):
                with part.open("rb") as src:
                    shutil.copyfileobj(src,f)
            f.flush()
            os.fsync(f.fileno())
        require(partition(dest,START) == data.read_bytes(), "data copy failed")
        os.link(dest,output)  # Atomic, fails if another writer already published this name.
        fd = os.open(output.parent,os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("install","update","rollback","verify"))
    parser.add_argument("image",type=Path)
    parser.add_argument("--from-image",type=Path)
    parser.add_argument("--previous",type=Path)
    parser.add_argument("--release",type=Path)
    parser.add_argument("--rotate",action="store_true")
    args = parser.parse_args()
    try:
        require(bool(args.from_image) == (args.action in ("update","rollback")),
                "only update and rollback require --from-image")
        require(bool(args.previous) == (args.action == "rollback"),"rollback requires --previous")
        require(args.action in ("install","update") or not (args.release or args.rotate),
                "release options only apply to install and update")
        if args.action == "verify":
            partition(args.image,ESP)
        else:
            build(args.image,args.from_image,args.previous,args.release,args.rotate)
        print(f"{args.action}: {args.image} OK")
    except (OSError,ValueError,subprocess.CalledProcessError) as exc:
        parser.exit(1,f"cfos-image: {exc}\n")
