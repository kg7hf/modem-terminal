# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify an installed Windows package with the independent ION2G replay fixture.

The four cases preserve the existing native package gate. No audio or radio
hardware is opened. Missing-provider testing modifies only a fresh copy.
"""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

def loaded_modules(pid):
    kernel, psapi = ctypes.WinDLL("kernel32", use_last_error=True), ctypes.WinDLL("psapi", use_last_error=True)
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    psapi.EnumProcessModules.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.HMODULE), wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
    psapi.GetModuleFileNameExW.argtypes = [wintypes.HANDLE, wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD]
    handle = kernel.OpenProcess(0x410, False, pid)
    if not handle:
        return []
    try:
        modules = (wintypes.HMODULE * 1024)()
        needed = wintypes.DWORD()
        if not psapi.EnumProcessModules(handle, modules, ctypes.sizeof(modules), ctypes.byref(needed)):
            return []
        paths = []
        for module in modules[:min(1024, needed.value // ctypes.sizeof(wintypes.HMODULE))]:
            buffer = ctypes.create_unicode_buffer(32768)
            if psapi.GetModuleFileNameExW(handle, module, buffer, len(buffer)):
                paths.append(Path(buffer.value))
        return paths
    finally:
        kernel.CloseHandle(handle)

def verify_package(package, wav, output):
    binary = package / "bin"
    env = dict(os.environ, PATH=os.pathsep.join([os.environ["SystemRoot"], str(Path(os.environ["SystemRoot"]) / "System32"), str(Path(os.environ["SystemRoot"]) / "System32/Wbem")]))
    for key in ("QT_PLUGIN_PATH", "QML2_IMPORT_PATH"):
        env.pop(key, None)
    command = [str(binary / "modem_terminal_replay.exe"), str(binary), str(wav), "ABC", "28312500", "--expect-call", "KG7HF", "ABC"]
    observed = set()
    with (output / "installed-match.out").open("w") as stdout, (output / "installed-match.err").open("w") as stderr:
        process = subprocess.Popen(command, env=env, stdout=stdout, stderr=stderr)
        deadline = time.monotonic() + 30
        try:
            while process.poll() is None:
                observed.update(loaded_modules(process.pid))
                if time.monotonic() > deadline:
                    raise TimeoutError("Installed replay exceeded 30 seconds")
                time.sleep(0.005)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    text = (output / "installed-match.out").read_text()
    if process.returncode != 0 or '"comparison":"match"' not in text or '"samples":912000,"dropped":0' not in text or '"sample":899712' not in text:
        raise RuntimeError("Installed independent ION2G decode did not match")
    required = {"terminal_file_audio_module.dll", "terminal_ale_module.dll", "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"}
    found = {p.name.lower(): p for p in observed if p.name.lower() in required}
    if set(found) != required or any(p.parent.resolve() != binary.resolve() for p in found.values()):
        raise RuntimeError(f"Providers/runtime not observed from installed bin: {found}")
    cases = {"match": 0}
    for name in ("wrong-expectation", "missing-input", "missing-provider"):
        args = list(command)
        if name == "wrong-expectation":
            args[-1] = "WRONG"
        elif name == "missing-input":
            args[2] = str(output / "missing.wav")
        else:
            broken = output / "Missing provider package"
            shutil.copytree(package, broken)
            (broken / "bin/terminal_ale_module.dll").unlink()
            args[0], args[1] = str(broken / "bin/modem_terminal_replay.exe"), str(broken / "bin")
        result = subprocess.run(args, env=env, capture_output=True, text=True, timeout=30)
        (output / (name + ".log")).write_text(result.stdout + result.stderr)
        if result.returncode != 1 or (name == "wrong-expectation" and '"comparison":"mismatch"' not in result.stdout):
            raise RuntimeError(f"Required negative case failed: {name}, exit {result.returncode}")
        cases[name] = result.returncode
    return {"cases": cases, "loaded_modules": {k: str(v) for k, v in found.items()}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--wav", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True, help="New results directory outside the installed package")
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("This DLL origin check requires Windows; Linux replay is covered by CTest.")
    package, wav, output = args.package.resolve(), args.wav.resolve(), args.out.resolve()
    if not package.is_dir() or not wav.is_file():
        parser.error("The installed package and independent fixture must exist.")
    if output == package or package in output.parents or output in package.parents:
        parser.error("Results must be outside the package and its ancestors.")
    output.mkdir(parents=True, exist_ok=False)
    print(json.dumps(verify_package(package, wav, output), indent=2))


if __name__ == "__main__":
    main()
