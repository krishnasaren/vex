#!/usr/bin/env python3
"""Bundle non-glibc shared-library dependencies into a staged VEX release.

The release keeps the host glibc/ELF loader as an explicit platform baseline,
but carries LLVM and other non-glibc shared dependencies beside the VEX tools.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SYSTEM_ABI_LIBRARIES = {
    "libc.so.6",
    "libm.so.6",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
    "libresolv.so.2",
    "libutil.so.1",
    "libanl.so.1",
    "libnss_dns.so.2",
    "libnss_files.so.2",
}


def is_elf(path: Path) -> bool:
    try:
        with path.open("rb") as stream:
            return stream.read(4) == b"\x7fELF"
    except OSError:
        return False


def inside(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def is_system_abi(name: str) -> bool:
    return name in SYSTEM_ABI_LIBRARIES or name.startswith("ld-linux")


def dependencies(binary: Path, env: dict[str, str]) -> list[tuple[str, Path]]:
    result = subprocess.run(
        ["ldd", str(binary)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=env,
        check=False,
    )
    output = result.stdout or ""
    if "not a dynamic executable" in output or "statically linked" in output:
        return []
    if result.returncode != 0:
        raise RuntimeError(f"ldd failed for {binary}:\n{output}")

    found: list[tuple[str, Path]] = []
    for line in output.splitlines():
        if "=> not found" in line:
            raise RuntimeError(f"unresolved dependency for {binary}: {line.strip()}")
        match = re.match(r"\s*(\S+)\s+=>\s+(\S+)", line)
        if match:
            name, location = match.groups()
            if location.startswith("/"):
                found.append((name, Path(location)))
    return found


def collect_package_copyright(source: Path, license_dir: Path,
                               collected: set[str]) -> None:
    if shutil.which("dpkg-query") is None:
        return
    result = subprocess.run(
        ["dpkg-query", "-S", str(source)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    for line in (result.stdout or "").splitlines():
        owner = line.split(": ", 1)[0]
        package = owner.split(":", 1)[0]
        if not package or package in collected:
            continue
        copyright_file = Path("/usr/share/doc") / package / "copyright"
        if copyright_file.is_file():
            destination = license_dir / f"{package}.copyright"
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(copyright_file, destination)
            collected.add(package)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--stage", required=True, type=Path)
    args = parser.parse_args()

    stage = args.stage.resolve()
    lib_dir = stage / "lib"
    lib_dir.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    existing = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = str(lib_dir) + (":" + existing if existing else "")

    queue = [
        path for folder in (stage / "bin", lib_dir)
        if folder.is_dir() for path in folder.rglob("*")
        if path.is_file() and is_elf(path)
    ]
    processed: set[Path] = set()
    copied: set[str] = set()
    collected_licenses: set[str] = set()
    third_party_license_dir = stage / "licenses" / "third-party"

    while queue:
        binary = queue.pop()
        resolved_binary = binary.resolve()
        if resolved_binary in processed:
            continue
        processed.add(resolved_binary)

        for soname, source in dependencies(binary, env):
            if is_system_abi(soname):
                continue
            source = source.resolve()
            if inside(source, stage):
                continue
            collect_package_copyright(
                source, third_party_license_dir, collected_licenses)
            destination = lib_dir / soname
            if destination.is_symlink():
                try:
                    existing_target = destination.resolve(strict=True)
                except OSError:
                    existing_target = None
                if existing_target is None or not inside(existing_target, stage):
                    destination.unlink()

            if not destination.exists():
                shutil.copy2(source, destination)
                copied.add(soname)
            if is_elf(destination):
                queue.append(destination)

    # Normalize absolute/out-of-tree symlinks (some LLVM packages install
    # aliases pointing back into /usr/lib) into regular files in the bundle.
    for entry in list(lib_dir.iterdir()):
        if entry.is_symlink():
            try:
                target = entry.resolve(strict=True)
            except OSError as error:
                raise RuntimeError(f"broken library symlink in release: {entry}") from error
            if not inside(target, stage):
                entry.unlink()
                shutil.copy2(target, entry)

    if collected_licenses:
        notice = stage / "licenses" / "THIRD_PARTY_NOTICES.txt"
        notice.parent.mkdir(parents=True, exist_ok=True)
        notice.write_text(
            "Copyright notices for bundled shared-library dependencies are "
            "stored in licenses/third-party/.\n"
            "Package names below are Debian package identifiers; consult each "
            "copyright file for its applicable license terms.\n\n"
            + "\n".join(sorted(collected_licenses)) + "\n",
            encoding="utf-8",
        )

    patchelf = shutil.which("patchelf")
    if patchelf is None:
        raise RuntimeError("patchelf is required to make bundled shared libraries relocatable")
    for library in lib_dir.iterdir():
        if library.is_file() and not library.is_symlink() and is_elf(library):
            subprocess.run(
                [patchelf, "--set-rpath", "$ORIGIN", str(library)],
                check=True,
            )

    print(f"Bundled {len(copied)} non-glibc shared dependencies into {lib_dir}")
    for name in sorted(copied):
        print(f"  {name}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError) as error:
        print(f"bundle_runtime_deps: error: {error}", file=sys.stderr)
        raise SystemExit(1)
