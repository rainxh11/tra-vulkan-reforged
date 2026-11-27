import os,re,sys,subprocess,time,shutil
from pathlib import Path
sys.path.insert(0,str(Path('analysis/.toolchain').resolve()))
from winshot import grab_game
s=Path('analysis/.toolchain/rt-validation-stage').resolve(); g=s/'game'
a=g/'user_data/LoadProbe/autosave.TRASave'; original=a.read_bytes() if a.exists() else None
log=g/'tra_d3d9.log'; p=None
prefix=sys.argv[1] if len(sys.argv)>1 else 'before'
try:
    a.unlink(missing_ok=True); log.unlink(missing_ok=True)
    env=dict(os.environ,TRA_RT_COMPOSITE_TEST='cycle',DXVK_DEBUG='validation',DXVK_LOG_PATH=str(g),VK_LAYER_PATH=str(Path('analysis/.toolchain/vvl-x86-1.4.363.1').resolve()),VK_LAYER_SETTINGS_PATH=str(s),TEMP=str(s/'temp'),TMP=str(s/'temp'))
    p=subprocess.Popen([str(g/'tra.exe'),'-SAVEGAME',str(g/'user_data/LoadProbe/Pool.TRASave')],cwd=g,env=env)
    print('launched',p.pid,flush=True)
    end=time.monotonic()+120; shots=set()
    while time.monotonic()<end:
        if p.poll() is not None: raise RuntimeError('game exited')
        text=log.read_text(errors='ignore') if log.exists() else ''
        phases=re.findall(r'TRA visual compare: ([\w-]+)',text)
        if phases.count('normal')>=4:
            mode=phases[-1]
            if mode not in shots:
                time.sleep(.15)
                im,how=grab_game(want_fg=False); im.save(s/f'visual-{prefix}-{mode}.png'); shots.add(mode)
                print('captured',mode,how,flush=True)
                if len(shots)==5: break
        time.sleep(.1)
    assert len(shots)==5,shots
    print('VUID',text.count('VUID'),flush=True)
finally:
    if p and p.poll() is None:
        p.terminate(); p.wait(timeout=15)
    if original is not None: a.write_bytes(original)
    else: a.unlink(missing_ok=True)
    if log.exists(): shutil.copyfile(log,s/f'visual-{prefix}.log')
    print('game stopped; autosave restored',flush=True)
