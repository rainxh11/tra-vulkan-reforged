"""Exercise the native save catalog and writer in an isolated 100-save fixture.

The stage must contain the runtime, a Slots100 profile, and 100 valid manual saves.
Only test copies are modified. Never point this at a user's live installation.
"""
import argparse
import ctypes as c
import hashlib
import json
import struct
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('stage', type=Path)
cli.add_argument('--baseline', action='store_true')
cli.add_argument('--reload', action='store_true', help='Cold-load the native-written fixture save and exercise overwrite prompts')
args = cli.parse_args()
stage = args.stage.resolve()
assert stage.is_relative_to((ROOT / 'analysis/.toolchain').resolve())
folder = stage / 'user_data/Slots100'
evidence = ROOT / 'analysis/save-slots'
delta = 0 if args.baseline else 50 * 0x37c
k = c.WinDLL('kernel32', use_last_error=True)
k.OpenProcess.argtypes = [c.c_uint, c.c_bool, c.c_uint]; k.OpenProcess.restype = c.c_void_p
k.ReadProcessMemory.argtypes = [c.c_void_p, c.c_void_p, c.c_void_p, c.c_size_t, c.c_void_p]
k.WriteProcessMemory.argtypes = k.ReadProcessMemory.argtypes
k.VirtualAllocEx.argtypes = [c.c_void_p, c.c_void_p, c.c_size_t, c.c_uint, c.c_uint]; k.VirtualAllocEx.restype = c.c_void_p
k.VirtualFreeEx.argtypes = [c.c_void_p, c.c_void_p, c.c_size_t, c.c_uint]
k.CreateRemoteThread.argtypes = [c.c_void_p, c.c_void_p, c.c_size_t, c.c_void_p, c.c_void_p, c.c_uint, c.c_void_p]; k.CreateRemoteThread.restype = c.c_void_p
k.WaitForSingleObject.argtypes = [c.c_void_p, c.c_uint]
k.GetExitCodeThread.argtypes = [c.c_void_p, c.c_void_p]
k.CloseHandle.argtypes = [c.c_void_p]
launch = ['-SAVEGAME', str(folder / 'Additional 100.TRASave')] if args.reload else ['-PROFILE', str(folder / 'Profile.TRAProfile')]
process = subprocess.Popen([str(stage / 'tra.exe'), *launch], cwd=ROOT)
handle = k.OpenProcess(0x43a, False, process.pid)
assert handle
result = {'pid': process.pid, 'baseline': args.baseline}


def read(address, size):
    buffer = c.create_string_buffer(size)
    assert k.ReadProcessMemory(handle, address, buffer, size, None), hex(address)
    return buffer.raw


def number(address):
    return int.from_bytes(read(address, 4), 'little')


def write(address, value, width=4):
    payload = value if isinstance(value, bytes) else value.to_bytes(width, 'little')
    buffer = c.create_string_buffer(payload)
    assert k.WriteProcessMemory(handle, address, buffer, len(payload), None)


def until(predicate, timeout=10):
    deadline = time.monotonic() + timeout
    while process.poll() is None and time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(.01)
    raise AssertionError(f'Native operation did not finish; process exit={process.poll()}')


def catalog(manager):
    return [read(manager + 0x30 + index * 0x37c, 0xc0).decode('utf-16le').split('\0')[0]
            for index in range(number(manager + 0x2c))]


def native_call(function, manager=0, arguments=()):
    # Native thiscall arguments are removed by the callee. The button dispatch
    # functions and capacity predicate take no stack arguments.
    code = b''.join(b'\x68' + struct.pack('<I', value) for value in reversed(arguments))
    code += b'\xb9' + struct.pack('<I', manager) + b'\xb8' + struct.pack('<I', function) + b'\xff\xd0\xc2\x04\x00'
    memory = k.VirtualAllocEx(handle, None, len(code), 0x3000, 0x40)
    assert memory
    thread = None
    try:
        write(memory, code)
        thread = k.CreateRemoteThread(handle, None, 0, memory, None, 0, None)
        assert thread and k.WaitForSingleObject(thread, 10000) == 0
        value = c.c_uint(); assert k.GetExitCodeThread(thread, c.byref(value))
        return value.value
    finally:
        if thread:
            k.CloseHandle(thread)
        k.VirtualFreeEx(handle, memory, 0, 0x8000)


def can_create(manager):
    # Use the native UI predicate; never force its return value.
    return native_call(0xc798ec, manager)


def prompt_payloads(manager):
    depth = number(0x864be0)
    assert depth
    top = number(0x864be8) + (depth - 1) * 0x28
    assert number(top) == 0x5bfc20 and number(top + 8) in (0, 0x5bfc20)
    yes, no = number(top + 4), number(top + 12)
    if yes == 5:
        # The generic message wrapper closes the dialog first, then invokes
        # the stored save action. Both sets of callback fields must relocate.
        assert number(manager + 0x7d018 + delta) == 0x5bfc20
        yes = number(manager + 0x7d020 + delta)
        if number(top + 8):
            assert no == 6 and number(manager + 0x7d01c + delta) == 0x5bfc20
            no = number(manager + 0x7d024 + delta)
    return yes, no


def confirmation(manager, index, yes):
    previous_depth = number(0x864be0)
    native_call(0x5c04e0, manager, (index,))
    until(lambda: number(0x864be0) == previous_depth + 1)
    top = number(0x864be8) + previous_depth * 0x28
    assert number(top) == number(top + 8) == 0x5bfc20
    assert number(top + 4) == 0x39, 'Expected the real load-over-autosave confirmation'
    assert number(top + 12) in (1, 0x12)
    assert number(manager + 0x1372c + delta) == 0
    # These are the actual Yes/No menu actions. They dispatch the registered
    # callback and payload; writing the task field directly would miss this bug.
    native_call(0x4ec3c0 if yes else 0x4ec3f0)
    until(lambda: number(0x864be0) == previous_depth)


try:
    until(lambda: number(0x88e4f0) != 0, 20)
    manager = number(0x88e4f0)
    task = manager + 0x1372c + delta
    selection = manager + 0x2d0f0 + delta
    if args.reload:
        until(lambda: number(0x864be0) > 0 and number(task) == 0 and
              number(number(0x864be8) + (number(0x864be0)-1)*0x28) == 0x5bfc20 and
              number(number(0x864be8) + (number(0x864be0)-1)*0x28 + 4) == 0x39, 40)
        names = catalog(manager)
        # Native enumeration keeps the first capacity entries and then sorts
        # them; overflow need not be the oldest file or have a specific name.
        assert len(names) == 100 and number(manager + 0xae68 + delta) == 1
        assert len([p for p in folder.glob('*.TRASave') if p.name != 'autosave.TRASave']) == 101
        result['101_disk_saves_capped_at_100_without_damage'] = True
        autosave = folder / 'autosave.TRASave'
        before = (autosave.read_bytes(), autosave.stat().st_mtime_ns)
        native_call(0x4ec3f0)
        until(lambda: number(0x864be0) == 0 and number(task) == 0)
        assert (autosave.read_bytes(), autosave.stat().st_mtime_ns) == before
        result['cold_launch_confirmation_no_preserves_autosave'] = True
        confirmation(manager, names.index('Additional 100'), True)
        until(lambda: number(0x838838) == 1 or
              (number(0x864be0) > 0 and prompt_payloads(manager)[0] == 0x3b), 30)
        if number(0x838838) != 1:
            # Native menu loading at capacity displays a separate information
            # message before it continues. Acknowledge it through its button.
            native_call(0x4ec3c0)
            result['native_capacity_notice_acknowledged'] = True
        until(lambda: number(0x838838) == 1 and number(0x812c64) == 0 and number(task) == 0, 90)
        result['native_written_save_reloads_in_fresh_process'] = True
        write(0x838416, 1, 1)
        until(lambda: read(0x838413, 1) == b'\x06')
        saved = folder / 'Additional 100.TRASave'
        before = (saved.read_bytes(), saved.stat().st_mtime_ns)
        for yes in (False, True):
            write(task, 0x1a); until(lambda: number(task) == 0x1b)
            write(0x864e30, ('Additional 100\0').encode('utf-16le'))
            write(0x864f30, 1)
            until(lambda: number(0x864be0) == 1 and number(task) == 0)
            assert prompt_payloads(manager) == (0x1c, 0)
            native_call(0x4ec3c0 if yes else 0x4ec3f0)
            if yes:
                until(lambda: saved.stat().st_mtime_ns != before[1], 30)
                until(lambda: number(0x864be0) == 1 and prompt_payloads(manager)[0] == 0x1f, 30)
                native_call(0x4ec3c0)  # Dismiss the normal Save Complete message.
                until(lambda: number(task) == 0 and number(0x864be0) == 0)
                assert saved.stat().st_size == 0x18a00 and number(manager + 0x2c) == 100
                result['save_overwrite_yes_writes_without_adding_slot'] = True
            else:
                until(lambda: number(0x864be0) == 0 and number(task) == 0)
                assert (saved.read_bytes(), saved.stat().st_mtime_ns) == before
                result['save_overwrite_no_preserves_file'] = True
        (evidence / 'cold-reload-and-overwrite.json').write_text(json.dumps(result, indent=2)+'\n')
        print(json.dumps(result, indent=2), flush=True)
        raise SystemExit(0)
    until(lambda: number(0x838838) == 6 and number(task) == 0, 35)
    names = catalog(manager)
    expected = 50 if args.baseline else 100
    assert len(names) == expected, (len(names), expected)
    result.update(catalog_count=len(names), newest=names[0], oldest=names[-1],
                  disk_manual_saves=len([p for p in folder.glob('*.TRASave') if p.name != 'autosave.TRASave']))
    assert number(manager + 0xae68 + delta) == 1, 'Adjacent profile list was damaged'
    assert read(manager + 0x7c9f4 + delta, 128).decode('utf-16le').split('\0')[0] == 'Slots100'
    result['adjacent_profile_data_intact'] = True
    if not args.baseline:
        assert can_create(manager) == 0, 'The 101st new-save action must be disabled'
        result['new_save_blocked_at_100'] = True
        # Load the final listed item through the same native handler as Load Game.
        selected = names[99]; identity = hashlib.sha256((folder / (selected + '.TRASave')).read_bytes()).hexdigest()
        write(selection, 99); write(task, 0x3c)
        until(lambda: number(0x838838) == 1 and number(0x812c64) == 0, 90)
        assert hashlib.sha256((folder / (selected + '.TRASave')).read_bytes()).hexdigest() == identity
        result.update(slot_100_loaded=True, slot_100_name=selected, manual_source_unchanged=True)
        until(lambda: number(task) == 0)
        import tomllib
        assert tomllib.loads((stage / 'user_data/tweaks.toml').read_text())['testing']['auto_overwrite_saves'] is False
        write(0x838416, 1, 1)
        until(lambda: read(0x838413, 1) == b'\x06')
        autosave = folder / 'autosave.TRASave'
        original_auto = (autosave.read_bytes(), autosave.stat().st_mtime_ns)
        original_table = read(manager + 0x30, 100 * 0x37c)
        confirmation(manager, 99, False)
        until(lambda: number(task) == 0)
        assert (autosave.read_bytes(), autosave.stat().st_mtime_ns) == original_auto
        assert read(manager + 0x30, 100 * 0x37c) == original_table
        result['confirmation_no_cancels_without_writing'] = True
        confirmation(manager, 99, True)
        until(lambda: autosave.stat().st_mtime_ns != original_auto[1], 30)
        until(lambda: number(0x838838) == 1 and number(0x812c64) == 0 and number(task) == 0, 90)
        assert read(manager + 0x30, 100 * 0x37c) == original_table
        assert hashlib.sha256((folder / (selected + '.TRASave')).read_bytes()).hexdigest() == identity
        result['confirmation_yes_loads_and_updates_autosave'] = True
        result['confirmation_callbacks_preserve_100_slot_table'] = True
        # Delete an item beyond the previous 50-slot boundary using native logic.
        names = catalog(manager); deleted = folder / (names[50] + '.TRASave')
        write(selection, 50); write(task, 0x20)
        until(lambda: number(task) == 0 and number(manager + 0x2c) == 99)
        assert not deleted.exists()
        assert can_create(manager) == 1
        result['delete_beyond_slot_50_succeeds'] = True
        # Open the normal name-entry dialog and commit a native manual save.
        write(0x838416, 1, 1)
        until(lambda: read(0x838413, 1) == b'\x06')
        write(task, 0x1a); until(lambda: number(task) == 0x1b)
        created = folder / 'Additional 100.TRASave'
        assert not created.exists()
        write(0x864e30, ('Additional 100\0').encode('utf-16le'))
        write(0x864f30, 1)
        until(lambda: created.exists() and created.stat().st_size == 0x18a00)
        until(lambda: number(manager + 0x2c) == 100 and number(task) not in (0x1c, 0x1d))
        assert created.read_bytes()[2:4] == b'\x29\x0c'
        assert can_create(manager) == 0
        result.update(native_100th_save_written=True, native_save_bytes=created.stat().st_size,
                      save_capacity_guard_retained=True)
    (evidence / ('baseline.json' if args.baseline else 'native-100-slots.json')).write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(result, indent=2), flush=True)
finally:
    k.CloseHandle(handle)
    if process.poll() is None:
        subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True)
        process.wait(timeout=15)
