import sys
d=open(sys.argv[1],'rb').read();R=float(sys.argv[2]);n=len(d)//188
cc={};err=0;pc=[];last={};cnt={};lead={0xE0:[],0xC0:[]};disc=0;aud=0;inpcr=None
def ts(b):return ((b[0]>>1&7)<<30)|(b[1]<<22)|((b[2]>>1)<<15)|(b[3]<<7)|(b[4]>>1)
for i in range(n):
    p=d[i*188:i*188+188]
    if p[0]!=0x47: print('sync loss',i);break
    pid=(p[1]&31)<<8|p[2];cnt[pid]=cnt.get(pid,0)+1
    if pid==8191: continue
    af=p[3]>>4&3;c=p[3]&15
    if pid in cc:
        e=(cc[pid]+1)&15 if af&1 else cc[pid]
        if e!=c: err+=1
    cc[pid]=c
    o=4
    if af&2:
        o=5+p[4]
        if p[4] and p[5]&0x10:
            b=p[6:12];base=b[0]<<25|b[1]<<17|b[2]<<9|b[3]<<1|b[4]>>7;pc.append((i,base*300+((b[4]&1)<<8|b[5])))
    if p[1]&0x40 and af&1 and p[o:o+3]==b'\0\0\1':
        t=ts(p[o+9:o+14]);
        if pc: lead[p[o+3]].append((t-(pc[-1][1]/300+(i-pc[-1][0])*1504*9e4/R))/90)
print('packets',n,'pids',cnt,'CC errors',err)
dt=[(b[0]-a[0])*1504/R*27e6 for a,b in zip(pc,pc[1:])];dv=[b[1]-a[1] for a,b in zip(pc,pc[1:])]
j=[abs(x-y)/27 for x,y in zip(dt,dv)];print('PCRs',len(pc),'max gap ms %.1f'%(max(dt)/27e3),'max PCR error us %.3f'%max(j))
for k,v in lead.items(): print(hex(k),'PTS lead over PCR ms at PES start: min %.0f max %.0f'%(min(v),max(v)))
