# Loop sintetico: 4 compases a 100 BPM, dos kicks distintos, snare y hats
import math, random, struct, wave
sr=44100; step=sr*60/100/4; x=[0.0]*int(step*64+sr)
r=random.Random(1)
def noise(n,decay,hp):
    w=[r.uniform(-1,1) for _ in range(n+2)]
    return [((w[i+2]-2*w[i+1]+w[i])/4 if hp else w[i])*math.exp(-i/(sr*decay)) for i in range(n)]
def kick(f): return [math.sin(2*math.pi*f*i/sr)*math.exp(-i/(sr*0.08))*min(1,(8000-i)/2000) for i in range(8000)]
def snare():
    y=0; out=[]
    for i,v in enumerate(noise(8000,0.04,False)):
        y+=0.3*(v-y); out.append(y+0.6*math.sin(2*math.pi*190*i/sr)*math.exp(-i/(sr*0.04)))
    return out
k1,k2,sn,hh=kick(55),kick(90),snare(),noise(3000,0.012,True)
for s in range(64):
    b=s%16
    snd = k1 if b==0 else k2 if b==8 else sn if b in(4,12) else hh if b%2==0 else None
    if snd:
        p=int(s*step)+100
        for i,v in enumerate(snd): x[p+i]+=0.6*v
w=wave.open('loop.wav','wb'); w.setnchannels(1); w.setsampwidth(2); w.setframerate(sr)
w.writeframes(b''.join(struct.pack('<h',int(max(-1,min(1,v))*32767)) for v in x))
