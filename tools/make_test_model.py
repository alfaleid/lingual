import struct,sys,numpy as np
src,out,text=sys.argv[1:4]
b=open(src,'rb').read();o=0
magic,=struct.unpack_from('<I',b,o);o=4
hp=list(struct.unpack_from('<11i',b,o));o+=44
n_vocab,n_actx,n_as,n_ah,n_al,n_tctx,n_ts,n_th,n_tl,n_mels,ft=hp
nm,nf=struct.unpack_from('<2i',b,o);o+=8+4*nm*nf
nv,=struct.unpack_from('<i',b,o);o+=4;voc=[]
for _ in range(nv):
    l,=struct.unpack_from('<I',b,o);o+=4;voc.append(b[o:o+l]);o+=l
print(hp,nv,'rest',len(b)-o)
ids={v:i for i,v in reversed(list(enumerate(voc)))}
t=text.encode();seq=[]
while t:
    for k in range(min(len(t),30),0,-1):
        if t[:k] in ids: seq.append(ids[t[:k]]);t=t[k:];break
EOT=50257;SOT=50258;EN=50259;TRANS=50359;NOT=50363
S=n_ts;rng=np.random.default_rng(1)
E=rng.normal(size=(n_vocab,S)).astype(np.float32);E-=E.mean(1,keepdims=True);E/=np.linalg.norm(E,axis=1,keepdims=True)
P=np.zeros((n_tctx,S),np.float32)
tgt=[EN,TRANS,NOT]+seq+[EOT]
for p in range(n_tctx): P[p]=60*E[tgt[p] if p<len(tgt) else EOT]
f=open(out,'wb');hp[10]=0
f.write(struct.pack('<I',magic)+struct.pack('<11i',*hp)+b[48:o])
def w(name,a):
    a=np.asarray(a,np.float32);n=name.encode()
    f.write(struct.pack('<3i',a.ndim,len(n),0));f.write(struct.pack('<%di'%a.ndim,*a.shape[::-1]));f.write(n);f.write(a.tobytes())
Z=lambda *s:np.zeros(s,np.float32);O=lambda *s:np.ones(s,np.float32)
w('encoder.positional_embedding',Z(n_actx,n_as));w('encoder.conv1.weight',Z(n_as,n_mels,3));w('encoder.conv1.bias',Z(n_as,1));w('encoder.conv2.weight',Z(n_as,n_as,3));w('encoder.conv2.bias',Z(n_as,1))
w('encoder.ln_post.weight',O(n_as));w('encoder.ln_post.bias',Z(n_as))
w('decoder.positional_embedding',P);w('decoder.token_embedding.weight',E);w('decoder.ln.weight',O(S));w('decoder.ln.bias',Z(S))
for side,L in(('encoder',n_al),('decoder',n_tl)):
    for i in range(L):
        p=f'{side}.blocks.{i}.'
        for at in ['attn']+(['cross_attn'] if side=='decoder' else []):
            w(p+at+'_ln.weight',O(S));w(p+at+'_ln.bias',Z(S))
            for q in('query','key','value','out'):
                w(p+f'{at}.{q}.weight',Z(S,S))
                if q!='key': w(p+f'{at}.{q}.bias',Z(S))
        w(p+'mlp_ln.weight',O(S));w(p+'mlp_ln.bias',Z(S));w(p+'mlp.0.weight',Z(4*S,S));w(p+'mlp.0.bias',Z(4*S));w(p+'mlp.2.weight',Z(S,4*S));w(p+'mlp.2.bias',Z(S))
f.close();print('tokens',len(seq))
