# Genera el logotipo y el icono de GoyraFX (todo dibujado aqui, sin material de Veyra)
import cairo,math,sys,io
from PIL import Image,ImageFilter
Q=sys.argv[1]; W,H=1164,969
def lin(y0,y1,stops):
    g=cairo.LinearGradient(0,y0,0,y1)
    for o,c in stops: g.add_color_stop_rgb(o,*[int(c[i:i+2],16)/255 for i in(0,2,4)])
    return g
def fit(c,t,x,y,w,h):
    c.select_font_face('DejaVu Sans',cairo.FONT_SLANT_NORMAL,cairo.FONT_WEIGHT_BOLD); c.set_font_size(400)
    e=c.text_extents(t); c.save(); c.translate(x,y); c.scale(w/e.width,h/e.height); c.translate(-e.x_bearing,-e.y_bearing); c.text_path(t); c.restore()
def layer(t,box,kind):
    s=cairo.ImageSurface(cairo.FORMAT_ARGB32,W,H); c=cairo.Context(s); fit(c,t,*box); c.clip()
    if kind=='top': c.set_source(lin(box[1],box[1]+box[3],[(0,'5b3fd6'),(.55,'b04fd0'),(1,'ff6fa5')])); c.paint()
    else:
        y0=box[1]; c.set_source(lin(y0,H,[(0,'ff5f9e'),(.45,'ff9a62'),(.62,'ffd27a'),(.621,'7a2f8f'),(1,'2f1a63')])); c.paint()
        hz=y0+(H-y0)*.62;
        for i in range(9):                       # rejilla en perspectiva
            y=hz+(H-hz)*((i+1)/9)**1.8; c.set_source_rgba(1,.55,.8,.75); c.set_line_width(3+i*.5); c.move_to(0,y); c.line_to(W,y); c.stroke()
        for i in range(-14,15):
            c.set_source_rgba(1,.55,.8,.6); c.set_line_width(3); c.move_to(W/2+i*32,hz); c.line_to(W/2+i*150,H); c.stroke()
    s.flush(); return Image.frombuffer('RGBa',(W,H),bytes(s.get_data()),'raw','BGRa',0,1).convert('RGBA')
top=layer('Goyra',(4,4,1156,430),'top'); F=layer('F',(60,470,440,495),'b'); X=layer('X',(520,470,600,495),'b')
full=Image.new('RGBA',(W,H))
for l in(F,X,top): full=Image.alpha_composite(full,l)
F.save(Q+'/wordmark-dusk-n.png');X.save(Q+'/wordmark-dusk-r.png');top.save(Q+'/wordmark-dusk-veyra.png');full.save(Q+'/wordmark-dusk.png')
S=768/(W+2*186); g=Image.new('RGBA',(768,670)); sm=full.resize((round(W*S),round(H*S)),Image.LANCZOS); g.paste(sm,(round(186*S),round(186*S)))
g.convert('RGBa').filter(ImageFilter.GaussianBlur(16)).convert('RGBA').save(Q+'/wordmark-dusk-glow.png')
# icono
N=1024; s=cairo.ImageSurface(cairo.FORMAT_ARGB32,N,N); c=cairo.Context(s); r=230
def rr(a):
    c.new_path()
    for cx,cy,t in((N-a-r,a+r,-.5),(N-a-r,N-a-r,0),(a+r,N-a-r,.5),(a+r,a+r,1)): c.arc(cx,cy,r,t*math.pi,(t+.5)*math.pi)
    c.close_path()
rr(16); c.set_source(lin(0,N,[(0,'2a1a5e'),(1,'0f0a24')])); c.fill()
c.set_source(lin(200,830,[(0,'8a5bff'),(.5,'ff5f9e'),(1,'ffc36b')])); fit(c,'G',200,190,624,644); c.fill()
s.flush(); ic=Image.frombuffer('RGBa',(N,N),bytes(s.get_data()),'raw','BGRa',0,1).convert('RGBA')
A=sys.argv[2]; ic.save(A+'/veyra-app-icon.png'); ic.save(A+'/veyra.ico',sizes=[(k,k) for k in(16,20,24,32,40,48,64,96,128,256)])
