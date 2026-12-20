#!/usr/bin/env python3
"""Print the non-system DLL closure of Windows executables, checking the one-ABI rule.

Usage: dll_closure.py --search DIR [--search DIR ...] FILE.exe|FILE.dll ...
Prints one resolved DLL path per line. Fails when an import is neither a Windows system DLL nor found in a
search directory, when any binary is not PE32+ x86-64, or when anything imports msvcrt.dll (the old C runtime:
every binary must use UCRT, like the MinGW-w64 GCC toolchain and the MSYS2 UCRT64 packages).
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

OBJDUMP = "x86_64-w64-mingw32-objdump"
SYSTEM = re.compile(
    r"(api-ms-win-.*|ext-ms-win-.*|kernel32|kernelbase|user32|gdi32|advapi32|shell32|shlwapi|ole32|oleaut32|"
    r"comctl32|comdlg32|ws2_32|wsock32|iphlpapi|crypt32|bcrypt|ncrypt|secur32|winmm|imm32|version|setupapi|"
    r"cfgmgr32|hid|dinput8|xinput1_4|dwmapi|uxtheme|opengl32|vulkan-1|dxgi|d3d11|d3d12|dbghelp|psapi|rpcrt4|"
    r"normaliz|userenv|winhttp|wldap32|ntdll|powrprof|mfplat|mf|mfreadwrite|mfuuid|shcore|propsys|winspool\.drv|"
    r"dnsapi|netapi32|mpr|usp10|msimg32|wtsapi32|xmllite|gdiplus|msi)\.dll", re.IGNORECASE)


def imports(path: Path) -> list[str]:
    out = subprocess.run([OBJDUMP, "-p", str(path)], check=True, capture_output=True, text=True).stdout
    if "file format pei-x86-64" not in out:
        sys.exit(f"{path}: not a PE32+ x86-64 binary")
    return re.findall(r"^\s*DLL Name: (\S+)", out, re.MULTILINE)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--search", action="append", type=Path, required=True)
    parser.add_argument("binaries", nargs="+", type=Path)
    args = parser.parse_args()
    index: dict[str, Path] = {}
    for directory in args.search:
        for dll in directory.glob("*.dll"):
            index.setdefault(dll.name.lower(), dll)
    seen: dict[str, Path] = {}
    queue = list(args.binaries)
    errors = []
    while queue:
        binary = queue.pop()
        for name in imports(binary):
            key = name.lower()
            if key == "msvcrt.dll":
                errors.append(f"{binary.name} imports msvcrt.dll (ABI mix: UCRT required)")
            elif SYSTEM.fullmatch(name):
                continue
            elif key in seen:
                continue
            elif key in index:
                seen[key] = index[key]
                queue.append(index[key])
            else:
                errors.append(f"{binary.name} imports unresolved {name}")
    for path in sorted(seen.values()):
        print(path)
    if errors:
        sys.exit("\n".join(sorted(set(errors))))


if __name__ == "__main__":
    main()
