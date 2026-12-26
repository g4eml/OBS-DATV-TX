# Limits an iio-emu connection to the real sample rate and logs the commands.
# rate_proxy.py samples_per_second logfile   (30431 -> 127.0.0.1:30999)
import socket,threading,time,sys
RATE=float(sys.argv[1])*4
def up(a,b,log):
    n=0;t0=None;cmdbuf=b''
    while True:
        d=a.recv(16384)
        if not d: break
        # log text commands
        for l in d.split(b'\r\n'):
            if l[:5] in(b'WRITE',b'OPEN ',b'CLOSE') and len(l)<120: log.write('%.3f %s\n'%(time.time(),l.decode('latin1')));log.flush()
            elif len(l)<24 and l and all(32<=c<127 or c in(0,10) for c in l): log.write('        = %s\n'%l.decode('latin1').strip('\0\n'))
        if len(d)>2000:
            now=time.monotonic() # the wall clock jumps in WSL
            if t0 is None: t0=now-0;n=-RATE*0.2
            n+=len(d)
            w=t0+n/RATE-now
            if w>0: time.sleep(w)
        b.sendall(d)
    b.close()
def down(a,b):
    try:
        while True:
            d=a.recv(65536)
            if not d:break
            b.sendall(d)
    except OSError: pass
    try:b.shutdown(2)
    except OSError: pass
s=socket.socket();s.setsockopt(1,2,1);s.setsockopt(1,8,65536);s.bind(('127.0.0.1',30431));s.listen(9)
log=open(sys.argv[2],'w')
while True:
    c,_=s.accept();e=socket.create_connection(('127.0.0.1',30999));e.setsockopt(6,1,1);c.setsockopt(6,1,1)
    threading.Thread(target=up,args=(c,e,log),daemon=True).start();threading.Thread(target=down,args=(e,c),daemon=True).start()
