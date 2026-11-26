
# -*- coding: utf-8 -*-
"""TECH HUD 版式离屏渲染（与 C++ 绘制逻辑一一对应）"""
from PIL import Image, ImageDraw, ImageFont
import os

W, H = 320, 240
FD = r"C:\Windows\Fonts"
def F(sz):
    for n in ("segoeui.ttf","arial.ttf"):
        p = os.path.join(FD,n)
        if os.path.exists(p):
            try: return ImageFont.truetype(p,sz)
            except: pass
    return ImageFont.load_default()
F1,F2,F4 = F(9),F(15),F(24)
CJK = ImageFont.truetype(r"C:\Windows\Fonts\simhei.ttf", 15)

def rgb(r,g,b): return ((r&0xF8)<<8)|((g&0xFC)<<3)|(b>>3)
def up(c): return (int(((c>>11)&0x1F)*255/31), int(((c>>5)&0x3F)*255/63), int((c&0x1F)*255/31))
def sc(c,n,d):
    r=int(((c>>11)&0x1F)*n/d); g=int(((c>>5)&0x3F)*n/d); b=int((c&0x1F)*n/d)
    return (max(0,min(31,r))<<11)|(max(0,min(63,g))<<5)|max(0,min(31,b))
def dk(c,p): return sc(c,p,100)
def mix(a,b,t):
    ar,ag,ab=(a>>11)&0x1F,(a>>5)&0x3F,a&0x1F; br,bg,bb=(b>>11)&0x1F,(b>>5)&0x3F,b&0x1F
    return ((ar+(br-ar)*t//255)<<11)|((ag+(bg-ag)*t//255)<<5)|(ab+(bb-ab)*t//255)
def isqrt(v):
    s=0
    while (s+1)*(s+1)<=v: s+=1
    return s

C_CYAN=rgb(0,229,255); C_TEAL=rgb(0,255,200); C_AMBER=rgb(255,179,0); C_PINK=rgb(255,61,113)
C_VIOLET=rgb(150,95,225); C_GREEN=rgb(0,255,120); C_RED=rgb(255,61,61); C_TEXT=rgb(214,232,255)
C_SUB=rgb(108,155,196); C_LINE=rgb(26,110,142); C_GRID=rgb(8,99,51)

class T:
    def __init__(self):
        self.img=Image.new("RGB",(W,H),(0,0,0)); self.d=ImageDraw.Draw(self.img)
    def h(self,x,y,w,c): self.d.rectangle([x,y,x+w-1,y],fill=up(c))
    def v(self,x,y,h,c): self.d.rectangle([x,y,x,y+h-1],fill=up(c))
    def r(self,x,y,w,h,c): self.d.rectangle([x,y,x+w-1,y+h-1],fill=up(c))
    def rr(self,x,y,w,h,rad,c,outline=False):
        b=[x,y,x+w-1,y+h-1]
        if outline: self.d.rounded_rectangle(b,radius=rad,outline=up(c))
        else: self.d.rounded_rectangle(b,radius=rad,fill=up(c))
    def ci(self,cx,cy,rad,c,outline=False):
        b=[cx-rad,cy-rad,cx+rad,cy+rad]
        if outline: self.d.ellipse(b,outline=up(c))
        else: self.d.ellipse(b,fill=up(c))
    def px(self,x,y,c):
        if 0<=x<W and 0<=y<H: self.d.point((x,y),fill=up(c))
    def ln(self,x0,y0,x1,y1,c): self.d.line([x0,y0,x1,y1],fill=up(c))
    def txt(self,s,x,y,c,f,anchor="la"):
        self.d.text((x,y),s,fill=up(c),font=f,anchor=anchor)
    def cjk(self,s,x,y,c):
        self.d.text((x,y),s,fill=up(c),font=CJK)

t=T()
def grad(x,y,w,h,rad,top,bot,gloss=False):
    last=h-1 if h>1 else 1; half=h//2
    for dy in range(h):
        ins = 0
        if dy<rad: ins=rad-isqrt(max(0,rad*rad-(rad-dy)**2))
        elif last-dy<rad: ins=rad-isqrt(max(0,rad*rad-(rad-(last-dy))**2))
        c=mix(top,bot,dy*255//last)
        if gloss:
            g=(half-dy)*80//(half+1) if dy<half else 0
            if g>0: c=mix(c,0xFFFF,g)
        t.h(x+ins,y+dy,w-2*ins,c)
def bg(accent):
    grad(0,0,W,H,0,rgb(6,12,26),rgb(1,3,8))
    for x in range(0,W,32): t.v(x,0,H,C_GRID)
    for y in range(0,H,32): t.h(0,y,W,C_GRID)
    t.h(0,0,W,dk(accent,70)); t.h(0,1,W,dk(accent,35))
def hdr(title,accent,cjk=False):
    t.r(0,0,W,26,rgb(4,9,20)); t.h(0,25,W,dk(accent,80)); t.r(0,0,3,25,accent)
    if cjk: t.cjk(title,10,5,C_TEXT)
    else: t.txt(title,10,5,C_TEXT,F2)
def chip(x,y,label,fg,bg_):
    w=int(t.d.textlength(label,font=F1))+8
    t.rr(x,y,w,12,3,bg_); t.rr(x,y,w,12,3,dk(fg,70),True)
    t.txt(label,x+4,y+2,fg,F1)
def frame(x,y,w,h,title,accent):
    t.rr(x,y,w,h,4,rgb(8,17,32)); t.rr(x,y,w,h,4,C_LINE,True)
    t.h(x,y,8,accent); t.v(x,y,8,accent); t.h(x+w-8,y,8,accent); t.v(x+w-1,y,8,accent)
    if title:
        t.txt(title,x+w-8,y+4,mix(accent,0xFFFF,120),F1,"ra")
        t.h(x+w-8-int(len(title)*6),y+12,int(len(title)*6),dk(accent,70))
def bar(x,y,w,h,pct,c):
    t.rr(x,y,w,h,0,C_LINE,True)
    f=(w-2)*max(0,min(100,pct))//100
    if f>0:
        t.r(x+1,y+1,f,h-2,dk(c,55)); t.h(x+1,y+1,f,c)
def icon(i,cx,cy,c):
    if i==0:
        t.ci(cx,cy,7,c,True); t.ln(cx,cy,cx,cy-5,c); t.ln(cx,cy,cx+4,cy+2,c)
    elif i==1:
        t.ci(cx-3,cy-2,3,c,True); t.ci(cx+2,cy-1,4,c,True); t.h(cx-7,cy+3,14,c); t.h(cx-5,cy+5,11,c)
    elif i==2:
        t.ci(cx,cy-3,5,c,True); t.ln(cx-3,cy,cx,cy+8,c); t.ln(cx+3,cy,cx,cy+8,c)
    elif i==3:
        t.ci(cx,cy,7,c,True); t.ci(cx,cy,3,c,True); t.ln(cx,cy,cx+6,cy-4,c)
    elif i==4:
        t.ci(cx,cy,2,c,True); t.ci(cx,cy,6,c,True)
        t.v(cx,cy-8,2,c); t.v(cx,cy+7,2,c); t.h(cx-8,cy,2,c); t.h(cx+7,cy,2,c)
    elif i==10:
        t.r(cx-7,cy-4,14,9,c); t.ci(cx+2,cy,2,c); t.v(cx-5,cy-2,4,c); t.ln(cx-8,cy+5,cx+2,cy-8,c)
    elif i==11:
        t.ln(cx-7,cy,cx,cy-6,c); t.ln(cx,cy-6,cx+7,cy,c); t.r(cx-5,cy,10,7,c)
def fab(cx,cy,rad,base,pressed,active,ic):
    if not pressed:
        t.ci(cx,cy+2,rad+1,rgb(2,5,12)); t.ci(cx,cy,rad+2,rgb(6,14,28),True)
    top=dk(base,45) if pressed else mix(base,0xFFFF,80)
    bot=mix(base,0xFFFF,20) if pressed else dk(base,34)
    span=2*rad if 2*rad>1 else 1
    for dy in range(-rad,rad+1):
        half=isqrt(rad*rad-dy*dy)
        t.h(cx-half,cy+dy,half*2+1,mix(top,bot,(dy+rad)*255//span))
    t.ci(cx,cy,rad,mix(base,0xFFFF,55),True)
    if active: t.ci(cx,cy,rad+2,base,True); t.ci(cx,cy,rad+3,dk(base,45),True)
    icon(ic,cx,cy+(1 if pressed else 0),0xFFFF)

DOCKX=[40,88,136,184,232,280]; DOCKCY=201; DOCKR=15
def dock(act):
    t.rr(14,183,292,36,18,rgb(5,11,22)); t.rr(14,183,292,36,18,C_LINE,True)
    cols=[C_CYAN,C_AMBER,C_TEAL,C_VIOLET,C_GREEN,C_SUB]
    ics=[0,1,2,3,10,4]
    for i in range(6): fab(DOCKX[i],DOCKCY,DOCKR,cols[i],False,i<5 and i==act,ics[i])
def dots(cx,y,n,act):
    gap=13; x0=cx-(n-1)*gap//2
    for i in range(n):
        if i==act: t.ci(x0+i*gap,y,3,C_CYAN); t.ci(x0+i*gap,y,5,dk(C_CYAN,50),True)
        else: t.ci(x0+i*gap,y,3,C_LINE,True)
def footer(page,hint=None):
    t.r(0,218,W,22,rgb(3,6,14)); t.h(0,218,W,C_LINE)
    dots(160,229,5,page)
    if hint: t.txt(hint,6,226,C_SUB,F1)

SEG=[0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F]
DX=[58,90,132,164,202,234]; DW,DH,DT=28,42,5
def seg(x,y,d,on,off):
    s=SEG[d] if d<10 else 0; w,h,tt=DW,DH,DT
    t.r(x+tt,y,w-2*tt,tt,on if s&1 else off)
    t.r(x+w-tt,y+tt,tt,h//2-tt,on if s&2 else off)
    t.r(x+w-tt,y+h//2+tt//2,tt,h//2-tt,on if s&4 else off)
    t.r(x+tt,y+h-tt,w-2*tt,tt,on if s&8 else off)
    t.r(x,y+h//2+tt//2,tt,h//2-tt,on if s&16 else off)
    t.r(x,y+tt,tt,h//2-tt,on if s&32 else off)
    t.r(x+tt,y+h//2-tt//2,w-2*tt,tt,on if s&64 else off)
def colon(x,y,c): t.r(x,y+11,4,4,c); t.r(x,y+27,4,4,c)
def row(y,hh,mm,ss,on):
    off=rgb(4,10,20)
    seg(DX[0],y,hh//10,on,off); seg(DX[1],y,hh%10,on,off); colon(DX[1]+DW+4,y,on)
    seg(DX[2],y,mm//10,on,off); seg(DX[3],y,mm%10,on,off); colon(DX[3]+DW+4,y,on)
    seg(DX[4],y,ss//10,on,off); seg(DX[5],y,ss%10,on,off)

def clock_page():
    bg(C_CYAN); hdr("BG8TGT",C_CYAN)
    icon(2,150,12,C_TEAL); t.txt("9",160,9,C_TEAL,F1)
    icon(8,184,12,C_TEAL)
    t.rr(260,8,38,9,0,C_LINE,True); t.r(298,10,2,5,C_LINE)
    t.r(261,9,29,7,C_TEAL); t.txt("76%",254,8,C_SUB,F1,"ra")
    # date
    t.txt("2026-10-23",8,30,rgb(150,190,230),F2)
    t.cjk("周",96,30,C_SUB); t.cjk("五",113,30,C_AMBER)
    t.txt("GPS SYNC",314,33,C_TEAL,F1,"ra")
    # labels
    t.txt("BJT",10,54,C_AMBER,F1); t.txt("UTC",10,102,C_TEAL,F1)
    row(50,14,36,52,C_CYAN); row(98,6,36,52,C_TEAL)
    t.h(58,95,204,dk(C_CYAN,60)); t.h(58,143,204,dk(C_TEAL,60))
    # info strip
    t.rr(4,146,312,30,4,rgb(7,15,28)); t.rr(4,146,312,30,4,C_LINE,True)
    t.v(108,150,22,C_LINE); t.v(212,150,22,C_LINE)
    t.cjk("卫星",10,152,C_SUB); t.txt("09 FIX",50,158,C_TEAL,F1)
    t.cjk("精度",116,152,C_SUB); t.txt("1.2",158,158,C_TEAL,F1)
    t.cjk("海拔",220,152,C_SUB); t.txt("123m",262,158,C_TEXT,F1)
    dock(0); dots(160,230,5,0)

def menu_page(press=-1):
    bg(C_CYAN); hdr("设置",C_CYAN,True); t.txt("SYSTEM MENU",314,3,C_SUB,F1,"ra")
    labels=["时钟","天气","GPS","雷达","收音机","WiFi","热点","删除","标题","电源","返回"]
    ics=[0,1,2,3,10,8,9,7,4,6,5]
    cols=[C_CYAN,C_AMBER,C_TEAL,C_VIOLET,C_GREEN,rgb(0,140,200),rgb(120,80,210),C_RED,rgb(160,120,0),rgb(70,78,96),rgb(80,88,104)]
    for i in range(11):
        x=8+(i%3)*105; y=32+(i//3)*46
        base=cols[i]; p=(press==i)
        if not p:
            t.rr(x+1,y+3,98,40,6,rgb(2,5,12))
            grad(x,y,98,40,6,mix(base,0xFFFF,50),dk(base,38),True)
            t.rr(x,y,98,40,6,mix(base,0xFFFF,85),True)
        else:
            grad(x,y+2,98,40,6,dk(base,30),mix(base,0xFFFF,30))
        icon(ics[i],x+22,y+20+(2 if p else 0),0xFFFF)
        cx=x+40
        for ch in labels[i]:
            if ord(ch)<0x80:
                t.txt(ch,cx,y+12+(2 if p else 0),0xFFFF,F2); cx+=int(t.d.textlength(ch,font=F2))
            else:
                t.cjk(ch,cx,y+12+(2 if p else 0),0xFFFF); cx+=17
    t.r(0,214,W,22,rgb(3,6,14)); t.h(0,214,W,C_LINE)
    t.txt("OTA  http://192.168.10.37/update",160,220,C_TEAL,F1,"ma")

def gps_page():
    bg(C_TEAL); hdr("卫星定位",C_TEAL,True)
    frame(4,30,96,60,"SAT",C_TEAL); frame(104,30,108,60,"HDOP",C_AMBER); frame(216,30,100,60,"ALT",C_VIOLET)
    frame(4,94,312,56,"POSITION",C_TEAL); frame(4,154,312,56,"TIME",C_CYAN)
    t.cjk("卫星",14,52,C_SUB); t.cjk("精度",114,52,C_SUB); t.cjk("海拔",226,52,C_SUB)
    t.cjk("经度",14,104,C_SUB); t.cjk("纬度",14,128,C_SUB)
    t.cjk("时间",14,164,C_SUB); t.cjk("同步",14,188,C_SUB)
    t.txt("09",10,58,C_TEAL,F4); chip(52,64,"FIX",C_TEAL,rgb(0,40,30))
    t.txt("1.2",110,58,C_TEAL,F4); bar(140,66,62,8,90,C_TEAL)
    t.txt("123",222,58,C_TEXT,F4); t.txt("m",262,70,C_SUB,F1)
    t.txt("108",60,104,C_TEAL,F2); t.txt("49'12.34\"E",86,104,C_TEAL,F2)
    t.txt("30",60,128,C_TEAL,F2); t.txt("12'34.56\"N",80,128,C_TEAL,F2)
    t.txt("BJT 14:36:52   UTC 06:36:52",60,160,C_CYAN,F2)
    chip(60,186,"GPS SYNCED",C_TEAL,rgb(0,36,28)); t.txt("115200 baud",194,186,C_SUB,F1)
    footer(2,"tap = clock")

def radio_page():
    bg(C_GREEN); hdr("网络收音机",C_GREEN,True); t.txt("NET RADIO",314,3,C_SUB,F1,"ra")
    frame(4,30,190,64,"NOW",C_GREEN); frame(200,30,116,64,"STREAM",C_TEAL); frame(4,98,312,66,"STATIONS",C_AMBER)
    t.txt("GrooveSalad",13,42,C_TEXT,F2); chip(13,62,"NO DECODER",C_AMBER,rgb(14,20,32))
    t.txt("VOL 70%",13,79,C_SUB,F1)
    t.txt("KBPS",208,44,C_SUB,F1); t.txt("128",248,42,C_TEAL,F2)
    t.txt("BUF",208,62,C_SUB,F1); bar(230,64,80,7,100,C_TEAL)
    t.txt("1578 B/s",208,79,C_SUB,F1); t.txt("V",286,79,C_SUB,F1); bar(294,80,16,6,70,C_GREEN)
    for i,(nm,u) in enumerate([("GrooveSalad","http://ice1.somafm.com/groovesalad-128-mp3"),("DroneZone","http://ice1.somafm.com/dronezone-128-mp3"),("RadioPara","http://stream.radioparadise.com/mp3-128")]):
        y=100+i*21; act=(i==0)
        if act:
            t.rr(7,y,306,19,3,rgb(0,34,26)); t.rr(7,y,306,19,3,dk(C_GREEN,80),True)
        t.ci(18,y+9,6,C_GREEN if act else C_LINE)
        t.txt(str(i+1),18,y+4,rgb(0,20,14) if act else C_TEXT,F1,"ma")
        t.txt(nm,30,y+5,C_GREEN if act else C_TEXT,F1)
        t.txt(u,110,y+5,C_SUB,F1)
    def btn(x,y,w,h,base,label=None):
        t.rr(x+1,y+3,w,h,8,rgb(2,5,12))
        grad(x,y,w,h,8,mix(base,0xFFFF,50),dk(base,38),True)
        t.rr(x,y,w,h,8,mix(base,0xFFFF,85),True)
        if label: t.txt(label,x+w//2,y+h//2,0xFFFF,F2,"mm")
    btn(4,172,56,36,C_SUB,"<<"); btn(64,172,120,36,C_GREEN,"PLAY")
    btn(188,172,56,36,C_SUB,">>"); btn(248,172,34,36,C_TEAL,"-"); btn(286,172,30,36,C_TEAL,"+")
    footer(4,"tap = clock")

out=r"D:\deepseek\_verify"
for name,fn in [("p_clock",clock_page),("p_menu",lambda: menu_page(4)),("p_gps",gps_page),("p_radio",radio_page)]:
    t.__init__(); fn(); t.img.resize((640,480),Image.NEAREST).save(os.path.join(out,name+".png"))
print("ok")