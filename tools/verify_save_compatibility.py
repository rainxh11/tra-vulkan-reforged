"""Load unmodified original saves in a caller-supplied isolated runtime folder."""
import argparse
import ctypes as c
import hashlib
import json
import re
import shutil
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('stage', type=Path)
args = cli.parse_args()
stage = args.stage.resolve()
assert stage.is_relative_to((ROOT / 'analysis/.toolchain').resolve())
assert ' ' in str(stage), 'The fixture must test an installation path containing spaces'
source = ROOT / 'output/release/user_data/Profile 1'
evidence = ROOT / 'analysis/save-compatibility'
evidence.mkdir(exist_ok=True)
k = c.WinDLL('kernel32', use_last_error=True)
k.OpenProcess.argtypes = [c.c_uint, c.c_bool, c.c_uint]
k.OpenProcess.restype = c.c_void_p
k.ReadProcessMemory.argtypes = [c.c_void_p, c.c_void_p, c.c_void_p, c.c_size_t, c.c_void_p]
k.CloseHandle.argtypes = [c.c_void_p]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(name, option, relative, tracing=False, equals=False):
    # Refresh only test copies: native loading legitimately updates the autosave.
    folder = stage / 'user_data/Profile 1'
    for item in source.iterdir():
        if item.is_file():
            shutil.copyfile(item, folder / item.name)
    settings = stage / 'user_data/settings.toml'
    text = settings.read_text(encoding='utf-8')
    text = re.sub(r'MRUProfileName = .*', "MRUProfileName = 'Default Profile'", text)
    text = text.replace('DontPauseOnFocusLoss = 0', 'DontPauseOnFocusLoss = 1')
    settings.write_text(text, encoding='utf-8')
    text = (ROOT / 'tools/tweaks.toml').read_text(encoding='utf-8')
    text = text.replace('auto_overwrite_saves = false', 'auto_overwrite_saves = true')
    if not tracing:
        text = text.replace('enabled = true', 'enabled = false').replace('pathtracing = true', 'pathtracing = false')
    (stage / 'user_data/tweaks.toml').write_text(text, encoding='utf-8')
    path = folder / relative
    identity = digest(path)
    command = [str(stage / 'tra.exe')] + ([option + '=' + str(path)] if equals else [option, str(path)])
    process = subprocess.Popen(command, cwd=ROOT)
    handle = k.OpenProcess(0x10, False, process.pid)
    assert handle

    def read(address, size):
        buffer = c.create_string_buffer(size)
        return buffer.raw if k.ReadProcessMemory(handle, address, buffer, size, None) else bytes(size)

    def number(address):
        return int.from_bytes(read(address, 4), 'little')

    events = []; previous = None; start = time.monotonic(); success = False
    try:
        while process.poll() is None and time.monotonic() - start < 90:
            manager = number(0x88e4f0)
            profile = read(manager + 0x7c9f4, 128).decode('utf-16le', 'replace').split('\0')[0] if manager else ''
            state = dict(game=number(0x838838), loading=number(0x812c64), profile=profile,
                         scene=read(0x8383fc, 12).split(b'\0')[0].decode('ascii', 'replace'))
            if state != previous:
                events.append(dict(seconds=round(time.monotonic() - start, 3), **state)); previous = state
            if profile == 'Profile 1' and state['loading'] == 0 and state['game'] == (6 if option == '-PROFILE' else 1):
                time.sleep(1)
                success = True
                break
            time.sleep(.02)
        result = dict(case=name, command=command, success=success, exit_code=process.poll(),
                      seconds=round(time.monotonic() - start, 3), tracing=tracing,
                      test_fixture_auto_overwrite=True,
                      source_sha256=identity, events=events)
        if option == '-SAVEGAME':
            result['manual_save_unchanged'] = digest(path) == identity
            assert result['manual_save_unchanged']
        (evidence / (name + '.json')).write_text(json.dumps(result, indent=2) + '\n')
        print(json.dumps({key: value for key, value in result.items() if key != 'events'}), flush=True)
        assert success, f'{name} did not load; see the native state transitions'
        return result
    finally:
        k.CloseHandle(handle)
        if process.poll() is None:
            subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
            process.wait(timeout=15)


results = [
    run('quoted-original-save', '-SAVEGAME', "Midas's Palace 3.TRASave"),
    run('quoted-original-profile', '-PROFILE', 'Profile.TRAProfile'),
    run('equals-original-save', '-SAVEGAME', 'City of Vilcabamba 1.TRASave', equals=True),
    run('path-traced-original-save', '-SAVEGAME', "Midas's Palace 3.TRASave", tracing=True),
]
(evidence / 'compatibility-verification.json').write_text(json.dumps(results, indent=2) + '\n')
