# Purpose: Audit the x64 portable tree before packaging.
# Entry: py -3 -B scripts/gates/verify_pe_imports.py RELEASE_DIRECTORY
# Scope: PE32+ normal and delay imports, embedded executable resources.
# Thread: Single process, sequential read-only inspection.
# Ownership: No image execution, DLL resolution or output files.
# License: GPL-3.0
"""Check a staging directory. Dynamic LoadLibrary calls require separate runtime tests."""

import sys

sys.dont_write_bytecode = True

import argparse
import mmap
from pathlib import Path
import stat
import struct
import xml.etree.ElementTree as ET


# Reviewed Windows inbox names for the product. Never infer membership from
# System32, PATH, installed redistributables, or a broad api-ms-* prefix.
WINDOWS = set("""
advapi32 bcrypt bcryptprimitives combase comctl32 comdlg32 crypt32 d2d1 d3d11
dcomp dbghelp dwmapi dwrite dxgi dxva2 gdi32 gdiplus icuuc imm32 iphlpapi
kernel32 ncrypt ntdll ole32 oleaut32 psapi rpcrt4 secur32 shell32 shlwapi
sspicli uiautomationcore user32 userenv version windowscodecs winhttp winmm
winsqlite3 ws2_32 wtsapi32 xmllite
""".split())
CORE = """
com-l1-1-0 console-l1-1-0 console-l2-1-0 datetime-l1-1-0 debug-l1-1-0
errorhandling-l1-1-0 fibers-l1-1-0 fibers-l1-1-1 file-l1-1-0 file-l1-2-0 file-l1-2-2
file-l2-1-0 file-l2-1-2 handle-l1-1-0 heap-l1-1-0 heap-l2-1-0
heap-obsolete-l1-1-0 interlocked-l1-1-0 io-l1-1-0 job-l2-1-0
kernel32-legacy-l1-1-0 kernel32-legacy-l1-1-1 kernel32-legacy-l1-1-5 largeinteger-l1-1-0
libraryloader-l1-2-0 libraryloader-l1-2-1 localization-l1-2-0 localization-l1-2-2
localization-obsolete-l1-2-0 memory-l1-1-0 namedpipe-l1-1-0
processenvironment-l1-1-0 processthreads-l1-1-0 processthreads-l1-1-1
processtopology-l1-1-0 processtopology-obsolete-l1-1-0 profile-l1-1-0
psapi-l1-1-0 registry-l1-1-0 string-l1-1-0 string-l2-1-0 string-obsolete-l1-1-0
synch-ansi-l1-1-0 synch-l1-1-0 synch-l1-2-0 synch-l1-2-1 sysinfo-l1-1-0
sysinfo-l1-2-0 systemtopology-l1-1-0 threadpool-l1-2-0 timezone-l1-1-0
toolhelp-l1-1-0 util-l1-1-0 winrt-l1-1-0 winrt-error-l1-1-0 winrt-error-l1-1-1
""".split()
WINDOWS.update("api-ms-win-core-" + name for name in CORE)
# WindowsApp imports SetThreadExecutionState through kernel32-legacy-l1-1-5
# and CreateRandomAccessStreamOverStream through the SHCore stream contract.
WINDOWS.update({"api-ms-win-shcore-stream-winrt-l1-1-0",
                "api-ms-win-ntuser-sysparams-l1-1-0", "api-ms-win-security-base-l1-1-0",
                "api-ms-win-shcore-obsolete-l1-1-0", "api-ms-win-shcore-scaling-l1-1-1"})
ALLOWED = {name + ".dll" for name in WINDOWS}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


class Image:
    """Read only file-backed RVAs. Reject malformed tables instead of skipping them."""

    def __init__(self, data):
        self.data = data
        require(data[:2] == b"MZ", "missing DOS signature")
        pe, = struct.unpack_from("<I", data, 60)
        sig, arch, count, opt_size, flags = struct.unpack_from("<4sHH12xHH", data, pe)
        require(sig == b"PE\0\0" and arch == 0x8664 and flags & 2, "expected x64 PE")
        self.dll = bool(flags & 0x2000)
        opt = pe + 24
        magic, directories = struct.unpack_from("<H106xI", data, opt)
        require(magic == 0x20B and 14 <= directories <= (opt_size - 112) // 8,
                "invalid PE32+ data directories")
        self.subsystem, = struct.unpack_from("<H", data, opt + 68)
        self.directories = opt + 112
        require(0 < count <= 96, "invalid section count")
        self.sections = []
        for i in range(count):
            va, size, raw = struct.unpack_from("<III", data, opt + opt_size + 40*i + 12)
            require(raw + size <= len(data), "truncated section")
            self.sections.append((va, size, raw))

    def offset(self, rva, length):
        for va, size, raw in self.sections:
            if va <= rva and rva + length <= va + size:
                return raw + rva - va
        raise ValueError(f"unmapped RVA {rva:#x} ({length} bytes)")

    def directory(self, index):
        rva, size = struct.unpack_from("<II", self.data, self.directories + index*8)
        if not rva and not size:
            return 0, 0
        require(rva and size, f"incomplete data directory {index}")
        return self.offset(rva, size), size

    def imports(self, delay):
        start, size = self.directory(13 if delay else 1)
        if not size:
            return
        descriptor = struct.Struct("<8I" if delay else "<5I")
        for pos in range(start, start + size - descriptor.size + 1, descriptor.size):
            fields = descriptor.unpack_from(self.data, pos)
            if not any(fields):
                return
            if delay:
                require(fields[0] == 1, "invalid x64 delay import attributes")
            name = fields[1 if delay else 3]
            offset = self.offset(name, 1)
            end = self.data.find(b"\0", offset, offset + 260)
            require(end > offset, "missing or unterminated import name")
            self.offset(name, end + 1 - offset)
            yield self.data[offset:end].decode("ascii").lower()
        raise ValueError("unterminated import table")

    def resources(self):
        base, size = self.directory(2)
        require(size, "missing PE resources")
        result = {}

        def read(fmt, rel):
            require(rel + struct.calcsize(fmt) <= size, "truncated resource directory")
            return struct.unpack_from(fmt, self.data, base + rel)

        def visit(rel, path):
            named, ids = read("<12xHH", rel)
            for i in range(named + ids):
                key, child = read("<II", rel + 16 + i*8)
                if not path and key not in (3, 14, 16, 24):
                    continue
                keys = (*path, key)
                require(bool(child & 0x80000000) == (len(keys) < 3), "invalid resource depth")
                if len(keys) < 3:
                    visit(child & 0x7fffffff, keys)
                else:
                    rva, n = read("<II8x", child)
                    require(keys not in result and 0 < n <= 4*1024*1024, "invalid resource")
                    pos = self.offset(rva, n)
                    result[keys] = self.data[pos:pos+n]

        visit(0, ())
        return result


def brand_frames():
    ico = (Path(__file__).resolve().parents[2] / "assets/brand/coop.ico").read_bytes()
    reserved, kind, count = struct.unpack_from("<HHH", ico)
    require((reserved, kind) == (0, 1), "invalid brand icon")
    frames = {}
    for i in range(count):
        width, height, length, pos = struct.unpack_from("<BB6xII", ico, 6 + i*16)
        require(width == height and length and pos + length <= len(ico), "invalid brand frame")
        frames[width or 256] = ico[pos:pos+length]
    require(count == len(frames) and frames.keys() == {16, 20, 24, 32, 40, 48, 64, 128, 256},
            "expected all nine distinct brand icon sizes")
    return frames


def check_icon(resources, lang, group, frames):
    reserved, kind, count = struct.unpack_from("<HHH", group)
    require((reserved, kind) == (0, 1) and len(group) == 6 + count*14, "invalid icon group")
    widths = set()
    for i in range(count):
        w, h, length, ident = struct.unpack_from("<BB6xIH", group, 6 + i*14)
        image = resources.get((3, ident, lang))
        width = w or 256
        require(w == h and image and len(image) == length and image == frames.get(width),
                f"missing or incorrect {width}px RT_ICON #{ident}")
        widths.add(width)
    require(count == len(frames) and widths == frames.keys(), "incomplete or duplicate product icon frames")


def check_version(blob):
    length, value_len, kind = struct.unpack_from("<HHH", blob)
    require(length == len(blob) and value_len == 52 and kind == 0 and
            blob[6:38] == "VS_VERSION_INFO\0".encode("utf-16le"), "invalid VERSIONINFO")
    fixed = struct.unpack_from("<13I", blob, 40)
    require(fixed[:2] == (0xFEEF04BD, 0x10000) and any(fixed[2:4]) and any(fixed[4:6])
            and fixed[9] == 1, "invalid application file/product version")


NS = {"v3": "urn:schemas-microsoft-com:asm.v3",
      "dpi": "http://schemas.microsoft.com/SMI/2016/WindowsSettings",
      "cp": "http://schemas.microsoft.com/SMI/2019/WindowsSettings"}


def check_manifest(blob):
    root = ET.fromstring(blob)
    require(root.tag == "{urn:schemas-microsoft-com:asm.v1}assembly", "invalid manifest root")
    levels = root.findall("v3:trustInfo/v3:security/v3:requestedPrivileges/v3:requestedExecutionLevel", NS)
    require(len(levels) == 1 and levels[0].get("level") == "asInvoker"
            and levels[0].get("uiAccess", "false") == "false", "expected asInvoker, uiAccess=false")
    for key, expected in (("dpi:dpiAwareness", "PerMonitorV2"), ("cp:activeCodePage", "UTF-8")):
        nodes = root.findall("v3:application/v3:windowsSettings/" + key, NS)
        require(len(nodes) == 1 and (nodes[0].text or "").strip() == expected, f"expected {expected}")


def check_resources(resources, frames):
    require(any(typ == 14 and ident == 101 for typ, ident, _ in resources), "missing RT_GROUP_ICON #101")
    for kind, name in ((14, "RT_GROUP_ICON"), (16, "VERSIONINFO"), (24, "RT_MANIFEST #1")):
        entries = [(lang, blob) for (typ, ident, lang), blob in resources.items()
                   if typ == kind and (kind == 14 or ident == 1)]
        require(entries, f"missing {name}")
        for lang, blob in entries:
            if kind == 14:
                check_icon(resources, lang, blob, frames)
            elif kind == 16:
                check_version(blob)
            else:
                check_manifest(blob)


def candidates(path):
    info = path.lstat()
    reparse = getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
    require(not path.is_symlink() and not reparse, f"link or reparse point: {path}")
    if stat.S_ISDIR(info.st_mode):
        for child in sorted(path.iterdir()):
            yield from candidates(child)
    else:
        require(stat.S_ISREG(info.st_mode), f"unsupported file: {path}")
        with path.open("rb") as stream:
            if stream.read(2) == b"MZ" or path.suffix.lower() in (".exe", ".dll", ".ocx", ".pyd", ".sys"):
                yield path


def audit(root):
    require(root.is_dir(), f"not a release directory: {root}")
    frames = brand_frames()
    total = failures = 0
    for path in candidates(root):
        total += 1
        issues = []
        try:
            with path.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
                image = Image(data)
                # Background KeyGuard must not allocate a console host in isolated jobs.
                if path.name.lower() == "cooptools_keyguard.exe" and image.subsystem != 2:
                    issues.append(f"KeyGuard requires Windows GUI subsystem (2), got {image.subsystem}")
                counts = []
                for delay in (False, True):
                    names = list(image.imports(delay))
                    counts.append(len(names))
                    for name in sorted(set(names) - ALLOWED):
                        issues.append(f"{'delay' if delay else 'normal'} import {name!r} not allowed")
                if image.dll or path.suffix.lower() != ".exe":
                    issues.append("static release forbids bundled DLLs and disguised images")
                else:
                    require(counts[0], "missing normal imports")
                    check_resources(image.resources(), frames)
        except (ValueError, OSError, struct.error, ET.ParseError, LookupError) as exc:
            issues.append(str(exc))
        label = path.relative_to(root)
        if issues:
            failures += 1
            print(f"FAIL {label}: " + "; ".join(issues), file=sys.stderr)
        else:
            print(f"PASS {label}: normal={counts[0]} delay={counts[1]} icon/version/manifest OK")
    require(total, "no PE images in release directory")
    print(f"PE images checked={total} failed={failures}")
    return int(bool(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release_directory", type=Path)
    args = parser.parse_args()
    try:
        sys.exit(audit(args.release_directory))
    except (OSError, ValueError, struct.error) as error:
        sys.exit(f"FAIL: {error}")
