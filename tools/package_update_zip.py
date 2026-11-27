"""Build a verified 1.1.1 -> 1.2 update using the full-release hash reports."""
import hashlib
import json
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASE, VERSION = '1.1.1', '1.2'
NAME = f'TombRaiderAnniversary-Vulkan-Reforged-{VERSION}-Update-from-{BASE}.zip'


def run():
    old = json.loads((ROOT / f'analysis/nexus-release-{BASE}/zip-verification.json').read_text())
    new = json.loads((ROOT / f'analysis/nexus-release-{VERSION}/zip-verification.json').read_text())
    assert old['all_member_hashes_and_crcs_verified'] and new['all_member_hashes_and_crcs_verified']
    assert old['files'].keys() == new['files'].keys(), 'File additions/removals require review'
    changed = {name: record for name, record in new['files'].items()
               if record['sha256'] != old['files'][name]['sha256']}
    assert 'tra_port.dll' in changed
    assert not any(name.startswith('user_data/') or name == 'bigfile.trazst' for name in changed)
    destination = ROOT / 'output' / NAME
    partial = destination.with_suffix('.zip.partial')
    assert not destination.exists() and not partial.exists(), 'Refusing to overwrite a package'
    payloads = {}
    # Read only small manifests and changed members; the unchanged asset archive
    # was already hashed and CRC-verified by the full-release packager.
    for report in (old, new):
        manifest = ''.join(f'{record["sha256"]}  {name}\n'
                           for name, record in sorted(report['files'].items()))
        if not Path(report['zip']).exists():
            if report is new:
                payloads['MANIFEST.sha256'] = manifest.encode('ascii')
                for name, record in changed.items():
                    data = (ROOT / 'output/release' / name).read_bytes()
                    assert len(data) == record['bytes']
                    assert hashlib.sha256(data).hexdigest() == record['sha256'], name
                    payloads[name] = data
            continue
        with zipfile.ZipFile(report['zip']) as archive:
            assert archive.read('MANIFEST.sha256').decode() == manifest
            assert set(archive.namelist()) == report['files'].keys() | {'MANIFEST.sha256'}
            if report is new:
                payloads['MANIFEST.sha256'] = archive.read('MANIFEST.sha256')
                for name, record in changed.items():
                    data = archive.read(name)
                    assert len(data) == record['bytes']
                    assert hashlib.sha256(data).hexdigest() == record['sha256']
                    payloads[name] = data
    payloads['Update Instructions.txt'] = f'''Vulkan Reforged {BASE} -> {VERSION} update

Requires the complete Vulkan Reforged {BASE} installation.
This is an update only; it does not contain the game assets or bigfile.trazst.

1. Close the game and setup window.
2. Extract this ZIP into your existing game folder, beside tra.exe.
3. Allow replacement of the included files, then start tra.exe again.

Includes 100 manual save slots per profile and corrected Yes/No confirmation
callbacks for loading over the autosave and overwriting an existing save.

Your user_data folder, saves, profiles, and settings are not included or replaced.
The original save/profile formats are preserved. No conversion is needed.

UPDATE-MANIFEST.sha256 covers the update files. MANIFEST.sha256 is the full
release manifest for a clean {VERSION} installation; customized settings will
naturally differ from the clean defaults listed there.
'''.encode('utf-8')
    hashes = {name: hashlib.sha256(data).hexdigest() for name, data in payloads.items()}
    payloads['UPDATE-MANIFEST.sha256'] = ''.join(f'{digest}  {name}\n'
        for name, digest in sorted(hashes.items())).encode('ascii')
    try:
        with zipfile.ZipFile(partial, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for name, data in sorted(payloads.items()):
                archive.writestr(name, data)
        with zipfile.ZipFile(partial) as archive:
            assert set(archive.namelist()) == payloads.keys()
            for name, expected in payloads.items():
                assert archive.read(name) == expected  # Also verifies CRC.
        patched = old['files'] | changed
        assert patched == new['files'], 'Applying this delta must reproduce the new release'
        digest = hashlib.sha256(partial.read_bytes()).hexdigest()
        partial.rename(destination)
    except BaseException:
        partial.unlink(missing_ok=True)
        raise
    destination.with_suffix('.zip.sha256').write_text(f'{digest}  {destination.name}\n', encoding='ascii')
    result = dict(base_version=BASE, version=VERSION, zip=str(destination),
                  bytes=destination.stat().st_size, sha256=digest,
                  changed_release_files=sorted(changed), members_verified=len(payloads),
                  member_hashes_and_crcs_verified=True, delta_reproduces_new_release=True,
                  user_data_excluded=True, asset_archive_excluded=True)
    (ROOT / f'analysis/nexus-release-{VERSION}/update-zip-verification.json').write_text(
        json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    run()
