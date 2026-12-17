#!/usr/bin/env python3
"""Patch Alice: Madness Returns (PC) to fix the checkpoint freeze on PS4.

Drag the game's AliceMadnessReturns.exe onto this script (or pass its path
as an argument): it replaces the two bytes of the D3D9 occlusion-query
polling loop in FUN_00c79030 (VA 0xc790d5) so the engine stops waiting
0.5 s for a query result that this runtime never delivers.

  original bytes : 74 c0   (je back into the GetData polling loop)
  patched bytes  : 90 90   (NOP NOP: fall through, report "not ready")

A backup copy is written next to the EXE as
<AliceMadnessReturns.exe>.freeze-backup before anything is changed.
Safe to run twice: an already-patched EXE is detected and left alone.
"""
import hashlib
import os
import shutil
import struct
import sys

PATCH_VA = 0xC790D5
ORIG = bytes.fromhex("74c0")
PATCHED = bytes.fromhex("9090")

# Known-good SHA-256 of the patched EXE (reh3 base + this freeze patch).
EXPECTED_PATCHED_SHA256 = (
    "d77771c9a235772b38f11a84488b7885fdaeb60b7ef07b9d6156aaae77b9c195"
)
# Pristine PC EXE (no reh3 hash-table rebuild, no freeze patch).
PRISTINE_SHA256 = "45431c081a0dc6d21514a1c927cb5fb96bc25fb51d3b907edcf7ef4f92f3435b"


def die(msg):
    print(f"ERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def va_to_offset(data, va):
    """Map a VA to a file offset using the PE section table."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        die("not a PE executable (bad MZ header)")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        die("not a PE executable (bad PE signature)")
    coff = pe_off + 4
    nsec = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt_off = coff + 20
    sect_off = opt_off + opt_size
    # ImageBase: PE32 (0x10b) stores it as u32 at opt+28; PE32+ (0x20b) as u64 at opt+24.
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x20B:
        image_base = struct.unpack_from("<Q", data, opt_off + 24)[0]
    elif magic == 0x10B:
        image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
    else:
        die(f"unknown optional-header magic {magic:#x}")
    if va >= image_base:
        va = va - image_base  # caller passes an absolute VA (base + RVA)
    for i in range(nsec):
        s = sect_off + i * 40
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, s + 8)
        if vaddr <= va < vaddr + max(vsize, raw_size):
            return raw_ptr + (va - vaddr)
    die(f"VA {va:#x} (image base {image_base:#x}) is not inside any section")
    return -1


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        die("usage: patch-alice-freeze.py <path-to-AliceMadnessReturns.exe>")
    path = argv[1]
    if not os.path.isfile(path):
        die(f"file not found: {path}")

    with open(path, "rb") as f:
        data = bytearray(f.read())

    off = va_to_offset(data, PATCH_VA)
    current = bytes(data[off:off + 2])
    print(f"target : {path}")
    print(f"VA {PATCH_VA:#x} -> file offset {off:#x}, bytes now: {current.hex()}")

    if current == PATCHED:
        print("already patched — nothing to do.")
        h = sha256(data)
        if h == EXPECTED_PATCHED_SHA256:
            print(f"sha256 matches the known patched build ({h[:16]}...)")
        else:
            print(f"sha256: {h} (differs from the reference patched build;")
            print("        this EXE may carry other mods — the freeze bytes")
            print("        are already patched either way)")
        return 0
    if current != ORIG:
        die(f"unexpected bytes {current.hex()} at {PATCH_VA:#x} "
            f"(expected {ORIG.hex()} or {PATCHED.hex()}). "
            "This EXE does not match the supported build; refusing to patch.")

    backup = path + ".freeze-backup"
    if os.path.exists(backup):
        print(f"backup already exists, keeping it: {backup}")
    else:
        shutil.copy2(path, backup)
        print(f"backup written: {backup}")

    data[off:off + 2] = PATCHED
    with open(path, "wb") as f:
        f.write(data)

    h = sha256(data)
    print(f"patched: {ORIG.hex()} -> {PATCHED.hex()}")
    print(f"sha256 after patch: {h}")
    if h == EXPECTED_PATCHED_SHA256:
        print("matches the known-good patched build hash.")
    elif h == PRISTINE_SHA256:
        print("ERROR: still pristine?? (impossible — check the file)")
        return 1
    else:
        print("note: hash differs from the reference patched build because")
        print("this EXE started from a different base (e.g. pristine PC copy")
        print("without the reh3 hash-table rebuild). The freeze patch itself")
        print("is applied; that is the part the PS4 launcher needs.")
    print("Done. Copy this EXE into <game>/Binaries/Win32/ and keep the")
    print(".freeze-backup next to it as your rollback.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
