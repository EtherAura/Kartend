#!/usr/bin/env python3
"""Print the Qt version a staged Windows Qt6Core.dll carries, and fail below the floor.

    python packaging/windows/check-bundled-qt.py STAGED_QT6CORE_DLL

The floor is there for CVE-2026-16762, a crafted XML document that reportedly
makes QXmlStreamReader use far too much processor time. QXmlStreamReader lives
in QtCore, and Windows users only get the Qt that is staged next to
kartend.exe. FLOORS holds the versions REPORTED to fix it; the advisory itself
has not been confirmed.

The version is read from the DLL's own bytes: the file version in the
VS_FIXEDFILEINFO structure of its version resource, which is what Windows shows
as the file's version. The file name says nothing about which Qt was staged, so
it is not used. The DLL is only read, never loaded or run.

The observed version is always printed, also when it is too old. Exit status:

  0  the version meets the floor;
  1  the version is older than the floor;
  2  the file cannot be read, is not a Windows DLL, or does not carry exactly
     one file version.

Versions are compared number by number (6.8.10 is newer than 6.8.9). The
version resource has no field for a suffix such as "beta1", so a pre-release
counts as the release it leads to.

Standard library only.
"""
import argparse
import struct
import sys

# The Qt versions reported to fix CVE-2026-16762 (not confirmed), oldest first.
# Each one is the floor for its own major.minor series. The last one is also the
# floor for everything after it. A version in any other series is too old.
FLOORS = ((6, 8, 9), (6, 11, 2), (6, 12, 0))

DLL_MAGIC = b"MZ"

# VS_FIXEDFILEINFO: thirteen little-endian 32-bit fields. The first two are
# constant (dwSignature, dwStrucVersion) and the next two hold the file version
# as four 16-bit numbers: dwFileVersionMS = major << 16 | minor, then
# dwFileVersionLS = patch << 16 | build.
FIXED_FILE_INFO = struct.Struct("<13I")
FIXED_FILE_INFO_START = struct.pack("<2I", 0xFEEF04BD, 0x00010000)


def find_versions(data):
    """Return the distinct (major, minor, patch) file versions found in data.

    A structure cut off by the end of the file is not evidence of a version.
    """
    found = set()
    offset = data.find(FIXED_FILE_INFO_START)
    while offset != -1 and offset + FIXED_FILE_INFO.size <= len(data):
        _, _, high, low, *_ = FIXED_FILE_INFO.unpack_from(data, offset)
        found.add((high >> 16, high & 0xFFFF, low >> 16))
        offset = data.find(FIXED_FILE_INFO_START, offset + 1)
    return sorted(found)


def format_version(version):
    return ".".join(str(n) for n in version)


def meets_floor(version):
    if version >= FLOORS[-1]:
        return True
    return any(version[:2] == floor[:2] and version >= floor for floor in FLOORS)


def describe_floors():
    series = ["%s or later in %d.%d" % (format_version(f), f[0], f[1]) for f in FLOORS[:-1]]
    return ", ".join(series + ["or %s and later" % format_version(FLOORS[-1])])


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Print the Qt version a staged Qt6Core.dll carries; fail if it is older than "
        "the versions reported to fix CVE-2026-16762 (%s)." % describe_floors()
    )
    parser.add_argument("dll", help="the staged Qt6Core.dll to check")
    args = parser.parse_args(argv)

    # ascii() keeps the message on one line and printable in any console encoding. An
    # encoding error would end the script with status 1, which means "too old" here.
    prefix = "check-bundled-qt: %s" % ascii(args.dll)
    try:
        with open(args.dll, "rb") as handle:
            data = handle.read()
    except OSError as error:
        print("%s: cannot read: %s" % (prefix, error.strerror), file=sys.stderr)
        return 2
    if not data.startswith(DLL_MAGIC):
        print("%s: not a Windows DLL" % prefix, file=sys.stderr)
        return 2

    versions = find_versions(data)
    if not versions:
        print("%s: no file version found" % prefix, file=sys.stderr)
        return 2
    if len(versions) > 1:
        listed = ", ".join(format_version(v) for v in versions)
        print("%s: more than one file version found (%s)" % (prefix, listed), file=sys.stderr)
        return 2

    version = format_version(versions[0])
    if meets_floor(versions[0]):
        print("%s: Qt %s (ok, need %s)" % (prefix, version, describe_floors()))
        return 0
    print(
        "%s: Qt %s (too old, need %s: the versions reported to fix CVE-2026-16762)"
        % (prefix, version, describe_floors())
    )
    return 1


if __name__ == "__main__":
    sys.exit(main())
