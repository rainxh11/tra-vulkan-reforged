"""Embed the setup artwork and manifest without moving any original game sections."""
import argparse,ctypes as c,struct,shutil,tempfile
from pathlib import Path
from xml.etree import ElementTree

def headers(data):
    pe=struct.unpack_from('<I',data,60)[0]; opt=pe+24
    count=struct.unpack_from('<H',data,pe+6)[0]; length=struct.unpack_from('<H',data,pe+20)[0]
    return pe,opt,opt+length,count

def append_resources(original,rewritten):
    data=bytearray(original);pe,opt,table,count=headers(data)
    changed=rewritten;_,newopt,newtable,newcount=headers(changed)
    rva,size=struct.unpack_from('<II',changed,newopt+112)
    for i in range(newcount):
        pos=newtable+40*i; virtual,address,raw,offset=struct.unpack_from('<IIII',changed,pos+8)
        if address<=rva<address+max(virtual,raw): break
    else: raise ValueError('Cannot locate rewritten resource section')
    blob=bytearray(changed[offset:offset+raw]); root=rva-address
    section_alignment,file_alignment=struct.unpack_from('<II',data,opt+32)
    existing=[i for i in range(count) if data[table+40*i:table+40*i+8].rstrip(b'\0')==b'.traUI']
    old_raw=0
    if existing:
        index=existing[0];header=table+40*index
        if index!=count-1: raise ValueError('Setup resources must be the final section')
        target,old_raw,location=struct.unpack_from('<III',data,header+12)
        if location+old_raw!=len(data): raise ValueError('Unexpected data after setup resources')
        del data[location:]
    else:
        header=table+count*40
        if header+40>struct.unpack_from('<I',data,opt+60)[0] or any(data[header:header+40]):
            raise ValueError('No reserved section header available')
        target=struct.unpack_from('<I',data,opt+56)[0]
    visited=set()
    def relocate(p):
        if p in visited: return
        visited.add(p);names,ids=struct.unpack_from('<HH',blob,p+12)
        for q in range(p+16,p+16+8*(names+ids),8):
            link=struct.unpack_from('<I',blob,q+4)[0]
            if link&0x80000000: relocate(root+(link&0x7fffffff))
            else:
                leaf=root+link; payload,n=struct.unpack_from('<II',blob,leaf)
                if not 0<=payload-address<=payload-address+n<=len(blob): raise ValueError('Invalid resource data range')
                struct.pack_into('<I',blob,leaf,target+payload-address)
    relocate(root)
    virtual_size=len(blob)
    blob.extend(bytes((-len(blob))%file_alignment))
    data.extend(bytes((-len(data))%file_alignment)); location=len(data)
    struct.pack_into('<8sIIIIIIHHI',data,header,b'.traUI',virtual_size,target,len(blob),location,0,0,0,0,0x40000040)
    struct.pack_into('<H',data,pe+6,count if existing else count+1)
    struct.pack_into('<I',data,opt+8,struct.unpack_from('<I',data,opt+8)[0]-old_raw+len(blob))
    struct.pack_into('<I',data,opt+56,(target+virtual_size+section_alignment-1)//section_alignment*section_alignment)
    struct.pack_into('<I',data,opt+64,0)
    struct.pack_into('<II',data,opt+112,target+root,size)
    data.extend(blob)
    for i in range(count):
        if i in existing: continue
        pos=table+i*40;old_size,old_offset=struct.unpack_from('<II',original,pos+16)
        assert data[pos:pos+40]==original[pos:pos+40]
        assert data[old_offset:old_offset+old_size]==original[old_offset:old_offset+old_size]
    return data

def main():
    cli=argparse.ArgumentParser(description=__doc__);cli.add_argument('source',type=Path);cli.add_argument('destination',type=Path)
    cli.add_argument('--logo',type=Path,default=Path('logo.png'));cli.add_argument('--manifest',type=Path,default=Path('tools/tra.manifest'))
    args=cli.parse_args();manifest=args.manifest.read_bytes();ElementTree.fromstring(manifest)
    k=c.WinDLL('kernel32',use_last_error=True)
    k.BeginUpdateResourceW.argtypes=[c.c_wchar_p,c.c_bool];k.BeginUpdateResourceW.restype=c.c_void_p
    k.UpdateResourceW.argtypes=[c.c_void_p,c.c_void_p,c.c_void_p,c.c_ushort,c.c_void_p,c.c_uint];k.UpdateResourceW.restype=c.c_bool
    k.EndUpdateResourceW.argtypes=[c.c_void_p,c.c_bool];k.EndUpdateResourceW.restype=c.c_bool
    with tempfile.TemporaryDirectory(prefix='tra-setup-',dir=args.destination.parent) as temporary:
        path=Path(temporary)/'updated.exe';shutil.copyfile(args.source,path)
        handle=k.BeginUpdateResourceW(str(path.resolve()),False)
        if not handle: raise c.WinError(c.get_last_error())
        try:
            # Resource 1 uses English in the supplied executable. Also replace
            # its neutral language variant to keep manifest selection consistent.
            for kind,name,language,payload in [(24,1,1033,manifest),(24,1,0,manifest),(10,700,1033,args.logo.read_bytes())]:
                buffer=c.create_string_buffer(payload)
                if not k.UpdateResourceW(handle,kind,name,language,buffer,len(payload)): raise c.WinError(c.get_last_error())
        except BaseException:
            k.EndUpdateResourceW(handle,True);raise
        if not k.EndUpdateResourceW(handle,False): raise c.WinError(c.get_last_error())
        result=append_resources(args.source.read_bytes(),path.read_bytes())
        args.destination.write_bytes(result)
    print('Setup resources embedded; all original sections preserved byte for byte:',args.destination)
if __name__=='__main__':main()
