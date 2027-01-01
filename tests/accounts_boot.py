"""Boot the same disposable system twice and inspect it offline after each boot."""
from pathlib import Path
import subprocess
import sys

for boot in range(2):
    result = subprocess.run(sys.argv[1:])
    if result.returncode != 33:
        raise SystemExit(result.returncode or 1)
    raw = Path("build/accounts-check.raw")
    raw.write_bytes(Path("build/accounts-qemu.img").read_bytes()[1 << 20:])
    subprocess.run(["e2fsck","-fn",raw],check=True)
    assert subprocess.check_output(["debugfs","-R","cat /home/bob/record",raw]) == b"1001\n" * (boot + 1)
    if boot:
        assert subprocess.check_output(["debugfs","-R","cat /home/bob/rebuilt",raw]) == b"1001\n"
    shadow = subprocess.check_output(["debugfs","-R","cat /etc/shadow",raw])
    if (b"disposable" in shadow or b"bob-test" in shadow or b"alice-test" in shadow or
            b"alice:!\n" not in shadow or shadow.count(b"argon2id-") != 2):
        raise SystemExit("unexpected shadow contents")
sys.exit(33)
