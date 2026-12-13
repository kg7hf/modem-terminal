# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify and extract the independent replay ZIP into a new local directory.

No network, source checkout or administrator privilege is needed. The archive
is a separately supplied release input; this tool never creates test audio.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import stat
import zipfile


def install(archive, output, manifest):
    archive, output = Path(archive), Path(output)
    if output.exists():
        raise ValueError("Use a new output directory; existing files are never replaced")
    if archive.stat().st_size != manifest["archive_size"]:
        raise ValueError("Independent fixture archive size mismatch")
    with archive.open("rb") as stream:
        data = stream.read(manifest["archive_size"] + 1)
    if hashlib.sha256(data).hexdigest() != manifest["archive_sha256"]:
        raise ValueError("Independent fixture archive SHA-256 mismatch")
    # Check every member and byte before creating the destination. Do not use
    # extractall: only the exact reviewed regular files may be written.
    checked = {}
    with zipfile.ZipFile(io.BytesIO(data)) as source:
        names = source.namelist()
        if len(names) != len(set(names)) or set(names) != set(manifest["members"]):
            raise ValueError("Independent fixture archive member mismatch")
        for info in source.infolist():
            name = PurePosixPath(info.filename)
            mode = info.external_attr >> 16
            if name.is_absolute() or ".." in name.parts or "\\" in info.filename or ":" in info.filename or (mode and stat.S_IFMT(mode) not in (0, stat.S_IFREG)):
                raise ValueError("Unsafe fixture member")
            expected = manifest["members"][info.filename]
            if info.file_size != expected["size"]:
                raise ValueError("Independent fixture member size mismatch")
            content = source.read(info)
            if hashlib.sha256(content).hexdigest() != expected["sha256"]:
                raise ValueError("Independent fixture member SHA-256 mismatch")
            checked[name] = content
    output.mkdir(parents=True, exist_ok=False)
    for name, content in checked.items():
        target = output.joinpath(*name.parts)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content)
    return output / manifest["package"] / "ion2g-call.wav"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True, help="New fixture install directory")
    args = parser.parse_args()
    manifest = json.loads(Path(__file__).with_name("replay-fixture.json").read_text(encoding="utf-8"))
    try:
        print(install(args.archive, args.out, manifest))
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        parser.exit(1, f"Fixture installation failed: {error}\n")


if __name__ == "__main__":
    main()
