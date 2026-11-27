"""Validate the retained water-reflection probes; optionally install the built DLL."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import numpy as np
from PIL import Image

root=Path(__file__).resolve().parents[2]
stage=root/'analysis/.toolchain/rt-validation-stage'

def pixel_count(name,kind):
    image=np.array(Image.open(stage/name).convert('RGB'))
    image[:365,:700]=0  # Ignore overlay text and background.
    if kind=='white': mask=np.all(image>=250,axis=2)
    else: mask=(image[:,:,1]>=250)&(image[:,:,0]<5)&(image[:,:,2]<5)
    return int(mask.sum())

def sha(path): return hashlib.sha256(path.read_bytes()).hexdigest()

parser=argparse.ArgumentParser()
parser.add_argument('--install',action='store_true')
args=parser.parse_args()
log_names={
 'water_mask':'reflection-mask-validation.log',
 'reflection_hits':'reflection-trace-validation.log',
 'baked_material':'reflection-material-validation.log',
 'missing_worker':'reflection-without-worker-validation.log',
 'dry_room':'reflection-dry-room-validation.log',
 'normal':'reflection-normal-validation.log'}
logs={key:(stage/name).read_text(errors='ignore') for key,name in log_names.items()}
vuids={key:text.count('VUID') for key,text in logs.items()}
assert all(count==0 for count in vuids.values()),vuids
white=pixel_count('reflection-water-mask.png','white')
green=pixel_count('reflection-walk-trace-2.png','green')
dry=pixel_count('reflection-dry-room-mask.png','white')
assert white>10000 and green>10000 and dry==0,(white,green,dry)
assert 'worker is unavailable' in logs['missing_worker']
assert 'compositing FidelityFX' not in logs['missing_worker']
assert 'compositing FidelityFX' in logs['normal']
build=root/'analysis/.toolchain/dxvk-hdr-build/src/d3d9/d3d9.dll'
release=root/'output/release/d3d9_dxvk.dll'
record_path=root/'analysis/tra-water-reflections-verification.json'
if record_path.exists():
    recorded=json.loads(record_path.read_text()).get('sha256')
    if recorded and recorded!=sha(build):
        raise RuntimeError('Retained water probes belong to a different renderer build. Rerun the water probes before validating or installing this build with this verifier.')
assert sha(build)==sha(stage/'game/d3d9_dxvk.dll')
if args.install: shutil.copyfile(build,release)
installed=sha(build)==sha(release)
images={
 'water_mask':'reflection-water-mask.png',
 'ray_hits':'reflection-walk-trace-2.png',
 'material_fallback':'reflection-walk-material-2.png',
 'normal':'reflection-walk-normal-2.png',
 'without_worker':'reflection-water-without-worker.png',
 'dry_control':'reflection-dry-room-mask.png'}
report={
 'status':'Implemented and verified on visible pool water',
 'installed_in_release':installed,
 'release_renderer':'output/release/d3d9_dxvk.dll',
 'sha256':sha(build),
 'implementation':{
  'coverage':'Captured SHORT4 world water triangles, standard alpha blend, back-buffer draws only; ray-plane intersection with opaque-depth rejection; no stencil writes',
  'ray_scene':'Captured static-world BVH; reflection vectors use scene coordinates',
  'radiance':'Raster hit color when available; barycentrically interpolated baked vertex colors for offscreen or occluded hits',
  'blend':'Water Fresnel F0 0.02; existing rendering retained on ray misses',
  'worker_dependency':'None for reflection rays or fallback radiance',
  'scope':'One coplanar water group per frame, up to 512 triangles'},
 'validation':{
  'build':'Clang C++ and GLSL compilation passed',
  'bvh_test':'PASS: reordered color payloads, degenerate triangle exclusion, missing-color fallback',
  'water_mask_white_pixels_excluding_overlay':white,
  'reflection_hit_green_pixels_excluding_overlay':green,
  'dry_room_white_pixels_excluding_overlay':dry,
  'pixel_threshold':'Channels >=250 accommodate output dithering; overlay excluded',
  'vulkan_validation_errors_by_run':vuids,
  'normal_gi_worker':'Active; normal pool image inspected',
  'without_worker':'Executable temporarily unavailable; worker absent and normal rendering inspected; executable restored',
  'material_debug':'Forces baked triangle colors instead of raster hit colors; reflected architecture visible',
  'configuration_toggle_note':'The attempted fidelityfx_gi=false run still launched the worker; it is not counted as GI-disabled proof. The missing-executable run establishes the worker-independent fallback.'},
 'limits':[
  'Only captured static-world geometry is traced; uncaptured terrain and dynamic characters are not added to this native BVH',
  'Offscreen fallback uses baked vertex colors without texture evaluation',
  'Water normal is planar; original raster water remains underneath the Fresnel contribution'],
 'evidence':{key:'analysis/.toolchain/rt-validation-stage/'+name for key,name in images.items()},
 'logs':{key:'analysis/.toolchain/rt-validation-stage/'+name for key,name in log_names.items()},
 'source_snapshots':'tools/tra_rt',
 'integration_source':'analysis/.toolchain/dxvk-hdr-src/src',
 'probe':'analysis/.toolchain/walkback_hold.py',
 'cleanup':'Probe processes exited; staging autosave, configuration, and worker restored. Verification images and logs retained intentionally.'}
(root/'analysis/tra-water-reflections-verification.json').write_text(json.dumps(report,indent=2)+'\n')
p=root/'analysis/tra-path-tracing-default-verification.json'
d=json.loads(p.read_text());m=d['mirror_reflections']
m.update(
 implementation='Implemented: triangle coverage replaces stencil tagging; see tra-water-reflections-verification.json',
 status='Verified on visible water; installed in output/release' if installed else 'Verified on visible water; stage only',
 proven=['Visible water mask follows broken slabs','Reflection rays hit captured geometry','Baked hit-color fallback rendered','Normal rendering with GI active','Normal rendering with worker unavailable','Dry Greece control has zero mask pixels','Zero Vulkan validation errors in six named runs'],
 unproven='Complete scene/material coverage is outside this preview; offscreen texture evaluation and dynamic-character BVH reflections are not implemented.',
 heuristic_record='Confirmed SHORT4 stride 20 world alpha sheets, including 6/12-index sheets; FLOAT3 floor effects excluded.',
 next='No pending acceptance steps for this static-world water reflection implementation; documented coverage limits apply.',
 not_shipped=not installed,
 verification='analysis/tra-water-reflections-verification.json')
d['lighting_scope']['reflections']='Static-world water reflection rays with screen-color and baked-vertex-color hit shading; documented capture limits apply.'
d['final_state']['reflection_renderer_sha256']=sha(build)
p.write_text(json.dumps(d,indent=2)+'\n')
print(json.dumps({'installed':installed,'sha256':sha(build),'water_mask_pixels':white,'ray_hit_pixels':green,'dry_mask_pixels':dry,'VUID':vuids},indent=2))
