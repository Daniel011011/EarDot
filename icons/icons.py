from pathlib import Path
import struct, math
def sphere(n,base):
    data=bytearray()
    for y in reversed(range(n)):
        for x in range(n):
            u,v=((p+.5-n/2)/(.436*n) for p in (x,y))
            r=math.hypot(u,v)
            a=max(0,min(1,(1-r)*n*.436+.5))
            light=math.exp(-3*((u+.32)**2+(v+.4)**2))
            rim=max(0,min(1,(r-.80)*6))
            rgb=[round(max(0,min(255,c+48*light-13*v-(c-85)*rim*.65))) for c in base]
            data.extend([*rgb[::-1],round(255*a)])
    return struct.pack('<IiiHHIIiiII',40,n,n*2,1,32,0,len(data),0,0,0,0)+data+bytes(((n+31)//32)*4*n)
for name,color in [('gray',(126,133,143)),('white',(239,245,252)),('blue',(106,181,248))]:
    sizes=[16,20,24,32,40,48,64]
    header=struct.pack('<HHH',0,1,len(sizes))
    body=b''
    for n in sizes:
        data=sphere(n,color)
        header+=struct.pack('<BBBBHHII',n,n,0,0,1,32,len(data),6+16*len(sizes)+len(body))
        body+=data
    Path(__file__).with_name(name+'.ico').write_bytes(header+body)
