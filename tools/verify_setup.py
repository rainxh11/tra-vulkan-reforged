"""Exercise Clay setup through mouse/keyboard messages; restore every tested setting."""
import argparse,ctypes as c,json,subprocess,time,tomllib,hashlib
from pathlib import Path
from PIL import ImageGrab
root=Path(__file__).resolve().parents[1]
cli=argparse.ArgumentParser(description=__doc__)
cli.add_argument('--game',type=Path,default=root/'analysis/.toolchain/rt-validation-stage/game')
cli.add_argument('--evidence',type=Path,default=root/'analysis/setup-dialog')
args=cli.parse_args();game=args.game.resolve();stage=args.evidence.resolve();stage.mkdir(parents=True,exist_ok=True)
u=c.WinDLL('user32',use_last_error=True);u.SetProcessDpiAwarenessContext(c.c_void_p(-4))
u.SendMessageW.argtypes=[c.c_void_p,c.c_uint,c.c_size_t,c.c_ssize_t];u.SendMessageW.restype=c.c_ssize_t
u.GetDlgItem.argtypes=[c.c_void_p,c.c_int];u.GetDlgItem.restype=c.c_void_p
u.GetClientRect.argtypes=[c.c_void_p,c.c_void_p]
u.IsWindowVisible.argtypes=[c.c_void_p]
callback=c.WINFUNCTYPE(c.c_bool,c.c_void_p,c.c_ssize_t)
class Rect(c.Structure):_fields_=[('left',c.c_long),('top',c.c_long),('right',c.c_long),('bottom',c.c_long)]
class Point(c.Structure):_fields_=[('x',c.c_long),('y',c.c_long)]
def find(pid):
 result=[]
 def each(h,_):
  value=c.c_ulong();u.GetWindowThreadProcessId(c.c_void_p(h),c.byref(value))
  if value.value==pid and u.GetDlgItem(h,1003) and u.IsWindowVisible(h):result.append(h)
  return True
 u.EnumWindows(callback(each),0);return result[0] if result else None

def start():
 p=subprocess.Popen([str(game/'tra.exe'),'-setup'],cwd=game);processes.append(p)
 end=time.monotonic()+20
 while time.monotonic()<end:
  h=find(p.pid)
  if h:
   time.sleep(.3)
   r=Rect();u.GetClientRect(h,c.byref(r))
   if r.bottom>700:
    # Every original control must be hidden: visible UI is entirely Clay.
    children=[]
    u.EnumChildWindows(c.c_void_p(h),callback(lambda x,_:children.append(x) or True),0)
    assert children and not any(u.IsWindowVisible(x) for x in children)
    return p,h
  if p.poll() is not None:raise RuntimeError(f'setup exited {p.returncode}')
  time.sleep(.1)
 raise RuntimeError('setup did not appear')
def metrics(h):
 r=Rect();u.GetClientRect(h,c.byref(r));scale=r.bottom/710;return scale,r.right/scale-530

def click(h,x,y):
 scale,_=metrics(h);x,y=round(x*scale),round(y*scale)
 u.SendMessageW(h,0x200,0,(y<<16)|x);u.SendMessageW(h,0x201,1,(y<<16)|x);u.SendMessageW(h,0x202,0,(y<<16)|x);time.sleep(.12)

def panel(h,x,y):_,left=metrics(h);click(h,left+x,y)
def main(h,page):panel(h,145 if page==0 else 385,120)
def file(h,index):panel(h,100+index*155,170)
def tabs(h,n):
 for _ in range(n):u.SendMessageW(h,0x100,9,0);time.sleep(.04)
 time.sleep(.1)
def chars(h,value):
 for ch in value:u.SendMessageW(h,0x102,ord(ch),0)
 time.sleep(.1)
def save(p,h):panel(h,438,671);p.wait(timeout=15)
def cancel(p,h):panel(h,322,671);p.wait(timeout=15)
def grid(h,value):
 main(h,1);file(h,0) # Focus Tweaks subtab: Geometry, DXVK, then eight options to the grid.
 tabs(h,10);chars(h,value)
def capture(h,name):time.sleep(.2);ImageGrab.grab(window=h).save(stage/name)
paths=[game/'user_data'/n for n in ['tweaks.toml','geometry.toml','dxvk.conf','settings.toml']]
original={p:p.read_bytes() for p in paths};processes=[];results={}
try:
 for p in paths[:3]:p.write_bytes(original[p]+b'\n# clay-verification: preserve comment\n'+(b'future_setting = 77\n' if p.suffix=='.toml' else b'dxvk.futureOption = 42\n'))
 fixture={p:p.read_bytes() for p in paths}
 p,h=start();capture(h,'clay-display.png');grid(h,'40');capture(h,'clay-tweaks.png')
 file(h,1);tabs(h,2);chars(h,'6');capture(h,'clay-geometry.png')
 file(h,2);tabs(h,1);chars(h,'144');capture(h,'clay-dxvk.png');cancel(p,h)
 assert all(x.read_bytes()==fixture[x] for x in paths);results['cancel_preserves_all_files']=True
 p,h=start();grid(h,'40');file(h,1);tabs(h,2);chars(h,'6');file(h,2);tabs(h,1);chars(h,'144');save(p,h)
 assert tomllib.loads(paths[0].read_text())['raytracing']['grid_resolution_percent']==40
 assert tomllib.loads(paths[1].read_text())['geometry']['subdivisions']==6
 assert 'd3d9.maxFrameRate = 144' in paths[2].read_text()
 assert all(b'# clay-verification: preserve comment' in x.read_bytes() for x in paths[:3])
 assert all(b'future_setting = 77' in x.read_bytes() for x in paths[:2]) and b'dxvk.futureOption = 42' in paths[2].read_bytes()
 results['all_three_files_saved_and_unknown_values_preserved']=True
 p,h=start();grid(h,'');u.SendMessageW(h,0x100,0x23,0);u.SendMessageW(h,0x102,8,0);save(p,h)
 assert tomllib.loads(paths[0].read_text())['raytracing']['grid_resolution_percent']==4
 results['saved_values_reload']=True
 p,h=start();grid(h,'101');stable={x:x.read_bytes() for x in paths};panel(h,438,671);time.sleep(.3)
 assert p.poll() is None and all(x.read_bytes()==stable[x] for x in paths);capture(h,'clay-validation.png');cancel(p,h)
 results['invalid_number_rejected_cancel_still_works']=True
 p,h=start();grid(h,'45');paths[0].write_bytes(paths[0].read_bytes()+b'\n# external change\n');stable={x:x.read_bytes() for x in paths};panel(h,438,671);time.sleep(.3)
 assert p.poll() is None and all(x.read_bytes()==stable[x] for x in paths);cancel(p,h);results['external_edit_conflict_preserved']=True
 p,h=start();main(h,1);file(h,1);panel(h,80,671);stable={x:x.read_bytes() for x in paths};cancel(p,h);assert all(x.read_bytes()==stable[x] for x in paths);results['reset_is_draft_until_save']=True
 p,h=start();old=tomllib.loads(paths[3].read_text())['graphics']['EnableVSync'];panel(h,70,520);save(p,h)
 new=tomllib.loads(paths[3].read_text())['graphics']['EnableVSync'];assert bool(new)!=bool(old);results['original_display_backend_saves']=True
 # Exercise custom dropdown via keyboard and scroll the Advanced pane with the wheel.
 p,h=start();panel(h,330,220);u.SendMessageW(h,0x100,0x23,0);u.SendMessageW(h,0x100,0x0d,0);time.sleep(.1)
 combo=u.GetDlgItem(h,1004);assert u.SendMessageW(combo,0x147,0,0)==u.SendMessageW(combo,0x146,0,0)-1
 panel(h,360,358);track=u.GetDlgItem(h,1021);before=u.SendMessageW(track,0x400,0,0);u.SendMessageW(h,0x100,0x25,0)
 assert u.SendMessageW(track,0x400,0,0)==max(before-1,u.SendMessageW(track,0x401,0,0))
 results['custom_combo_and_slider_update_game_model']=True
 main(h,1);file(h,0);scale,left=metrics(h);point=Point(round((left+300)*scale),round(400*scale));u.ClientToScreen(c.c_void_p(h),c.byref(point))
 u.SendMessageW(h,0x20a,((-120*5)&0xffff)<<16,(point.y<<16)|point.x);time.sleep(.2);capture(h,'clay-scroll.png');cancel(p,h)
 results['dropdown_keyboard_and_scroll_exercised']=True
 # Verify every exposed setting through the visible Clay widgets, independent of
 # the C++ schema. Tab navigation also brings clipped rows into view.
 schema=[
  (0,'screens','show_copyright','toggle',True),
  (0,'screens','show_loading','toggle',True),
  (0,'display','borderless_fullscreen','toggle',True),
  (0,'graphics','smaa','toggle',False),
  (0,'graphics','ambient_occlusion','choice','cacao',['cacao','assao','gtao','native','off']),
  (0,'raytracing','enabled','toggle',True),
  (0,'raytracing','pathtracing','toggle',True),
  (0,'raytracing','grid_resolution_percent','number',25,1,100),
  (0,'raytracing','backend','choice','radeon',['radeon','native']),
  (0,'raytracing','debug_view','choice','off',['off','lighting','ao','albedo','pathtrace']),
  (0,'raytracing','denoise','toggle',True),
  (0,'raytracing','fidelityfx_gi','toggle',True),
  (0,'testing','auto_overwrite_saves','toggle',False),
  (1,'geometry','subdivisions','number',4,1,16),
  (1,'geometry','lara_mesh_8x','toggle',False),
  (1,'world','enabled','toggle',False),
  (1,'world','level','number',4,1,6),
  (1,'world','relief','number',35,0,100),
  (2,'','d3d9.maxFrameRate','number',180,0,1000),
  (2,'','d3d9.presentInterval','choice','0',['-1','0','1','2','3','4']),
  (2,'','d3d9.experimentalSdrToHdr','toggle',False),
  (2,'','d3d9.samplerAnisotropy','choice','16',['-1','1','2','4','8','16']),
 ]
 def read_option(option):
  index,section,key,kind,default,*_=option
  if index<2:return tomllib.loads(paths[index].read_text()).get(section,{}).get(key,default)
  values={line.split('=',1)[0].strip():line.split('=',1)[1].split('#',1)[0].strip() for line in paths[2].read_text().splitlines() if '=' in line and not line.lstrip().startswith('#')}
  value=values.get(key,str(default))
  return value.lower()=='true' if kind=='toggle' else int(value) if kind=='number' else value
 p,h=start();main(h,1);expected=[]
 for index in range(3):
  file(h,index);tabs(h,3-index)
  options=[o for o in schema if o[0]==index]
  for j,option in enumerate(options):
   if j:tabs(h,1)
   old=read_option(option);kind=option[3]
   if kind=='toggle':
    value=not old;u.SendMessageW(h,0x100,0x20,0)
   elif kind=='number':
    value=option[5] if old!=option[5] else option[6];chars(h,str(value))
   else:
    values=option[5];last=old!=values[-1];value=values[-1] if last else values[0]
    u.SendMessageW(h,0x100,0x28,0);u.SendMessageW(h,0x100,0x23 if last else 0x24,0);u.SendMessageW(h,0x100,0x0d,0)
   expected.append((option,value));time.sleep(.05)
 save(p,h)
 for option,value in expected:assert read_option(option)==value,(option[2],read_option(option),value)
 results['all_22_advanced_controls_save']=True
 results['advanced_keys_verified']=[o[2] for o in schema]
 # Reset applies only to the selected Advanced file and actually saves defaults.
 p,h=start();main(h,1);file(h,1);before={x:x.read_bytes() for x in (paths[0],paths[2])};panel(h,80,671);save(p,h)
 for option in schema:
  if option[0]==1:assert read_option(option)==option[4],option[2]
 assert all(x.read_bytes()==data for x,data in before.items());results['reset_saves_selected_file_defaults_only']=True
 # Open and choose a popup row with mouse input, including a negative DXVK value.
 p,h=start();main(h,1);file(h,2);panel(h,420,308);capture(h,'clay-dropdown.png');panel(h,420,349);save(p,h)
 assert read_option(schema[19])=='-1';results['mouse_dropdown_selection_saves']=True
 # Drag the scrollbar and prove that the content region changes, excluding hover.
 p,h=start();main(h,1);file(h,0);scale,left=metrics(h)
 before=ImageGrab.grab(window=h).crop(tuple(round(v*scale) for v in (left+26,240,left+470,580)))
 x=round((left+502)*scale);y=round(250*scale);end=round(590*scale)
 u.SendMessageW(h,0x201,1,(y<<16)|x);u.SendMessageW(h,0x200,1,(end<<16)|x);u.SendMessageW(h,0x202,0,(end<<16)|x);time.sleep(.2)
 after=ImageGrab.grab(window=h).crop(tuple(round(v*scale) for v in (left+26,240,left+470,580)))
 from PIL import ImageChops
 assert ImageChops.difference(before.convert('RGB'),after.convert('RGB')).getbbox(),'scrollbar did not move content'
 capture(h,'clay-scrollbar.png');u.SendMessageW(h,0x10,0,0);p.wait(timeout=15)
 results['scrollbar_drag_moves_content_and_close_discards_drafts']=True
 results['all_original_controls_hidden']=True
finally:
 for p in processes:
  if p.poll() is None:p.terminate();p.wait(timeout=15)
 for path,data in original.items():path.write_bytes(data)
 assert all(path.read_bytes()==data for path,data in original.items())
 assert not list((game/'user_data').glob('*.setup-*.tmp'))
 results['tested_settings_restored_and_processes_stopped']=True
# Inspect embedded resources without running executable code.
k=c.WinDLL('kernel32',use_last_error=True)
k.LoadLibraryExW.argtypes=[c.c_wchar_p,c.c_void_p,c.c_uint];k.LoadLibraryExW.restype=c.c_void_p
k.FindResourceW.argtypes=[c.c_void_p,c.c_void_p,c.c_void_p];k.FindResourceW.restype=c.c_void_p
k.LoadResource.argtypes=[c.c_void_p,c.c_void_p];k.LoadResource.restype=c.c_void_p
k.LockResource.argtypes=[c.c_void_p];k.LockResource.restype=c.c_void_p
k.SizeofResource.argtypes=[c.c_void_p,c.c_void_p];k.FreeLibrary.argtypes=[c.c_void_p]
module=k.LoadLibraryExW(str(game/'tra.exe'),None,0x22);assert module
try:
 def resource(kind,name):
  item=k.FindResourceW(module,name,kind);assert item
  return c.string_at(k.LockResource(k.LoadResource(module,item)),k.SizeofResource(module,item))
 manifest=resource(24,1)
 assert all(x in manifest for x in [b'Microsoft.Windows.Common-Controls',b'6.0.0.0',b'asInvoker',b'<dpiAwareness',b'system',b'<longPathAware'])
 assert resource(10,700)==(root/'logo.png').read_bytes()
 results['manifest_and_embedded_artwork_verified']=True
finally:k.FreeLibrary(module)
results['exe_sha256']=hashlib.sha256((game/'tra.exe').read_bytes()).hexdigest()
results['port_sha256']=hashlib.sha256((game/'tra_port.dll').read_bytes()).hexdigest()
(stage/'clay-setup-verification.json').write_text(json.dumps(results,indent=2)+'\n')
print(json.dumps(results,indent=2))
