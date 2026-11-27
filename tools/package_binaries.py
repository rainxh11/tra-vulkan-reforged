"""Assemble the runtime, licenses, documentation and clean configuration files."""
import argparse
import hashlib
import json
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NAMES = ['tra.exe', 'setup_launcher.exe', 'tra-gi-worker.exe', 'tra_io.dll',
         'tra_port.dll', 'tra_pad.dll', 'd3d9.dll', 'd3d9_dxvk.dll', 'radeonrays.dll', 'SDL3.dll']


def run(runtime_dir, output_dir, zip_only=False):
    runtime_dir, output_dir = Path(runtime_dir).resolve(), Path(output_dir).resolve()
    files = {name: runtime_dir/name for name in NAMES}
    files.update({f'license/{p.name}': p for p in (ROOT/'license').glob('*.txt')})
    files.update({p.relative_to(ROOT/'release').as_posix(): p
                  for p in (ROOT/'release').rglob('*') if p.is_file()})
    for name, path in files.items():
        assert path.is_file(), f'Missing runtime input: {name}'
        assert not name.lower().endswith(('.trasave', '.traprofile', '.log'))
    assert {name for name in files if name.startswith('user_data/')} == {
        'user_data/tweaks.toml', 'user_data/geometry.toml', 'user_data/dxvk.conf'}
    assert any(name.startswith('license/') for name in files)
    assert not any('LICENSE' in name and '/' not in name for name in files)
    output_dir.mkdir(parents=True, exist_ok=True)
    if not zip_only:
        # Build output only: expose the same layout directly under dist/.
        # Runtime inputs are never changed, and archives contain no user saves.
        for name, source in files.items():
            target = output_dir/name
            if source != target:
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, target)
    records = {name: dict(bytes=path.stat().st_size,
                         sha256=hashlib.sha256(path.read_bytes()).hexdigest())
               for name, path in files.items()}
    manifest = ''.join(f'{record["sha256"]}  {name}\n' for name, record in sorted(records.items()))
    destination = output_dir/'Vulkan-Reforged-1.2-Binaries.zip'
    partial = destination.with_suffix('.zip.partial')
    assert not partial.exists(), 'An unfinished runtime package exists'
    try:
        with zipfile.ZipFile(partial, 'w', zipfile.ZIP_DEFLATED) as archive:
            for name, source in sorted(files.items()):
                archive.write(source, name)
            archive.writestr('MANIFEST.sha256', manifest)
        with zipfile.ZipFile(partial) as archive:
            assert set(archive.namelist()) == files.keys() | {'MANIFEST.sha256'}
            for name, record in records.items():
                data = archive.read(name)  # Includes CRC verification.
                assert len(data) == record['bytes']
                assert hashlib.sha256(data).hexdigest() == record['sha256'], name
            assert archive.read('MANIFEST.sha256').decode() == manifest
        digest = hashlib.sha256(partial.read_bytes()).hexdigest()
        partial.replace(destination)
    except BaseException:
        partial.unlink(missing_ok=True)
        raise
    if not zip_only:
        (output_dir/'MANIFEST.sha256').write_text(manifest)
    destination.with_suffix('.zip.sha256').write_text(f'{digest}  {destination.name}\n')
    report = dict(zip=str(destination), sha256=digest, bytes=destination.stat().st_size,
                  all_member_hashes_and_crcs_verified=True, files=records)
    print(destination, digest, flush=True)
    return report


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--runtime-dir', type=Path, default=ROOT/'dist')
    cli.add_argument('--output-dir', type=Path, default=ROOT/'dist')
    cli.add_argument('--zip-only', action='store_true')
    args = cli.parse_args()
    run(args.runtime_dir, args.output_dir, args.zip_only)
