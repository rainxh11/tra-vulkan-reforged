"""Apply the release executable patch to the supported, user-supplied original."""
import argparse, base64, hashlib, json
from pathlib import Path

root = Path(__file__).resolve().parents[1]
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('original', type=Path)
cli.add_argument('destination', type=Path)
args = cli.parse_args()
patch = json.loads((root / 'patches/tra-executable.json').read_text())
source = args.original.read_bytes()
if hashlib.sha256(source).hexdigest() != patch['source_sha256']:
    raise SystemExit('Unsupported original tra.exe; see BUILDING.md for the required SHA-256.')
data = bytearray(source[:patch['result_size']])
data.extend(bytes(patch['result_size'] - len(data)))
for offset, encoded in patch['changes']:
    payload = base64.b64decode(encoded, validate=True)
    assert 0 <= offset <= offset + len(payload) <= len(data)
    data[offset:offset + len(payload)] = payload
assert hashlib.sha256(data).hexdigest() == patch['result_sha256']
args.destination.parent.mkdir(parents=True, exist_ok=True)
with args.destination.open('xb') as stream:
    stream.write(data)
print('Verified patched executable:', args.destination)
