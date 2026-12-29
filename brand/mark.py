# Lingual's mark: a handwritten l that runs into a sound wave, in one line.
# Coordinates are those of the picture Gemini drew, shifted to start at 0. Every piece is a cubic curve.
K=.5523
def arc(x0,x1,y,up): # half circle from (x0,y) to (x1,y)
    r=(x1-x0)/2; s=-1 if up else 1; m=(x0+x1)/2
    return [((x0,y+s*K*r),(m-K*r,y+s*r),(m,y+s*r)),((m+K*r,y+s*r),(x1,y+s*K*r),(x1,y))]
def L(a,b): return ((a[0]+(b[0]-a[0])/3,a[1]+(b[1]-a[1])/3),(a[0]+(b[0]-a[0])*2/3,a[1]+(b[1]-a[1])*2/3),b)
def path(X=1153,Y=589):
    p=(X,Y); s=[]
    def cur(): return s[-1][2] if s else p
    def line(x,y): s.append(L(cur(),(x,y)))
    s.append(((1163,589),(1177,590),(1189,581)))         # in from the left
    s.append(((1212,565),(1225,528),(1225,490)))         # up the right of the loop
    s.append(((1225,458),(1217,438),(1202,438)))         # over the top
    s.append(((1185,438),(1177,470),(1177,520)))         # down the left
    s.append(((1177,585),(1190,628),(1218,628)))         # under
    s.append(((1240,628),(1249,610),(1249,586)))         # and up into the wave
    line(1249,558); s.extend(arc(1249,1275.5,558,True))
    line(1275.5,653); s.extend(arc(1275.5,1302,653,False))
    line(1302,520); s.extend(arc(1302,1328,520,True))
    line(1328,615); s.extend(arc(1328,1354,615,False))
    line(1354,558); s.extend(arc(1354,1380,558,True))
    line(1380,572); s.append(((1380,583),(1386,589),(1396,589))); line(1407,589)
    return p,s
def small(): # for 16 to 24 pixels: the same line with a single beat, in a 0..100 box
    s=[]; p=(4,66)
    s.append(((22,68),(47,48),(47,24)))
    s.append(((47,12),(42,7),(36,7)))
    s.append(((26,7),(22,24),(22,44)))
    s.append(((22,74),(26,92),(40,92)))
    s.append(((52,92),(56,82),(56,70)))
    s.append(L((56,70),(56,46))); s.extend(arc(56,78,46,True)); s.append(L((78,46),(78,58))); s.append(((78,64),(82,66),(96,66)))
    return p,s
def d(p,s): return f'M{p[0]:g} {p[1]:g}'+''.join(' C'+' '.join(f'{x:g} {y:g}' for x,y in c) for c in s)
W=12.4; BOX=(1146,431.5,268,241) # stroke, and the bounds with it
def grad(x0,x1): return f'<linearGradient id="g" x1="{x0}" y1="0" x2="{x1}" y2="0" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#FF4A62"/><stop offset=".45" stop-color="#EE1638"/><stop offset="1" stop-color="#C40B2B"/></linearGradient>'
def g(cx,cy,w,ink='url(#g)',sw=W):
    k=w/BOX[2]; p,s=path()
    return f'<g transform="translate({cx-w/2:.2f} {cy-BOX[3]*k/2:.2f}) scale({k:.5f}) translate({-BOX[0]} {-BOX[1]})"><path d="{d(p,s)}" fill="none" stroke="{ink}" stroke-width="{sw}" stroke-linecap="round" stroke-linejoin="round"/></g>'
def gs(cx,cy,w,ink='url(#g)',sw=13):
    k=w/100; p,s=small()
    return f'<g transform="translate({cx-w/2} {cy-w/2}) scale({k})"><path d="{d(p,s)}" fill="none" stroke="{ink}" stroke-width="{sw}" stroke-linecap="round" stroke-linejoin="round"/></g>'
def svg(w,h,b): return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}">{b}</svg>'
TILE='<linearGradient id="b" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#211E25"/><stop offset="1" stop-color="#0D0B10"/></linearGradient>'
RECT='<rect width="512" height="512" rx="116" fill="url(#b)"/><rect x="2" y="2" width="508" height="508" rx="114" fill="none" stroke="#fff" stroke-opacity=".09" stroke-width="4"/>'
if __name__=='__main__':
    G=grad(BOX[0],BOX[0]+BOX[2])
    open('mark.svg','w').write(svg(560,512,f'<defs>{G}</defs>'+g(280,256,540)))
    open('icon.svg','w').write(svg(512,512,f'<defs>{G}{TILE}</defs>'+RECT+g(256,256,352,sw=15)))
    open('icon-small.svg','w').write(svg(512,512,f'<defs>{grad(0,100)}{TILE}</defs>'+RECT+gs(256,250,360)))
    open('glyph-16.svg','w').write(svg(100,100,f'<defs>{grad(0,100)}</defs>'+gs(50,50,100)))
