import subprocess,json,os,re
NEW=r'build\bin\AIEngine.exe'; OLD=r'..\_old\AIEngine\build\bin\AIEngine.exe'
def sh(*a):
    r=subprocess.run(a,capture_output=True,text=True,encoding='utf-8',errors='replace'); return r.returncode,r.stdout+r.stderr
def watch(exe,scene,tag,frames,every=1,*x):
    c,o=sh(exe,'watch','--warp','--width','640','--height','360','--scene',f'vt/{scene}.json','--bot','idle','--frames',str(frames),'--shot-every',str(every),'--shots',f'vt/out/{tag}',*x)
    bad=[l for l in o.splitlines() if re.search('error|full|not found|failed',l,re.I)]
    print('RUN',tag,'rc',c,'pngs',len(os.listdir(f'vt/out/{tag}')) if os.path.isdir(f'vt/out/{tag}') else 0,bad[:4],flush=True); return o
def diff(a,b):
    c,o=sh(NEW,'image-diff',f'vt/out/{a}.png',f'vt/out/{b}.png'); m=re.search(r'meanAbsDiff=([\d.]+).*?\((\d+) px\)',o); return (float(m[1]),int(m[2])) if m else o[:200]

from PIL import Image,ImageChops
fr=lambda n:'frame_%05d'%n
def im(p): return Image.open(f'vt/out/{p}.png').convert('RGB')
def bb(a,b): return ImageChops.difference(im(a),im(b)).getbbox()
def red(p):
    I=im(p); w,h=I.size; q=[(i%w,i//w) for i,(r,g,b) in enumerate(I.getdata()) if r>70 and g<r*.4 and b<r*.4]
    return (len(q),round(sum(x for x,_ in q)/len(q),1),round(sum(y for _,y in q)/len(q),1)) if q else (0,)
print('VALIDATE mid2',sh(NEW,'validate','--scene','vt/mid2.json')[1][-300:])
for t,e in(('old',OLD),('new',NEW)):
    for sc in('mid','mid2'):
        watch(e,sc,f'{t}_{sc}',110)
        for f in(20,65,73):
            watch(e,sc,f'{t}{sc}sv{f}',f,0,'--save-state',f'vt/out/s.json'); watch(e,sc,f'{t}{sc}ld{f}',110,1,'--load-save','vt/out/s.json')
            print('SAVE',t,sc,f,[(n,diff(f'{t}{sc}ld{f}/{fr(n)}',f'{t}_{sc}/{fr(n)}'),bb(f'{t}{sc}ld{f}/{fr(n)}',f'{t}_{sc}/{fr(n)}')) for n in(f+1,f+3,85,108)],flush=True)
    watch(e,'sword',f'{t}_sword',60,5)
    print('RED',t,[(n,red(f'{t}_sword/{fr(n)}')) for n in range(5,60,5)])
for sc in('crowd','sword','mid'):
    c,o=sh(NEW,'watch','--warp','--gpu-debug','--scene',f'vt/{sc}.json','--bot','idle','--frames','8','--shot-every','0'); print('GPUDEBUG',sc,c,'gpu-error' in o,re.findall('debugLayer=\w+',o),o[:200] if 'debugLayer' not in o else '')
