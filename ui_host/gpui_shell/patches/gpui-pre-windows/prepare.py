# Purpose: Rebuild the patched Windows backend from the pinned Apache-2.0 archive.
# Entry: Invoked by build.rs using the project's offline Cargo cache.
# Scope: Only gpui-pre-windows 0.3.16, Zed 344bcda.
# Ownership: Cache is read-only. Generated sources belong to Cargo's OUT_DIR.
# Thread: Single Cargo build script, no network.
# Failure: Reject missing sources, checksum mismatches and stale hunks.
import sys

sys.dont_write_bytecode = True

import hashlib
import io
import os
from pathlib import Path
import re
import tarfile

PACKAGE = "gpui-pre-windows-0.3.16"
SHA256 = "04e1ede9f667cf0963cd268c308f547e66a23b66f756ef55bf638c097b516504"


def apply_patch(files, patch):
    # Only accept exact, in-order unified hunks against the pinned source.
    for section in patch.split("--- a/")[1:]:
        before, after, *lines = section.splitlines(keepends=True)
        name = before.strip()
        if after.strip() != "+++ b/" + name:
            raise ValueError(name)
        original = files[name].splitlines(keepends=True)
        output = []
        offset = 0
        for line in lines:
            if line.startswith("@@ "):
                start = int(re.match(r"@@ -(\d+)", line)[1]) - 1
                if start < offset:
                    raise ValueError("overlapping patch")
                output.extend(original[offset:start])
                offset = start
                continue
            if line[0] not in " +-":
                raise ValueError(line)
            if line[0] != "+":
                if original[offset] != line[1:]:
                    raise ValueError(f"{name}:{offset+1} stale patch")
                offset += 1
            if line[0] != "-":
                output.append(line[1:])
        files[name] = "".join(output + original[offset:])


def main():
    cargo_home = os.environ.get("CARGO_HOME", "").strip()
    if cargo_home:
        home = Path(cargo_home)
    else:
        home = Path(__file__).resolve().parents[4] / ".build" / "cargo"
    for archive in (home / "registry/cache").glob(f"*/{PACKAGE}.crate"):
        data = archive.read_bytes()
        if hashlib.sha256(data).hexdigest() == SHA256:
            print(f"cargo:rerun-if-changed={archive}")
            break
    else:
        raise RuntimeError(f"Offline build needs {PACKAGE}.crate (SHA-256 {SHA256}) in {home}/registry/cache")

    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as package:
        files = {
            member.name[len(PACKAGE)+1:]: package.extractfile(member).read().decode()
            for member in package if member.isfile() and member.name.startswith(f"{PACKAGE}/src/")
        }
    patch = Path("frames.patch").read_text(encoding="utf-8")
    if patch.count("--- a/") != 6:
        raise ValueError("Expected six upstream file changes")
    apply_patch(files, patch)
    out = Path(os.environ["OUT_DIR"])
    for name, content in files.items():
        target = out / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content.encode())


if __name__ == "__main__":
    main()

