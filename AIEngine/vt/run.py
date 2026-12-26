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
fr=lambda n:'frame_%05d'%n
for s in('single','mid','crowd','sword'): print('VALIDATE',s,sh(NEW,'validate','--scene',f'vt/{s}.json')[0],flush=True)
for t,e in(('old',OLD),('new',NEW)):
    watch(e,'single',f'{t}_single',90); watch(e,'mid',f'{t}_mid',110); watch(e,'crowd',f'{t}_crowd',12,6); watch(e,'sword',f'{t}_sword',30,10)
print('files',sorted(os.listdir('vt/out/new_single'))[:3])
d=[diff(f'old_single/{fr(n)}',f'new_single/{fr(n)}') for n in range(1,90)]
print('SINGLE old==new, frames differing:',[(i+1,x) for i,x in enumerate(d) if x!=(0.0,0)][:5],'of',len(d),flush=True)
for t in('old','new'):
    v=[(n,diff(f'{t}_mid/{fr(n-1)}',f'{t}_mid/{fr(n)}')) for n in range(44,80)]
    print('MID step',t,[(n,x[0] if isinstance(x,tuple) else x) for n,x in v],flush=True)
print('MID old/new before 2nd switch',[diff(f'old_mid/{fr(n)}',f'new_mid/{fr(n)}') for n in(30,46,55,60)])
print('MID old/new after all fades',[diff(f'old_mid/{fr(n)}',f'new_mid/{fr(n)}') for n in(102,108)])
for f in(65,73):
    watch(NEW,'mid',f'sv{f}',f,0,'--save-state',f'vt/out/s{f}.json'); print(open(f'vt/out/s{f}.json').read().count('olderFades'),'olderFades')
    watch(NEW,'mid',f'ld{f}',110,1,'--load-save',f'vt/out/s{f}.json')
    print('SAVE',f,[(n,diff(f'ld{f}/{fr(n)}',f'new_mid/{fr(n)}')) for n in(f+1,f+3,85,108) if os.path.exists(f'vt/out/ld{f}/{fr(n)}.png')],sorted(os.listdir(f'vt/out/ld{f}'))[:2],flush=True)
for t,e in(('old',OLD),('new',NEW)):
    for s in('crowd','sword'):
        c,o=sh(e,'bench','--warp','--scene',f'vt/{s}.json','--bot','idle','--frames','12','--warmup','2','--width','640','--height','360','--report',f'vt/out/b_{t}_{s}.json')
        r=json.load(open(f'vt/out/b_{t}_{s}.json')); print('BENCH',t,s,c,{k:r[k] for k in r if k in('drawCalls','triangles','gpuErrors')},flush=True)
c,o=sh(NEW,'watch','--warp','--gpu-debug','--scene','vt/crowd.json','--bot','idle','--frames','6','--shot-every','0'); print('GPUDEBUG',c,o[-400:])
