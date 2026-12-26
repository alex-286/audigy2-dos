"""Packs the finished programs and their texts into a ZIP file for DOS users.

Usage: python make_zip.py build_folder file.zip
"""

import pathlib
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAX_LINE = 79       # longer lines wrap on a DOS screen


def dos_text(path):
    """Returns a text file with DOS line ends, and checks that DOS can show it."""
    lines = path.read_text(encoding="ascii").splitlines()
    for number, line in enumerate(lines, 1):
        if len(line) > MAX_LINE or "\t" in line:
            sys.exit(f"{path.name}:{number}: line too long, or with a tab")
    return "".join(line + "\r\n" for line in lines).encode("ascii")


def main():
    """Writes the ZIP file."""
    build, target = map(pathlib.Path, sys.argv[1:])
    files = {
        "A2CONF.EXE": (build / "a2conf.exe").read_bytes(),
        "A2MIDI.EXE": (build / "midi" / "a2midi.exe").read_bytes(),
        "A2README.TXT": dos_text(ROOT / "release" / "a2readme.txt"),
        "LICENSE.TXT": dos_text(ROOT / "LICENSE"),
    }
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in files.items():
            archive.writestr(name, data)
    print(f"{target}: {target.stat().st_size} bytes, {len(files)} files")


if __name__ == "__main__":
    main()
