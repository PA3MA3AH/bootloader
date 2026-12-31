"""Build a standalone ext2 system. Never overwrite the persistent users.img."""
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile

test = sys.argv[1] == "test"
if not test and sys.argv[1] != "new":
    raise SystemExit("expected new or test")
dest = Path("build/accounts-qemu.img" if test else "users.img")
with tempfile.TemporaryDirectory(dir="build") as tmp:
    root = Path(tmp) / "root"
    root.mkdir(mode=0o755)
    for name in ("etc", "home", "root"):
        (root / name).mkdir()
    (root / "etc/passwd").write_text("root:x:0:0::/root:/sh.elf\n")
    (root / "etc/group").write_text("root:x:0:\nusers:x:100:\n")
    (root / "etc/shadow").write_text("root:setup\n")
    for elf in sys.argv[2:]:
        shutil.copyfile(elf, root / Path(elf).name)
    commands = []
    for p in [root, *root.rglob("*")]:
        name = "/" if p == root else "/" + str(p.relative_to(root))
        mode = 0o755 if p.is_dir() or p.suffix == ".elf" else 0o644
        if name == "/root":
            mode = 0o700
        if name == "/etc/shadow":
            mode = 0o600
        p.chmod(mode)
        for field in ("uid","gid"):
            commands.append(f"set_inode_field {name} {field} 0\n")
        if name in ("/su.elf", "/passwd.elf"):
            commands.append(f"set_inode_field {name} mode 0104755\n")
    raw = Path(tmp) / "root.raw"
    with raw.open("wb") as stream:
        stream.truncate(64 << 20)
    subprocess.run(["mke2fs","-q","-F","-t","ext2","-b","4096","-L","CFOS_USERS",
                    "-E","root_owner=0:0","-d",root,raw],check=True)
    result = subprocess.run(["debugfs","-w","-f","-",raw],input="".join(commands),
                            text=True,capture_output=True,check=True)
    if any(not s.startswith("debugfs ") for s in result.stderr.splitlines()):
        raise SystemExit(result.stderr)
    subprocess.run(["e2fsck","-fn",raw],check=True)
    image = Path(tmp) / "system.img"
    mbr = bytearray(512)
    mbr[450] = 0x83
    struct.pack_into("<II",mbr,454,2048,raw.stat().st_size//512)
    mbr[510:] = b"\x55\xaa"
    with image.open("xb") as out, raw.open("rb") as src:
        out.write(mbr)
        out.seek(1 << 20)
        shutil.copyfileobj(src,out)
    image.chmod(0o600)
    if test:
        os.replace(image,dest)
    else:
        os.link(image,dest)
