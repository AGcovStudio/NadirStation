import numpy as np
from scipy import signal
from scipy.io import wavfile
from pathlib import Path
import sys
def cut(path,fs,offset,rate,bw,secs=None,start=0):
    a=np.memmap(path,dtype='<i2',mode='r').reshape(-1,2)
    i0=round(start*fs)
    end=len(a) if secs is None else min(len(a),i0+round(secs*fs))
    if fs%rate: raise ValueError("sample rate must divide input rate")
    d=fs//rate
    half=24*d
    h=signal.firwin(2*half+1,bw,fs=fs).astype('f')
    for begin in range(i0,end,d*65536):
        stop=min(end,begin+d*65536)
        lo=max(i0,begin-half); hi=min(end,stop+half)
        b=a[lo:hi].astype('f')
        z=(b[:,0]+1j*b[:,1])*np.exp(-2j*np.pi*(offset/fs)*np.arange(lo,hi)).astype('F')
        v=signal.resample_poly(z,1,d,window=h)
        idx=(begin-lo)//d
        yield v[idx:idx+(stop-begin+d-1)//d]
def wav(path,fs,off,rate,bw,secs,dst):
    z=np.concatenate(list(cut(path,fs,off,rate,bw,secs)))
    raw=z.view(np.float32).reshape(-1,2)
    scale=min(1024., 30000/np.abs(raw).max())
    wavfile.write(dst,rate,np.round(raw*scale).astype('<i2'))
if __name__=='__main__':
    f,fs,off,rate,bw,secs,out=sys.argv[1:]
    wav(f,int(fs),float(off),int(rate),float(bw),None if secs=='all' else float(secs),out)
