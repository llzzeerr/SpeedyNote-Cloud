#!/usr/bin/env python3
"""Dependency-free dpkg-deb subset for SpeedyNote CI packaging.

On Intel macOS runners Homebrew no longer ships bottles for dpkg, so
`brew install dpkg` compiles ~40 formulae (llvm, rust, openssl@3, ...) from
source. This script implements just the dpkg-deb operations used by
ios/build-deb.sh, ios/serve-repo.sh and the iPadOS workflows using only the
Python standard library.

Supported:
  dpkg-deb --root-owner-group -Zxz -b <dir> <deb>
  dpkg-deb -x <deb> <dir>
  dpkg-deb -I <deb> [control-member]
  dpkg-deb -f <deb> [field ...]
  dpkg-deb --version
"""

import gzip
import io
import lzma
import os
import stat
import sys
import tarfile
import tempfile
from pathlib import Path

AR_MAGIC = b"!<arch>\n"
VERSION = "1.22.0-speedynote-shim"


def ar_header(name: str, size: int) -> bytes:
    member = name + "/"
    if len(member) > 16:
        raise ValueError("ar member name too long: " + name)
    return (
        f"{member:<16}"
        f"{'0':<12}"      # mtime
        f"{'0':<6}"       # uid
        f"{'0':<6}"       # gid
        f"{'100644':<8}"  # mode
        f"{size:<10}"     # size
        "`\n"
    ).encode("ascii")


def ar_append(out, name: str, data: bytes) -> None:
    out.write(ar_header(name, len(data)))
    out.write(data)
    if len(data) % 2:
        out.write(b"\n")


def ar_members(deb: Path):
    with deb.open("rb") as f:
        if f.read(len(AR_MAGIC)) != AR_MAGIC:
            raise ValueError("not an ar archive: " + str(deb))
        while True:
            header = f.read(60)
            if not header:
                return
            if len(header) != 60 or header[58:60] != b"`\n":
                raise ValueError("corrupt ar header in " + str(deb))
            name = header[:16].decode("ascii").rstrip()
            if name.endswith("/"):
                name = name[:-1]
            try:
                size = int(header[48:58].decode("ascii").strip())
            except ValueError as exc:
                raise ValueError("corrupt ar size in " + str(deb)) from exc
            data = f.read(size)
            if len(data) != size:
                raise ValueError("truncated ar member " + name)
            if size % 2:
                f.read(1)
            yield name, data


def add_tar_entry(tf: tarfile.TarFile, fs_path: Path, arcname: str) -> None:
    st = fs_path.lstat()
    info = tf.gettarinfo(str(fs_path), arcname=arcname)
    info.uid = 0
    info.gid = 0
    info.uname = "root"
    info.gname = "root"
    info.mtime = 0
    info.mode = stat.S_IMODE(st.st_mode)
    if stat.S_ISDIR(st.st_mode):
        info.mode |= 0o755
        tf.addfile(info)
    elif stat.S_ISREG(st.st_mode):
        info.size = st.st_size
        with fs_path.open("rb") as src:
            tf.addfile(info, src)
    elif stat.S_ISLNK(st.st_mode):
        tf.addfile(info)


def add_dir_entry(tf: tarfile.TarFile, arcname: str) -> None:
    info = tarfile.TarInfo(arcname)
    info.type = tarfile.DIRTYPE
    info.mode = 0o755
    info.uid = info.gid = 0
    info.uname = info.gname = "root"
    info.mtime = 0
    tf.addfile(info)


def build_tar(path: Path, entries, compression: str) -> None:
    with path.open("wb") as raw:
        if compression == "gz":
            stream = gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0)
        else:
            stream = lzma.LZMAFile(raw, mode="wb", format=lzma.FORMAT_XZ, preset=6)
        with stream:
            with tarfile.open(fileobj=stream, mode="w") as tf:
                add_dir_entry(tf, "./")
                for fs_path, arcname in entries:
                    add_tar_entry(tf, fs_path, arcname)


def cmd_build(staging: Path, output: Path) -> None:
    debian = staging / "DEBIAN"
    control = debian / "control"
    if not control.is_file():
        raise ValueError("missing " + str(control))

    control_files = sorted(
        (p for p in debian.iterdir() if p.is_file() or p.is_symlink()),
        key=lambda p: p.name,
    )
    payload_files = []
    for root, dirs, files in os.walk(staging, followlinks=False):
        root_path = Path(root)
        if root_path == staging:
            dirs[:] = [d for d in sorted(dirs) if d != "DEBIAN"]
        else:
            dirs[:] = sorted(dirs)
        rel_parent = root_path.relative_to(staging)
        if rel_parent != Path("."):
            payload_files.append((root_path, "./" + str(rel_parent)))
        for name in sorted(files):
            p = root_path / name
            payload_files.append((p, "./" + str(p.relative_to(staging))))
        for name in sorted(dirs):
            if (root_path / name).is_symlink():
                p = root_path / name
                payload_files.append((p, "./" + str(p.relative_to(staging))))

    with tempfile.TemporaryDirectory(prefix="dpkg-deb-shim-") as tmp:
        tmp_dir = Path(tmp)
        control_tar = tmp_dir / "control.tar.gz"
        data_tar = tmp_dir / "data.tar.xz"
        build_tar(
            control_tar,
            [(p, "./" + p.name) for p in control_files],
            "gz",
        )
        build_tar(data_tar, payload_files, "xz")
        output.parent.mkdir(parents=True, exist_ok=True)
        with output.open("wb") as out:
            out.write(AR_MAGIC)
            ar_append(out, "debian-binary", b"2.0\n")
            ar_append(out, "control.tar.gz", control_tar.read_bytes())
            ar_append(out, "data.tar.xz", data_tar.read_bytes())
        output.chmod(0o644)


def read_member(deb: Path, name: str):
    for member_name, data in ar_members(deb):
        if member_name == name:
            return data
    raise ValueError("missing ar member " + name + " in " + str(deb))


def open_tar_bytes(data: bytes):
    buf = io.BytesIO(data)
    if data[:6] == b"\x1f\x8b\x08":
        return tarfile.open(fileobj=gzip.GzipFile(fileobj=buf), mode="r")
    if data[:6] == b"\xfd7zXZ\x00":
        return tarfile.open(fileobj=buf, mode="r:xz")
    if data[:2] == b"BZ":
        return tarfile.open(fileobj=buf, mode="r:bz2")
    return tarfile.open(fileobj=buf, mode="r")


def safe_dest(base: Path, arcname: str) -> Path:
    parts = [p for p in arcname.replace("\\", "/").split("/") if p and p != "."]
    if any(p == ".." or p.startswith("/") for p in parts):
        raise ValueError("unsafe path in archive: " + arcname)
    return base.joinpath(*parts)


def cmd_extract(deb: Path, dest: Path) -> None:
    data = None
    for name in ("data.tar.xz", "data.tar.gz", "data.tar.bz2", "data.tar"):
        try:
            data = read_member(deb, name)
            break
        except ValueError:
            continue
    if data is None:
        raise ValueError("no data.tar.* member in " + str(deb))
    dest.mkdir(parents=True, exist_ok=True)
    with open_tar_bytes(data) as tf:
        members = tf.getmembers()
        # Directories first, then everything else in archive order.
        ordered = [m for m in members if m.isdir()] + [m for m in members if not m.isdir()]
        for m in ordered:
            target = safe_dest(dest, m.name)
            if m.isdir():
                target.mkdir(parents=True, exist_ok=True)
                target.chmod(m.mode & 0o7777)
            elif m.issym() or m.islnk():
                target.parent.mkdir(parents=True, exist_ok=True)
                if target.exists() or target.is_symlink():
                    target.unlink()
                os.symlink(m.linkname, target)
            elif m.isfile():
                target.parent.mkdir(parents=True, exist_ok=True)
                src = tf.extractfile(m)
                if src is None:
                    continue
                with target.open("wb") as out:
                    while True:
                        chunk = src.read(1024 * 1024)
                        if not chunk:
                            break
                        out.write(chunk)
                target.chmod(m.mode & 0o7777)


def read_control(deb: Path, member: str = "control") -> str:
    data = read_member(deb, "control.tar.gz")
    with open_tar_bytes(data) as tf:
        wanted = "./" + member.lstrip("/")
        for m in tf.getmembers():
            if m.name == wanted or m.name == member.lstrip("/"):
                f = tf.extractfile(m)
                return f.read().decode("utf-8") if f else ""
    raise ValueError("missing " + member + " in control.tar.gz")


def main(argv) -> int:
    args = list(argv)
    if not args or "--version" in args:
        print("Debian 'dpkg-deb' package manipulation utility " + VERSION)
        return 0

    if "-b" in args or "--build" in args:
        idx = args.index("-b") if "-b" in args else args.index("--build")
        positional = [a for i, a in enumerate(args) if i != idx and not a.startswith("-")]
        if len(positional) != 2:
            print("usage: dpkg-deb -Zxz -b <dir> <deb>", file=sys.stderr)
            return 2
        cmd_build(Path(positional[0]), Path(positional[1]))
        return 0

    if "-x" in args:
        idx = args.index("-x")
        positional = [a for i, a in enumerate(args) if i != idx and not a.startswith("-")]
        if len(positional) != 2:
            print("usage: dpkg-deb -x <deb> <dir>", file=sys.stderr)
            return 2
        cmd_extract(Path(positional[0]), Path(positional[1]))
        return 0

    if "-I" in args or "--info" in args:
        idx = args.index("-I") if "-I" in args else args.index("--info")
        positional = [a for i, a in enumerate(args) if i != idx and not a.startswith("-")]
        if not positional:
            print("usage: dpkg-deb -I <deb> [member]", file=sys.stderr)
            return 2
        member = positional[1] if len(positional) > 1 else "control"
        text = read_control(Path(positional[0]), member)
        print("new Debian package, version 2.0.")
        print(" " + member + ":")
        sys.stdout.write(text if text.endswith("\n") else text + "\n")
        return 0

    if "-f" in args or "--field" in args:
        idx = args.index("-f") if "-f" in args else args.index("--field")
        positional = [a for i, a in enumerate(args) if i != idx and not a.startswith("-")]
        if not positional:
            print("usage: dpkg-deb -f <deb> [field ...]", file=sys.stderr)
            return 2
        text = read_control(Path(positional[0]))
        fields = positional[1:]
        if not fields:
            sys.stdout.write(text)
            return 0
        parsed = {}
        for line in text.splitlines():
            if ":" in line and not line.startswith((" ", "\t")):
                key, val = line.split(":", 1)
                parsed[key.strip().lower()] = val.strip()
        for field in fields:
            if field.lower() in parsed:
                print(parsed[field.lower()])
        return 0

    print("unsupported dpkg-deb arguments: " + " ".join(args), file=sys.stderr)
    return 2


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except Exception as exc:  # noqa: BLE001 - surface a clear CI error
        print("dpkg-deb-shim error: " + str(exc), file=sys.stderr)
        sys.exit(1)
