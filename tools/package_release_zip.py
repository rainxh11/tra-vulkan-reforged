"""Package the current runtime with clean configs; verify every ZIP member and SHA-256."""
import argparse
import hashlib
import json
import re
import struct
import time
import tomllib
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CHUNK = 16 * 1024 * 1024


def imports(path):
    data = path.read_bytes()
    pe, = struct.unpack_from('<I', data, 60)
    count, = struct.unpack_from('<H', data, pe + 6)
    optional_size, = struct.unpack_from('<H', data, pe + 20)
    optional = pe + 24
    assert struct.unpack_from('<H', data, optional)[0] == 0x10b
    sections = [struct.unpack_from('<IIII', data, optional + optional_size + i * 40 + 8)
                for i in range(count)]

    def offset(rva):
        for virtual, address, size, raw in sections:
            if address <= rva < address + max(virtual, size):
                return raw + rva - address
        raise ValueError('Unmapped import RVA')

    rva, size = struct.unpack_from('<II', data, optional + 104)
    names = []
    for pos in range(offset(rva), offset(rva) + size, 20):
        descriptor = struct.unpack_from('<5I', data, pos)
        if not any(descriptor):
            break
        start = offset(descriptor[3])
        names.append(data[start:data.index(0, start)].decode('ascii'))
    return names


def run(version):
    release = ROOT / 'output/release'
    destination = ROOT / f'output/TombRaiderAnniversary-Vulkan-Reforged-{version}.zip'
    partial = destination.with_suffix('.zip.partial')
    if destination.exists() or partial.exists():
        raise FileExistsError(f'Refusing to overwrite an existing package: {destination}')
    started = time.monotonic()
    source = {p.name: p for p in release.iterdir()
              if p.is_file() and p.suffix.lower() in {'.exe', '.dll', '.txt'}}
    source['bigfile.trazst'] = release / 'bigfile.trazst'
    source['NEXUS_DESCRIPTION.md'] = ROOT / 'NEXUS_DESCRIPTION.md'
    source['NEXUS_DESCRIPTION.rtf'] = ROOT / 'NEXUS_DESCRIPTION.rtf'
    source['user_data/tweaks.toml'] = ROOT / 'tools/tweaks.toml'
    source['user_data/geometry.toml'] = ROOT / 'tools/geometry.toml'
    source['user_data/dxvk.conf'] = release / 'user_data/dxvk.conf'
    required = {'tra.exe', 'setup_launcher.exe', 'tra-gi-worker.exe', 'tra_io.dll',
                'tra_port.dll', 'tra_pad.dll', 'd3d9.dll', 'd3d9_dxvk.dll',
                'radeonrays.dll', 'SDL3.dll', 'CLAY-LICENSE.txt', 'DXVK-LICENSE.txt',
                'FidelityFX-LICENSE.txt', 'OPUS-LICENSE.txt', 'ZSTD-LICENSE.txt'}
    assert required <= source.keys(), required - source.keys()
    description = source['NEXUS_DESCRIPTION.md'].read_text(encoding='utf-8')
    assert 'Libraries and technologies used' in description
    assert not any(c in description for c in ['\u00c3', '\u00e2', '\u00c2'])
    game_imports = imports(release / 'tra.exe')
    assert not any('bink' in name.lower() for name in game_imports)
    with source['bigfile.trazst'].open('rb') as stream:
        header = struct.unpack('<8s4I4Q', stream.read(56))
    assert header[:4] == (b'TRAZREL1', 1048576, 196, 4182)
    tweaks = tomllib.loads(source['user_data/tweaks.toml'].read_text())
    geometry = tomllib.loads(source['user_data/geometry.toml'].read_text())
    assert tweaks['testing']['auto_overwrite_saves'] is False
    assert tweaks['raytracing']['pathtracing'] is True
    assert tweaks['raytracing']['grid_resolution_percent'] == 25
    assert tweaks['raytracing']['debug_view'] == 'off'
    assert geometry['geometry']['lara_mesh_8x'] is False
    assert geometry['world']['enabled'] is False
    readme = f'''Tomb Raider: Anniversary - Vulkan Reforged {version}
Experimental Path Tracing, 4x AI Textures & High-Poly Meshes

Extract the complete ZIP to a writable folder. Keep all runtime files together.
Open setup_launcher.exe, choose Display Settings and Advanced options, and Save.
Then run tra.exe. The launcher only starts the adjacent tra.exe -setup.

Saves and settings are stored in user_data. This package contains no personal
saves/profiles, generated caches, or runtime logs. Back up existing user_data
before updating, and preserve your own saves and settings.

The game reads bigfile.trazst directly: indexed 1 MiB Zstandard blocks and
4,182 Opus audio assets. No manual extraction of that archive is needed.
Bink video calls are disabled; binkw32.dll and loose .bik movies are not required.
Original Bink movie sequences are skipped.

Import original PC saves by copying the complete profile folder (including
Profile.TRAProfile and .TRASave files) into user_data, then choose Change Profile.
For save-only downloads, copy the .TRASave files into an existing profile folder
and use Load Game; keep that profile's existing Profile.TRAProfile.
Keep backups: loading another save updates the autosave. Quoted -SAVEGAME and
-PROFILE paths now support spaces and apostrophes without renaming files.
Each profile supports 100 manual save slots, plus its separate autosave.
Overwrite confirmations are enabled by default: Yes proceeds and No cancels.
Restart the game after installing this update.

Clean defaults: path tracing, denoising, and FidelityFX GI enabled; ray grid 25%;
diagnostic view off. Lara 8x runtime refinement and world tessellation are off.
Enable Lara refinement in Advanced > Geometry. For world tessellation, first
disable path-traced lighting in Tweaks, then enable world tessellation in
Geometry (level 4, relief 35). Restart after changing Advanced settings.

The game is x86; the FidelityFX GI worker is x64. Use 64-bit Windows and a current
Vulkan graphics driver. The worker requires compatible Vulkan sharing features
and the x64 Microsoft Visual C++ runtime. Path tracing and GI are experimental;
see NEXUS_DESCRIPTION.md or NEXUS_DESCRIPTION.rtf for features and limitations.

Third-party license notices accompany the runtime. MANIFEST.sha256 lists the
SHA-256 of every other member in this ZIP.
'''.encode('utf-8')
    generated = {
        'Start Here.txt': readme,
        'Read First.txt': readme,
        'VERSION.txt': f'Vulkan Reforged {version}\n'.encode(),
        'CHANGELOG.txt': f'''Version {version}
- Expanded the native manual-save catalog and capacity checks to 100 slots per profile.
- Fixed Yes/No overwrite callbacks for the expanded save-manager layout.
- Verified cancellation preserves files, confirmation proceeds, and new saves reload.
- Fixed -SAVEGAME/-PROFILE parsing for quoted original save/profile paths with spaces.
- Original PC save/profile data and native format/version validation are preserved.
- Current experimental Vulkan path tracing, water reflections, and GI worker.
- Clay setup UI with Display Settings and Advanced configuration controls.
- setup_launcher.exe starts tra.exe -setup with normal user permissions.
- Refreshed Markdown/RTF descriptions with library links and credits.
- Includes refined meshes, 4x texture archive, Opus-backed audio, and Bink no-ops.
- Clean configuration defaults; personal saves, profiles, caches and logs excluded.
'''.encode(),
    }
    entries = {}; total = sum(p.stat().st_size for name, p in source.items() if name not in generated)
    written = 0; next_progress = 1024 ** 3
    try:
        with zipfile.ZipFile(partial, 'w', allowZip64=True) as archive:
            for name in sorted(source.keys() | generated.keys()):
                assert not re.search(r'\.TRASave$|\.TRAProfile$|\.bik$|\.log$|\.bak', name, re.I)
                assert 'binkw32' not in name.lower()
                kind = zipfile.ZIP_STORED if name == 'bigfile.trazst' else zipfile.ZIP_DEFLATED
                digest = hashlib.sha256(); size = 0
                if name in generated:
                    payload = generated[name]; digest.update(payload); size = len(payload)
                    archive.writestr(name, payload, compress_type=kind)
                else:
                    path = source[name]
                    info = zipfile.ZipInfo.from_file(path, arcname=name)
                    info.compress_type = kind
                    with path.open('rb') as src, archive.open(info, 'w', force_zip64=True) as dst:
                        while block := src.read(CHUNK):
                            dst.write(block); digest.update(block); size += len(block); written += len(block)
                            if written >= next_progress:
                                print(f'Packing {written / 1e9:.1f}/{total / 1e9:.1f} GB', flush=True); next_progress += 1024 ** 3
                entries[name] = {'bytes': size, 'sha256': digest.hexdigest()}
            manifest = ''.join(f'{entry["sha256"]}  {name}\n' for name, entry in sorted(entries.items()))
            archive.writestr('MANIFEST.sha256', manifest, compress_type=zipfile.ZIP_DEFLATED)
        print('Verifying every ZIP member and CRC...', flush=True)
        with zipfile.ZipFile(partial) as archive:
            assert set(archive.namelist()) == entries.keys() | {'MANIFEST.sha256'}
            for name, expected in entries.items():
                digest = hashlib.sha256()
                with archive.open(name) as stream:
                    while block := stream.read(CHUNK):
                        digest.update(block)
                assert digest.hexdigest() == expected['sha256'], name
                assert archive.getinfo(name).file_size == expected['bytes'], name
            assert archive.read('MANIFEST.sha256').decode() == manifest
            assert {n for n in archive.namelist() if n.startswith('user_data/')} == {
                'user_data/tweaks.toml', 'user_data/geometry.toml', 'user_data/dxvk.conf'}
            assert archive.getinfo('bigfile.trazst').compress_type == zipfile.ZIP_STORED
        print('Computing final ZIP checksum...', flush=True)
        with partial.open('rb') as stream:
            zip_hash = hashlib.file_digest(stream, 'sha256').hexdigest()
        partial.rename(destination)
    except BaseException:
        partial.unlink(missing_ok=True)
        raise
    checksum = destination.with_suffix('.zip.sha256')
    checksum.write_text(f'{zip_hash}  {destination.name}\n', encoding='ascii')
    report = {'version': version, 'zip': str(destination), 'zip_bytes': destination.stat().st_size,
              'zip_sha256': zip_hash, 'members_verified': len(entries) + 1,
              'all_member_hashes_and_crcs_verified': True, 'zip64': True,
              'personal_data_excluded': True, 'clean_configuration_verified': True,
              'game_imports': game_imports, 'bink_import_removed': True,
              'trazst_block_bytes': header[1], 'virtual_volumes': header[2], 'opus_assets': header[3],
              'elapsed_seconds': round(time.monotonic() - started, 2), 'files': entries}
    evidence = ROOT / f'analysis/nexus-release-{version}'
    evidence.mkdir(exist_ok=True, parents=True)
    (evidence / 'zip-verification.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'files'}, indent=2), flush=True)


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--version', default='1.2')
    args = cli.parse_args()
    if not re.fullmatch(r'\d+\.\d+(?:\.\d+)?', args.version):
        cli.error('Version must be a numeric release version')
    run(args.version)
