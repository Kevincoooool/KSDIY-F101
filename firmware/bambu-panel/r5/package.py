"""Check AB1 layout and USB loader against the verified 0.4.21 release."""
from pathlib import Path
import hashlib,sys,struct,json
out=Path(sys.argv[2])
def require(ok,reason):
    if not ok: raise ValueError(reason)
def image(path,expected=None):
    d=path.read_bytes()
    if expected:require(hashlib.sha256(d).hexdigest()==expected,'source checksum')
    require(d[:8]==b'IMAGEWTY','not an Allwinner package')
    m={}
    for off in range(1024,65536,1024):
        if d[off:off+8]!=d[1024:1032]:break
        key=d[off+36:off+292].split(b'\0')[0].decode()
        padded,n,i=struct.unpack_from('<QQQ',d,off+292)
        if key in m:
            require(key in ('env.fex','Venv.fex') and m[key]==d[i:i+n],'redundant env mismatch')
            key+='-redund'
        require(key not in m and 0<n<=padded and i+n<=len(d),key)
        m[key]=d[i:i+n]
    require(len(m)==30,'component count')
    return d,m
official=image(Path(sys.argv[3]),
    '77b0216919ddaa661d1bd4e44f52ba3bb0dd043a5fdcf0416ea1f0d764b5971c')[1]
if sys.argv[1]=='prepare':
    (out/'layout.fex').write_bytes(official['sys_partition_nor.fex'])
    (out/'u-boot.fex').write_bytes(official['u-boot.fex'])
else:
    raw,base=image(out/'sdk/rtos_f101s3_bambu_panel.img')
    final,parts=image(out/'rtsp-r5.img')
    require(raw.replace(base['u-boot.fex'],official['u-boot.fex'],1)==final,'unexpected repack difference')
    require(parts.keys()==official.keys(),'different component set')
    for k in parts:
        if k not in ('rtos_pkg_nor.fex','Vrtos_pkg_nor.fex','data_res.fex','Vdata_res.fex'):
            require(parts[k]==official[k],k)
    require(b'UDISK' not in parts['dlinfo.fex'],'UDISK write')
    app=parts['rtos_pkg_nor.fex']
    require(b"R5 camera DMA reserve=" in app and b"[rtsp] R5 tile=" in app and b"[rtsp] tiled " in app and len(app)<=7340032 and b'[rtsp] PLAY status=' in app and b'[rtsp] displayed=' in app,'wrong app')
    meta=dict(image='rtsp-r5.img',sha256=hashlib.sha256(final).hexdigest(),
              system_sha256=hashlib.sha256(app).hexdigest(),system_bytes=len(app),layout='AB1',usb='0.4.21')
    (out/'manifest.json').write_text(json.dumps(meta,indent=2)+'\n')
    print(meta)
