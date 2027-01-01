"""Compile using only the exported SDK and Clang's freestanding headers."""
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

with tempfile.TemporaryDirectory(dir="build") as tmp:
    root = Path(tmp)
    with tarfile.open(sys.argv[1]) as archive:
        for item in archive:
            path = Path(item.name)
            if not item.isfile() or path.is_absolute() or ".." in path.parts:
                raise ValueError(item.name)
            target = root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(archive.extractfile(item).read())
    (root / "app.c").write_text("""
#include <cfos.h>
#include <dlfcn.h>
#include <threads.h>
#include <sys/socket.h>
#include <stdio.h>
#include <math.h>
int main(void) {
    printf("ABI %d, tid %d, sqrt(4) = %d\\n",CFOS_ABI_VERSION,cf_thread_id(),(int)sqrt(4));
    return CFOS_ABI_VERSION != 1;
}
""")
    subprocess.run(["clang", "-target", "x86_64-unknown-none-elf", "-ffreestanding",
                    "-fno-stack-protector", "-fno-pic", "-mno-red-zone", "-mcmodel=large",
                    "-Wall", "-Wextra", "-Werror", "-Iinclude", "-c", "app.c"],cwd=root,check=True)
    subprocess.run(["ld.lld", "-static", "-nostdlib", "-z", "max-page-size=0x1000",
                    "-T", "lib/user.ld", "-o", "app.elf", "lib/crt0.o", "app.o",
                    "lib/libc.a", "lib/libm.a"],cwd=root,check=True)
    print("PASS: standalone SDK archive, Clang and LLD link with libc and libm")
