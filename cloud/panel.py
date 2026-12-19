"""Desktop view of the local Mijia daily energy cache. No network on the UI thread."""
import calendar
import csv
import ctypes
import ctypes.wintypes
import math
import queue
import threading
import tkinter as tk
import winreg
from datetime import datetime, timedelta, timezone
from tkinter import filedialog, messagebox, ttk

from PIL import Image, ImageDraw, ImageTk
import qrcode

ZONE = timezone(timedelta(hours=8))


def now():
    return datetime.now(ZONE)


def period(days, choice, today):
    """Return calendar buckets for the chart and recorded dates for the table."""
    if choice == "all":
        monthly = {}
        for day in sorted(days):
            monthly[day[:6]] = monthly.get(day[:6], 0) + days[day]
        return list(monthly.items()), sorted(days, reverse=True)
    if choice in ("7", "30"):
        start = today - timedelta(days=int(choice)-1)
        length = int(choice)
    else:
        start = datetime.strptime(choice, "%Y%m").date()
        length = min(calendar.monthrange(start.year, start.month)[1], (today-start).days+1)
    keys = [(start+timedelta(days=i)).strftime("%Y%m%d") for i in range(length)]
    return [(k, days.get(k)) for k in keys], [k for k in reversed(keys) if k in days]


def previous(day):
    return (datetime.strptime(day, "%Y%m%d")-timedelta(days=1)).strftime("%Y%m%d")


def cost(value, rate):
    return f"¥{value*rate:,.2f}" if rate and value is not None else "—"


def export_rows(path, days, keys, rate):
    with open(path, "w", encoding="utf-8-sig", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["日期", "米家用电量（度）", "单价（元/度）", "预估电费（元）"])
        for key in sorted(keys):
            writer.writerow([datetime.strptime(key, "%Y%m%d").date().isoformat(),
                             f"{days[key]:.3f}", f"{rate:g}" if rate else "",
                             f"{rate*days[key]:.2f}" if rate else ""])


def dark_mode():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                            r"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize") as key:
            return winreg.QueryValueEx(key, "AppsUseLightTheme")[0] == 0
    except OSError:
        return False


def cloud_icon(size):
    im = Image.new("RGBA", (192, 192))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((0, 0, 191, 191), 52, "#007d75")
    for box in [(56, 41, 136, 121), (29, 75, 94, 140), (98, 69, 163, 140)]:
        d.ellipse(box, "white")
    d.rectangle((61, 85, 131, 140), "white")
    d.polygon([(102, 69), (70, 111), (94, 111), (84, 144), (122, 98), (99, 98)], "#007d75")
    return ImageTk.PhotoImage(im.resize((size, size), Image.Resampling.LANCZOS))


class CloudWindow:
    def __init__(self, ip, service):
        self.api, self.ip = service, ip
        self.home = service["HOME"]
        self.rate_path = self.home / "rate.txt"
        self.rate = 0
        try:
            rate = float(self.rate_path.read_text("ascii"))
            if 0 < rate <= 100:
                self.rate = rate
        except (OSError, ValueError):
            pass
        ctypes.windll.user32.SetProcessDPIAware()
        self.root = root = tk.Tk()
        root.withdraw()
        root.title("米家空调伴侣  ·  云端用电")
        self.dark = dark_mode()
        self.bg, self.paper, self.ink, self.sub, self.line, self.teal, self.tint, self.orange, self.warm = (
            ("#131c25","#202c38","#f1f6fa","#aabac9","#334352","#54d8c6","#1d4546","#ffac68","#48372f")
            if self.dark else
            ("#f1f5f8","#ffffff","#192c40","#60748a","#e4ebf1","#007d75","#e2f6f1","#c15b18","#fff0df"))
        self.primary = "#007b72"
        root.configure(bg=self.bg)
        work = ctypes.wintypes.RECT()
        ctypes.windll.user32.SystemParametersInfoW(48, 0, ctypes.byref(work), 0)
        sw, sh = work.right-work.left, work.bottom-work.top
        self.scale = min(root.winfo_fpixels("1i")/96, sw/730, sh/720)
        p = self.px
        width, height = min(p(850), sw-p(24)), min(p(864), sh-p(76))
        root.minsize(p(690), p(610))
        root.geometry(f"{width}x{height}+{work.left+(sw-width)//2}+{work.top+(sh-height)//2-16}")
        self.icon = cloud_icon(p(44))
        root.iconphoto(True, self.icon)
        root.option_add("*Font", "{Microsoft YaHei UI} 10")
        self.canvas = tk.Canvas(root, bg=self.bg, highlightthickness=0, takefocus=True)
        self.canvas.pack(fill="both", expand=True)
        self.scroll = ttk.Scrollbar(root, command=self.scroll_table)
        self.choice, self.order, self.reverse = "7", "day", True
        self.start_row = 0
        self.hover = self.focus = None
        self.busy = self.error = False
        self.notice = ""
        self.devices, self.qr = [], None
        self.events = queue.Queue()
        self.regions = {}
        self.plot = self.table = None
        self.redraw_id = None
        self.days, self.ts = {}, 0
        self.read()
        self.canvas.bind("<Configure>", self.schedule)
        self.canvas.bind("<Motion>", self.motion)
        self.canvas.bind("<Leave>", self.leave)
        self.canvas.bind("<Button-1>", self.click)
        self.canvas.bind("<MouseWheel>", self.wheel)
        for seq in ("<Down>", "<Up>", "<Prior>", "<Next>", "<Home>", "<End>"):
            root.bind(seq, self.keyboard)
        root.bind("<F5>", lambda e: self.start())
        root.bind("<Control-e>", lambda e: self.export())
        root.bind("<Escape>", lambda e: root.destroy())
        root.bind("<Tab>", self.tab)
        root.bind("<Shift-Tab>", self.tab)
        root.bind("<Return>", self.activate)
        root.bind("<space>", self.activate)
        root.update_idletasks()
        if self.dark:
            hwnd = ctypes.windll.user32.GetParent(root.winfo_id())
            ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd,20,ctypes.byref(ctypes.c_int(1)),4)
        root.deiconify()
        self.start()
        self.poll()

    def px(self, v):
        return round(self.scale*v)

    def read(self):
        self.days, self.ts = self.api["cached"](self.ip)
        self.name = self.api["read_binding"]().get("name", "空调伴侣")[:14]
        self.months = sorted({k[:6] for k in self.days}, reverse=True)
        if len(self.choice)==6 and self.choice not in self.months:
            self.choice = "7"
        self.today = now().date()
        self.filter_rows()
        self.changed_at = self.mtime()

    def mtime(self):
        try:
            return self.api["CACHE"].stat().st_mtime_ns
        except OSError:
            return 0

    def filter_rows(self):
        self.buckets, self.keys = period(self.days, self.choice, self.today)
        if self.order=="value":
            self.keys.sort(key=self.days.get, reverse=self.reverse)
        elif not self.reverse:
            self.keys.reverse()
        self.maximum = max((self.days[k] for k in self.keys), default=0)
        self.start_row = 0
        self.hover = None

    def schedule(self, event=None):
        if not self.redraw_id:
            self.redraw_id = self.root.after(12,self.paint)

    def text(self, x,y,s,size=14,color=None,bold=False,anchor="w",numeric=False):
        family = "Segoe UI" if numeric else "Microsoft YaHei UI"
        return self.canvas.create_text(self.px(x),self.px(y),text=s,anchor=anchor,
            font=(family,-self.px(size),"bold" if bold else "normal"), fill=color or self.ink)

    def box(self,x,y,w,h,fill,r=10):
        p=self.px
        r=min(r,w/2,h/2)
        points=[x+r,y,x+w-r,y,x+w,y,x+w,y+r,x+w,y+h-r,x+w,y+h,x+w-r,y+h,
                x+r,y+h,x,y+h,x,y+h-r,x,y+r,x,y]
        self.canvas.create_polygon(*map(p,points),smooth=True,splinesteps=16,fill=fill,outline="")

    def line_at(self,x,y,x2,y2,color=None,weight=1):
        self.canvas.create_line(self.px(x),self.px(y),self.px(x2),self.px(y2),
                                fill=color or self.line,width=max(1,self.px(weight)))

    def button(self,key,x,y,w,h,title,action,style="plain",size=14):
        self.regions[key]=(x,y,w,h,action)
        hot=self.hover==key
        if style=="primary":
            bg,fg=("#00665f" if hot else self.primary),"white"
        elif style=="selected":
            bg,fg=self.tint,self.teal
        elif style=="link":
            bg,fg=(self.tint if hot else self.bg),self.teal if hot else self.sub
        else:
            bg,fg=(self.tint if hot else self.paper),self.teal if hot else self.ink
        if key==self.focus:
            self.box(x-2,y-2,w+4,h+4,self.teal,10)
        self.box(x,y,w,h,bg,8)
        self.text(x+w/2,y+h/2,title,size,fg,style in ("primary","selected"),"center")

    def paint(self):
        self.redraw_id=None
        c=self.canvas
        c.delete("all")
        self.regions.clear()
        self.plot=self.table=None
        w=c.winfo_width()/self.scale
        h=c.winfo_height()/self.scale
        if w<300 or h<220:
            return
        c.create_image(self.px(44),self.px(42),image=self.icon)
        self.text(80,29,"云端用电",21,bold=True)
        stamp=datetime.fromtimestamp(self.ts,ZONE).strftime("%m/%d %H:%M") if self.ts else ""
        state=("同步中…" if self.busy else "上次同步 "+stamp if stamp else "未同步")
        self.text(80,56,self.name[:10]+"   ·   "+state,13,self.sub)
        if self.days:
            self.button("csv",w-244,22,104,38,"导出 CSV",self.export)
        self.button("sync",w-130,22,108,38,"同步中…" if self.busy else
                    "立即同步" if self.api["AUTH"].exists() else "扫码登录",self.start,"primary")
        if not self.days or self.qr or self.devices:
            self.scroll.place_forget()
            self.login_view(w,h)
        else:
            self.summary(w)
            self.trend(w,h)
            self.rows(w,h)
        if self.notice and (self.days or self.qr or self.devices):
            self.text(24,h-23,self.notice if len(self.notice)<27 or w>815 else self.notice[:25]+"…",13,self.orange if self.error else self.sub)
        else:
            self.text(24,h-23,f"每 15 分钟同步   ·   已缓存 {len(self.days)} 天" if self.days else "登录凭据由 Windows 加密保存在本机",13,self.sub)
        if self.days:
            caption=f"电价  ¥{self.rate:g} / 度  ·  修改" if self.rate else "设置电价"
            self.button("rate",w-321,h-39,206,32,caption,self.edit_rate,"link",13)
        if self.api["AUTH"].exists() and not self.busy:
            self.button("logout",w-109,h-39,88,32,"退出登录",self.logout,"link",13)
        if self.focus not in self.regions:
            self.focus=None

    def login_view(self,w,h):
        self.box(22,85,w-44,h-133,self.paper,16)
        center=(h+36)/2
        if self.qr:
            self.canvas.create_image(self.px(w/2),self.px(center-26),image=self.qr)
            self.text(w/2,center+123,"请用米家 App 扫码并确认登录",17,self.teal,True,"center")
            self.text(w/2,center+154,"二维码约两分钟内有效",13,self.sub,False,"center")
        elif self.devices:
            self.text(w/2,center-67,"请选择与本地插件对应的空调伴侣",17,self.ink,True,"center")
            self.button("choose",w/2-130,center-20,260,42,"选择设备  ▾",self.choose,"primary")
        else:
            self.text(w/2,center-45,"米家云同步",22,self.teal,True,"center")
            self.text(w/2,center,self.notice or "从米家读取每日用电数据",14,self.sub,False,"center")
            if not self.busy:
                self.button("retry",w/2-75,center+35,150,40,"重新连接",self.start,"primary")

    def summary(self,w):
        key=self.today.strftime("%Y%m%d")
        month=[v for d,v in self.days.items() if d.startswith(key[:6])]
        total=sum(month) if month else None
        values=[self.days.get(key), self.days.get(previous(key)), total, total]
        names=["今日用电","昨日用电","本月累计","本月预估电费"]
        width=(w-44-36)/4
        for i,(name,value) in enumerate(zip(names,values)):
            x=22+i*(width+12)
            self.box(x,83,width,92,self.primary if i==0 else self.paper,14)
            if i==0:
                # Small decorative airflow lines in the active card.
                for n in range(3):
                    coords=[x+width-72,101+5*n,x+width-51,91+5*n,
                            x+width-31,108+5*n,x+width-10,100+5*n]
                    self.canvas.create_line(*map(self.px,coords),smooth=True,fill="#36a99c",width=self.px(1.5))
            self.text(x+16,107,name,14,"#dcfffa" if i==0 else self.sub)
            digits=cost(value,self.rate) if i==3 else f"{value:.3f}" if value is not None else "—"
            color="white" if i==0 else self.orange if i==3 else self.ink
            font_size=min(27,(width-33)/(max(len(digits),6)*0.61))
            item=self.text(x+15,142,digits,font_size,color,True,numeric=True)
            if i!=3 and value is not None:
                self.text(self.canvas.bbox(item)[2]/self.scale+5,146,"度",13,"#dcfffa" if i==0 else self.sub)
            if i==3 and not self.rate:
                self.text(x+51,143,"未设电价",13,self.sub)

    def trend(self,w,h):
        height=min(356,max(192,round(h*.33)))
        self.divider=188+height
        self.box(22,188,w-44,height,self.paper,14)
        month=len(self.choice)==6
        monthly=self.choice=="all"
        self.text(41,214,"每月用电" if monthly else "每日用电",17,bold=True)
        n=len(self.buckets)
        options=[("7","7 天",56),("30","30 天",62),("month",
                 self.choice[:4]+"/"+self.choice[4:]+" ▾" if month else "按月 ▾",96),("all","全部",56)]
        x=w-318
        for k,title,width in options:
            selected=self.choice==k or (month and k=="month")
            self.button(k,x,199,width,31,title,self.month_picker if k=="month" else
                        lambda opt=k:self.select(opt),"selected" if selected else "plain",13)
            x+=width+4
        hovered=self.hover[1] if isinstance(self.hover,tuple) else None
        if monthly and hovered:
            hovered=hovered[:6]
        data=dict(self.buckets)
        amount=data.get(hovered)
        if hovered in data:
            date=hovered[:4]+"/"+hovered[4:6]+("/"+hovered[6:] if not monthly else "")
            info=date+("   暂无记录" if amount is None else f"   {amount:.3f} 度")
        else:
            amount=sum(self.days[d] for d in self.keys)
            info=f"{len(self.keys)} 天有记录    合计 {amount:.3f} 度"
        if amount is not None and self.rate:
            info+="    约 "+cost(amount,self.rate)
        self.text(41,242,info,13,self.teal if hovered else self.sub)
        if not self.keys:
            self.text(w/2,310,"此时段暂无云端记录",14,self.sub,anchor="center")
            return
        left,right,top,bottom=85,w-47,270,self.divider-37
        unit=(right-left)/n
        self.plot=(left,top-6,right,bottom+28,unit)
        peak=max(v or 0 for v in data.values())
        rough=max(.001,peak/3)
        base=10**math.floor(math.log10(rough))
        tick=math.ceil(rough/base)*base
        precision=max(0,-int(math.floor(math.log10(base))))
        for i in range(4):
            y=bottom-i*(bottom-top)/3
            self.text(left-13,y,f"{i*tick:.{precision}f}",12,self.sub,anchor="e",numeric=True)
            self.line_at(left,y,right,y)
        stride=max(1,math.ceil(52/unit))
        for i,(day,v) in enumerate(self.buckets):
            x=left+unit*(i+.5)
            width=min(52,unit*.57)
            active=day==hovered
            latest=day==self.today.strftime("%Y%m" if monthly else "%Y%m%d")
            color=self.orange if active else self.primary if latest else "#55bdb0" if self.dark else "#65c6b8"
            if v is None:
                self.line_at(x-3,bottom-5,x+3,bottom-5,self.sub,1.5)
            else:
                bar=max(2,v/(tick*3)*(bottom-top))
                self.box(x-width/2,bottom-bar,width,bar,color,5)
                if n<=8 and unit>=60 and bottom-top>=118:
                    inside=bar>bottom-top-17
                    self.text(x,bottom-bar+(13 if inside else -12),f"{v:.2f}",12,
                              "white" if inside else self.ink,True,"center",True)
            if i==n-1 or (i%stride==0 and i+stride<n):
                title=day[2:4]+"/"+day[4:] if monthly else day[4:6]+"/"+day[6:]
                self.text(x,bottom+18,title,12,self.teal if latest else self.sub,latest,"center",True)

    def rows(self,w,h):
        y=self.divider+12
        self.box(22,y,w-44,h-47-y,self.paper,14)
        self.text(41,y+24,"用电明细",17,bold=True)
        self.text(w-43,y+24,f"共 {len(self.keys)} 条",13,self.sub,anchor="e")
        self.box(34,y+46,w-68,32,self.bg,6)
        a,b,c=round(w*.53),round(w*.72),w-64
        for k,x,label in [("day",45,"日期"),("value",a-80,"用电量（度）")]:
            arrow=(" ↓" if self.reverse else " ↑") if self.order==k else ""
            self.regions[k]=(x-6,y+46,110,32,lambda opt=k:self.sort(opt))
            self.text(x,y+62,label+arrow,13,self.teal if k in (self.hover,self.focus) else self.sub)
        self.text(b,y+62,"预估电费",13,self.sub,anchor="e")
        self.text(c,y+62,"较前日（度）",13,self.sub,anchor="e")
        y+=81
        avail=h-54-y
        self.visible=max(1,int(avail/34))
        row_h=min(46,avail/self.visible)
        self.table=(y,row_h,w)
        count=len(self.keys)
        self.start_row=max(0,min(self.start_row,count-self.visible))
        if count>self.visible:
            self.scroll.place(x=self.px(w-42),y=self.px(y),width=self.px(12),height=self.px(avail))
            self.scroll.set(self.start_row/count,(self.start_row+self.visible)/count)
        else:
            self.scroll.place_forget()
        for i,key in enumerate(self.keys[self.start_row:self.start_row+self.visible]):
            v=self.days[key]
            cy=y+row_h*(i+.5)
            if i:
                self.line_at(44,cy-row_h/2,w-55,cy-row_h/2)
            if self.hover in (("row",key),("bar",key),("bar",key[:6])):
                self.box(34,cy-row_h/2+1,w-85,row_h-2,self.tint,6)
            date=datetime.strptime(key,"%Y%m%d").date()
            self.text(45,cy,date.isoformat(),14,numeric=True)
            tag="今天" if date==self.today else "周"+"一二三四五六日"[date.weekday()]
            self.text(141,cy,tag,12,self.teal if tag=="今天" else self.sub)
            track=a-285
            self.box(190,cy-3,track,6,self.line,3)
            if v>0:
                self.box(190,cy-3,max(2,track*v/self.maximum),6,"#32ae9f",3)
            self.text(a,cy,f"{v:.3f}",15,self.ink,True,"e",True)
            self.text(b,cy,cost(v,self.rate),14,anchor="e",numeric=True)
            prior=self.days.get(previous(key))
            delta=round(v-prior,3) if prior is not None else None
            s="—" if delta is None else "持平" if not delta else f"{delta:+.3f}"
            self.text(c,cy,s,14,self.sub if not delta else self.orange if delta>0 else self.teal,anchor="e")

    def select(self,key):
        self.choice=key
        self.filter_rows()
        self.schedule()

    def sort(self,order):
        self.reverse=not self.reverse if order==self.order else True
        self.order=order
        self.filter_rows()
        self.schedule()

    def scroll_table(self,action,n,units=None):
        if not self.table:
            return
        target=round(float(n)*len(self.keys)) if action=="moveto" else (
            self.start_row+int(n)*(self.visible if units=="pages" else 1))
        self.start_row=max(0,min(target,len(self.keys)-self.visible))
        self.hover=None
        self.schedule()

    def wheel(self,event):
        if self.table and event.y/self.scale>=self.table[0]:
            self.scroll_table("scroll",-3 if event.delta>0 else 3)

    def keyboard(self,event):
        k=event.keysym
        if k in ("Home","End"):
            self.scroll_table("moveto",0 if k=="Home" else 1)
        else:
            self.scroll_table("scroll",-1 if k in ("Prior","Up") else 1,
                              "pages" if k in ("Prior","Next") else "units")

    def hit(self,event):
        x,y=event.x/self.scale,event.y/self.scale
        for k,(bx,by,bw,bh,action) in self.regions.items():
            if bx<=x<bx+bw and by<=y<by+bh:
                return k
        if self.plot:
            left,top,right,bottom,step=self.plot
            if left<=x<right and top<=y<bottom:
                return ("bar",self.buckets[int((x-left)/step)][0])
        if self.table:
            top,step,width=self.table
            i=int((y-top)//step)
            if 35<=x<width-55 and 0<=i<self.visible and i+self.start_row<len(self.keys):
                return ("row",self.keys[i+self.start_row])

    def motion(self,event):
        key=self.hit(event)
        if self.hover!=key:
            self.hover=key
            self.canvas.config(cursor="hand2" if key in self.regions else "")
            self.schedule()

    def leave(self,event):
        self.hover=None
        self.schedule()

    def click(self,event):
        self.canvas.focus_set()
        self.focus=None
        k=self.hit(event)
        if k in self.regions:
            self.regions[k][-1]()
        elif k and k[0]=="bar" and self.table:
            if self.choice=="all":
                self.select(k[1])
            elif k[1] in self.keys:
                self.start_row=self.keys.index(k[1])
        self.schedule()

    def tab(self,event):
        keys=list(self.regions)
        if keys:
            direction=-1 if event.state&1 else 1
            index=keys.index(self.focus) if self.focus in keys else (-1 if direction>0 else 0)
            self.focus=keys[(index+direction)%len(keys)]
            self.schedule()
        return "break"

    def activate(self,event):
        if self.focus in self.regions:
            self.regions[self.focus][-1]()
        return "break"

    def popup(self,k,items):
        menu=tk.Menu(self.root,tearoff=False,font=("Microsoft YaHei UI",-self.px(14)))
        for title,action in items:
            menu.add_command(label=title,command=action)
        x,y,w,h,_=self.regions[k]
        try:
            menu.tk_popup(self.canvas.winfo_rootx()+self.px(x),
                          self.canvas.winfo_rooty()+self.px(y+h))
        finally:
            menu.grab_release()
            menu.destroy()

    def month_picker(self):
        self.popup("month",[(m[:4]+" 年 "+m[4:]+" 月",lambda k=m:self.select(k)) for m in self.months])

    def choose(self):
        self.popup("choose",[(d["name"]+"  ·  "+d.get("lan",""),lambda item=d:self.start(item))
                             for d in self.devices])

    def edit_rate(self):
        from tkinter import simpledialog
        text=simpledialog.askstring("修改电价","单一电价（元/度）\n按当前单价估算历史费用，填 0 或留空关闭估算。",
                                    initialvalue=f"{self.rate:g}",parent=self.root)
        if text is None:
            return
        try:
            value=float(text.strip() or 0)
            if not 0<=value<=100:
                raise ValueError
            self.api["write"](self.rate_path,f"{value:.6f}".encode("ascii"))
            self.rate=round(value,6)
            self.notify("电价已更新" if self.rate else "已关闭电费估算")
        except ValueError:
            messagebox.showerror("电价无效","请输入 0 到 100 之间的数字。",parent=self.root)
        except OSError:
            self.notify("电价保存失败，请检查文件权限",True)

    def export(self):
        if not self.days:
            return
        if len(self.keys)==len(self.days):
            self.save_csv(list(self.days))
            return
        options=[(f"全部记录（{len(self.days)} 天）",lambda:self.save_csv(list(self.days)))]
        if self.keys:
            options.insert(0,(f"当前范围（{len(self.keys)} 天）",lambda:self.save_csv(self.keys)))
        self.popup("csv",options)

    def save_csv(self,keys):
        data=self.days
        name=filedialog.asksaveasfilename(parent=self.root,defaultextension=".csv",
            initialfile=f"米家用电_{min(keys)}_{max(keys)}.csv",filetypes=[("CSV","*.csv")])
        if name:
            try:
                export_rows(name,data,keys,self.rate)
                self.notify(f"已导出 {len(keys)} 天的用电记录")
            except OSError:
                self.notify("导出失败，请检查文件是否被占用",True)

    def notify(self,msg,error=False):
        self.notice,self.error=msg,error
        self.schedule()

    def logout(self):
        if self.busy or not messagebox.askyesno("退出米家","将清除本机的登录凭据和云端缓存。米家原始记录及本地功率曲线会保留。",parent=self.root):
            return
        try:
            if not self.api["forget_account"]():
                self.notify("正在同步，请稍后退出",True)
                return
        except OSError:
            self.notify("未能清除登录信息，请检查文件权限",True)
            return
        self.devices=[]
        self.read()
        self.notify("已退出米家账号")

    def start(self,device=None):
        if self.busy:
            return
        self.qr,self.devices=None,[]
        self.busy=True
        self.notify("正在连接米家…")
        threading.Thread(target=self.api["sync"],args=(self.ip,lambda k,v:self.events.put((k,v)),
                         True,device),daemon=True).start()

    def poll(self):
        while not self.events.empty():
            kind,v=self.events.get()
            self.qr=None
            if kind=="qr":
                code=qrcode.QRCode(box_size=1,border=4)
                code.add_data(v)
                code.make()
                code.box_size=max(1,self.px(248)//(code.modules_count+8))
                self.qr=ImageTk.PhotoImage(code.make_image().get_image())
                self.notify("等待手机确认")
            elif kind=="status":
                self.notify(v)
            else:
                self.busy=False
                self.read()
                if kind=="devices":
                    self.devices=v
                    self.notify("请选择设备" if v else "该账号未找到空调伴侣，请检查家庭和账号",not v)
                elif kind=="done":
                    self.notify("" if self.today.strftime("%Y%m%d") in self.days else "今日暂无云端记录")
                else:
                    self.notify(v,True)
        if not self.busy and (self.mtime()!=self.changed_at or self.today!=now().date()):
            self.read()
            self.schedule()
        self.root.after(250 if self.busy else 1500,self.poll)
