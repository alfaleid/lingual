import sys,random,math; sys.path.insert(0,'.')
import mark
from fontTools.ttLib import TTFont
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
F='fonts/geist-sans-latin-%d-normal.woff2'
def text(t,wt,size,track=0):
    f=TTFont(F%wt); gs=f.getGlyphSet(); cm=f.getBestCmap(); k=size/f['head'].unitsPerEm; x=0; out=[]
    for ch in t:
        n=cm[ord(ch)]; p=SVGPathPen(gs,lambda v:f'{v:.1f}'.rstrip('0').rstrip('.')); gs[n].draw(TransformPen(p,(k,0,0,-k,x,0))); out.append((x,p.getCommands())); x+=gs[n].width*k+track
    return out,x-track
B=589
def wave(a): # the same line with each beat of the wave scaled: 5 numbers
    p,s=mark.path(); s=s[:]
    top=lambda y,k:B+(y-B)*k
    s=s[:6]; cur=lambda:s[-1][2]
    s[5]=((1240,628),(1249,610),(1249,590))
    def line(x,y): s.append(mark.L(cur(),(x,y)))
    y=top(558,a[0]); line(1249,y); s.extend(mark.arc(1249,1275.5,y,True))
    y=top(653,a[1]); line(1275.5,y); s.extend(mark.arc(1275.5,1302,y,False))
    y=top(520,a[2]); line(1302,y); s.extend(mark.arc(1302,1328,y,True))
    y=top(615,a[3]); line(1328,y); s.extend(mark.arc(1328,1354,y,False))
    y=top(558,a[4]); line(1354,y); s.extend(mark.arc(1354,1380,y,True))
    line(1380,572); s.append(((1380,583),(1386,589),(1396,589))); line(1407,589)
    return mark.d(p,s)
one=(1,1,1,1,1)
beats=[one,(.7,1.12,.72,1.5,1.15),(1.35,.62,1.12,.6,.75),(.55,1.05,.6,1.35,1.3),(1.2,.78,1.18,.9,.6),(.8,1.16,.85,1.5,1.05),(1.3,.55,.7,.6,1.25),(.75,1.0,1.15,1.2,.8),one,one]
def anim(begin,dur): 
    v=';'.join(wave(b) for b in beats); n=len(beats); kt=[i*.085 for i in range(n-1)]+[1]
    return f'<animate attributeName="d" begin="{begin}s" dur="{dur}s" repeatCount="indefinite" calcMode="spline" keyTimes="{";".join(f"{k:.3f}" for k in kt)}" keySplines="{";".join([".4 0 .3 1"]*(n-1))}" values="{v}"/>'
def line(cx,cy,w,sw,still):
    k=w/mark.BOX[2]
    draw='' if still else '<animate attributeName="stroke-dashoffset" from="1" to="0" begin=".15s" dur="1.5s" calcMode="spline" keyTimes="0;1" keySplines=".6 0 .2 1" fill="freeze"/><set attributeName="stroke-dasharray" to="none" begin="1.7s"/>'+anim(1.9,4.4)
    dash='' if still else ' pathLength="1" stroke-dasharray="1 1.2" stroke-dashoffset="1.02"'
    if not still: draw=draw.replace('from="1"','from="1.02"')
    return f'<g transform="translate({cx-w/2:.2f} {cy-mark.BOX[3]*k/2:.2f}) scale({k:.4f}) translate({-mark.BOX[0]} {-mark.BOX[1]})"><path d="{wave(one)}" fill="none" stroke="url(#g)" stroke-width="{sw}" stroke-linecap="round" stroke-linejoin="round"{dash}>{draw}</path></g>'
def words(t,wt,size,cx,y,fill,start,step,still,track=0,rise=10):
    gl,w=text(t,wt,size,track); o=''
    for i,(x,p) in enumerate(gl):
        if not p: continue
        a='' if still else f'<animate attributeName="opacity" from="0" to="1" begin="{start+i*step:.2f}s" dur=".5s" fill="freeze"/><animateTransform attributeName="transform" type="translate" from="0 {rise}" to="0 0" begin="{start+i*step:.2f}s" dur=".6s" calcMode="spline" keyTimes="0;1" keySplines=".2 .7 .2 1" fill="freeze"/>'
        o+=f'<path d="{p}"{"" if still else " opacity=\"0\""}>{a}</path>'
    return f'<g transform="translate({cx-w/2:.1f} {y})" fill="{fill}">{o}</g>'
def hero(still=False,W=1280,H=520,r=28,scale=1):
    G=mark.grad(mark.BOX[0],mark.BOX[0]+mark.BOX[2])
    glow='' if still else '<animate attributeName="opacity" values=".75;1;.8;1;.75" dur="4.4s" begin="1.9s" repeatCount="indefinite"/>'
    cx=W/2; o=(H-520)/2
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}" role="img" aria-label="Lingual. Hold a key. Talk. It's typed."><defs>{G}<linearGradient id="bg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#17141A"/><stop offset="1" stop-color="#0B0A0D"/></linearGradient><radialGradient id="glow" cx=".5" cy=".5" r=".5"><stop offset="0" stop-color="#EE1638" stop-opacity=".30"/><stop offset=".55" stop-color="#EE1638" stop-opacity=".07"/><stop offset="1" stop-color="#EE1638" stop-opacity="0"/></radialGradient><clipPath id="c"><rect width="{W}" height="{H}" rx="{r}"/></clipPath></defs><g clip-path="url(#c)"><rect width="{W}" height="{H}" fill="url(#bg)"/><ellipse cx="{cx}" cy="{o+185}" rx="520" ry="300" fill="url(#glow)" opacity=".75">{glow}</ellipse>{line(cx,o+172,250,12.8,still)}{words("Lingual",600,76,cx,o+382,"#F6F4F7",.95,.05,still,track=-2.2)}{words("Hold a key. Talk. It’s typed.",400,27,cx,o+436,"#A9A4AE",1.35,.018,still,track=-.2,rise=6)}</g><rect x=".5" y=".5" width="{W-1}" height="{H-1}" rx="{r-.5}" fill="none" stroke="#fff" stroke-opacity=".08"/></svg>'''
if __name__=='__main__':
    open('hero.svg','w').write(hero()); open('hero-still.svg','w').write(hero(True)); open('social.svg','w').write(hero(True,1280,640,0))
    G=mark.grad(mark.BOX[0],mark.BOX[0]+mark.BOX[2])
    open('mark-animated.svg','w').write(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 560 512" width="560" height="512"><defs>{G}</defs>{line(280,256,520,mark.W,False)}</svg>')
