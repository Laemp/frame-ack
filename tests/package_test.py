"""Run an isolated copy of the ready-to-use tarball without the source tree."""
from pathlib import Path
import subprocess
import tarfile
import tempfile

package = Path("dist/frame-ack-runtime.tar.gz").resolve()
prefix = "frame-ack-runtime"
expected = {
    "README.md", "lab", "bin/SHA256SUMS", "bin/archlab-x86_64",
    "libexec/collect.sh", "libexec/pick-cpu.sh", "libexec/local.sh",
    "notices/NOTES.txt", "notices/GPL-3", "notices/LGPL-2.1",
    "notices/gcc-copyright", "notices/glibc-copyright",
}
with tempfile.TemporaryDirectory(prefix="FrameACK test ") as td:
    with tarfile.open(package, "r:gz") as archive:
        names = archive.getnames()
        assert len(names) == len(expected)
        assert set(names) == {f"{prefix}/{name}" for name in expected}, names
        assert all(item.isfile() for item in archive)
    subprocess.run(["tar", "-xzf", str(package)], cwd=td, check=True)
    kit = Path(td) / prefix

    def run(*args, status=0):
        proc = subprocess.run(
            ["bash", str(kit / "lab"), *args], cwd=td, text=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30,
        )
        assert proc.returncode == status, proc.stdout
        return proc.stdout

    assert "SELFTEST OK" in run("test")
    # Reproduce a checkout where every regular file has mode 0644.
    for file in kit.rglob("*"):
        if file.is_file():
            file.chmod(0o644)
    assert "SELFTEST OK" in run("test")
    assert (kit / "bin/archlab-x86_64").stat().st_mode & 0o111 == 0
    assert (kit / "build/bundled").stat().st_mode & 0o777 == 0o700
    assert "REPORT READY" in run("save", "1")
    assert not (Path(td) / "results").exists()
    with tarfile.open(kit / "PC1.tar.gz") as report:
        assert "PC1/host.txt" in report.getnames()
        assert any(p.endswith("/pc1.log") for p in report.getnames())
    for option in ("hist", "verify", "build"):
        assert "full project root" in run(option, status=1)
    (kit / "bin/archlab-x86_64").write_bytes(b"damaged")
    assert "Checksum mismatch" in run("test", status=1)
print("PASS: isolated runtime, local test, archive, optional tools and checksum guard")
