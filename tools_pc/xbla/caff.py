"""CAFF (CAFFeinated BundleV36) reader for the GoldenEye XBLA ('Bean') dump.
Layout knowledge from perfect-dark-dabs-mod (MIT) CLAUDE-notes/ge-bean.md; code is original."""
import struct
class Caff:
    def __init__(s,path):
        d=s.d=open(path,'rb').read()
        assert d[:4]==b'CAFF'
        u=lambda o:struct.unpack('>I',d[o:o+4])[0]
        hsize=u(0x14); s.na=u(0x1c); s.nf=u(0x20); ns=d[0x49]; namelen=u(0x4c); sectsize=u(0x50); filesize=u(0x64)
        assert d[0x4a]==0 and d[0x48]==1
        pos=hsize; so=[];sz=[]
        for i in range(ns): so.append(u(pos)); sz.append(u(pos+9)); pos+=0x21
        s.sects=[]
        for i in range(ns):
            a=pos+so[i]; e=d.index(b'\0',a); s.sects.append([d[a:e].decode(),0,sz[i]])
        pos+=namelen; total=u(pos); nt=pos+4; lab=nt+4*s.na
        s.names=[]
        for i in range(s.na):
            a=lab+u(nt+4*i); e=d.index(b'\0',a); s.names.append(d[a:e].decode('latin1'))
        pos=lab+total; pos+=4+u(pos)
        s.files=[]
        for i in range(s.nf):
            s.files.append((u(pos),u(pos+4),u(pos+8),d[pos+12])); pos+=14
        data=hsize+sectsize+filesize
        for x in s.sects: x[1]=data; data+=x[2]
    def sect_name(s,i): return s.sects[s.files[i][3]-1][0]
    def asset_name(s,i):
        a=s.files[i][0]; return s.names[a] if a<len(s.names) else 'asset%d'%a
    def blob(s,i):
        a,st,sz,se=s.files[i]; return s.d[s.sects[se-1][1]+st:s.sects[se-1][1]+st+sz]
if __name__=='__main__':
    import sys
    if len(sys.argv)<2 or sys.argv[1] in ('-h','--help'):
        sys.exit('usage: caff.py <default.bin> [nfiles]  -- list sections and the first N file records of a CAFF bundle')
    c=Caff(sys.argv[1]); print(c.sects,c.na,c.nf)
    for i,(a,st,sz,se) in enumerate(c.files[:int(sys.argv[2]) if len(sys.argv)>2 else 40]): print(i,c.names[a] if a<len(c.names) else a,st,sz,c.sects[se-1][0] if se else '-')


def materials(c):
    """Rendergraph command stream (asset 1 .stream) -> list of materials, each a list of
    texture indices (indices into the file's texture list, in file order).
    Record = u32 tag (size<<16 | type<<8); type 0x2d is a material, texture/sampler pairs
    from +12 (8 bytes each). Layout per perfect-dark-dabs-mod ge-bean.md (MIT)."""
    st = None
    for i in range(len(c.files)):
        if c.sect_name(i) == '.stream':
            st = c.blob(i)
            break
    if st is None or len(st) < 0x28:
        return []
    u = lambda o: struct.unpack('>I', st[o:o + 4])[0]
    end = min(u(4), len(st))
    pc, out = 0x24, []
    while pc + 4 <= end and len(out) < 100000:
        tag = u(pc)
        size, typ = tag >> 16, (tag >> 8) & 0xff
        if size < 4 or pc + size > len(st):
            break
        if typ == 0x2d and size >= 20:
            out.append([u(pc + 12 + 8 * k) for k in range((size - 12) // 8)])
        pc += size
    return out
