"""Package only built EXEs and DLLs for a GitHub release, preserving Nexus data."""
from pathlib import Path
import hashlib, json, zipfile
root = Path(__file__).resolve().parents[1]
names = ['tra.exe', 'setup_launcher.exe', 'tra-gi-worker.exe', 'tra_io.dll',
         'tra_port.dll', 'tra_pad.dll', 'd3d9.dll', 'd3d9_dxvk.dll', 'radeonrays.dll', 'SDL3.dll']
for name in names:
    assert (root/'dist'/name).is_file(), f'Missing build output: {name}'
destination = root/'dist/Vulkan-Reforged-1.2-Binaries.zip'
with zipfile.ZipFile(destination, 'w', zipfile.ZIP_DEFLATED) as archive:
    for name in names:
        archive.write(root/'dist'/name, name)
    for path in (root/'licenses').glob('*.txt'):
        archive.write(path, path.name)
with zipfile.ZipFile(destination) as archive:
    assert archive.testzip() is None
digest = hashlib.sha256(destination.read_bytes()).hexdigest()
destination.with_suffix('.zip.sha256').write_text(f'{digest}  {destination.name}\n')
print(destination, digest)
