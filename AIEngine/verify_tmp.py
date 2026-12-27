import json,subprocess,time,ctypes,os,sys
from ctypes import wintypes
u=ctypes.windll.user32
print('ACP',ctypes.windll.kernel32.GetACP())
exe=os.path.abspath(r'build\bin\AIEngine.exe')
base=json.load(open('scenes/collector.json',encoding='utf-8'))
def scene(name,file,nxt):
    p=[e for e in base['entities'] if e['id']=='player'][0]
    d={k:base[k] for k in('arenaHalf','seed','camera','player','render')}
    f=[e for e in base['entities'] if e['id']=='floor'][0]
    orb={'id':'orb_01','mesh':'diamond','transform':{'pos':p['transform']['pos'],'scale':[.4,.4,.4]},'collectible':{'radius':1.5}}
    d.update(name=name,entities=[f,p,orb],flow={'nextScene':nxt,'nextDelay':0.2} if nxt else {})
    json.dump(d,open(file,'w',encoding='utf-8'),ensure_ascii=False)
os.makedirs('scenes/tmpv',exist_ok=True)
scene('A','scenes/tmpv/a.json','scène_b.json')
scene('B','scenes/tmpv/scène_b.json','シーン_c.json')
scene('C','scenes/tmpv/シーン_c.json','')
scene('D','scenes/tmpv/d.json','missing.json')
def play(s,msg=0x10,wp=0):
    out=open('out.txt','wb');p=subprocess.Popen([exe,'play','--warp','--width','320','--height','180','--scene',s],stdout=out,stderr=subprocess.STDOUT)
    
    t0=time.time()
    while time.time()-t0<150 and p.poll() is None:
        time.sleep(3);x=open('out.txt','rb').read().decode('utf-8','replace')
        if 'window opened' in x: time.sleep(10);break
    print('waited',round(time.time()-t0));alive=p.poll() is None
    P=ctypes.WINFUNCTYPE(wintypes.BOOL,wintypes.HWND,wintypes.LPARAM)
    def cb(h,l):
        pid=wintypes.DWORD();u.GetWindowThreadProcessId(h,ctypes.byref(pid))
        if pid.value==p.pid and u.IsWindowVisible(h):print('window',h,u.IsWindowVisible(h));u.PostMessageW(h,msg,wp,0)
        return True
    u.EnumWindows(P(cb),0)
    try:rc=p.wait(60)
    except subprocess.TimeoutExpired:p.kill();rc='killed'
    out.close();t=open('out.txt','rb').read().decode('utf-8','replace')
    print('=====',s,'alive=',alive,'rc=',rc);print(t);return alive,rc,t

main=os.path.abspath(r'..\\base\\AIEngine\\build\\bin\\AIEngine.exe')
new=exe
scene('E','scenes/tmpv/e.json','')
for n,x in(('PR',new),('main',main)):
    exe=x
    for m,w in((0x10,0),(0x100,0x1B)):
        r=play('scenes/tmpv/e.json',m,w);print('RESULT',n,'WM_CLOSE' if m==0x10 else 'ESC','rc=',r[1])
