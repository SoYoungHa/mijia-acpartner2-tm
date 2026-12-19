"""Read-only Xiaomi daily energy bridge for MijiaPower on Windows."""
import os, sys, time, json, math, logging, ipaddress
from pathlib import Path
from datetime import datetime, timedelta, timezone
from urllib.parse import urlparse

if sys.stdout is None:
    sys.stdout = sys.stderr = open(os.devnull, "w")
logging.disable(logging.CRITICAL)
import win32crypt, win32event, requests
from mijiaAPI import mijiaAPI, LoginError, APIError

HOME = Path(os.environ["LOCALAPPDATA"]) / "MijiaPower"
AUTH = HOME / "account.dpapi"
BIND = HOME / "device.json"
CACHE = HOME / "energy.ini"
ZONE = timezone(timedelta(hours=8))
NOW = lambda: datetime.now(ZONE)
DAY = lambda d: d.strftime("%Y%m%d")

# Bound HTTP calls in this dedicated process, including library login/refresh.
_request = requests.Session.request
def bounded(self, method, url, **kw):
    kw.setdefault("timeout", (6, 15))
    return _request(self, method, url, **kw)
requests.Session.request = bounded

def write(path, data):
    tmp = path.with_suffix(path.suffix + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(path)

class Account(mijiaAPI):
    def __init__(self):
        # Never pass the encrypted session to the library's plaintext loader.
        super().__init__(str(HOME / ("session-" + os.urandom(16).hex())))
        self.locale = "zh_CN"
        if AUTH.exists():
            self.auth_data = json.loads(win32crypt.CryptUnprotectData(AUTH.read_bytes(), None, None, None, 1)[1])
            self._init_session()

    def _save_auth_data(self):
        self.auth_data["saveTime"] = int(time.time()*1000)
        blob = json.dumps(self.auth_data).encode()
        write(AUTH, win32crypt.CryptProtectData(blob, "MijiaPower", None, None, None, 1))

def read_binding():
    return json.loads(BIND.read_bytes()) if BIND.exists() else {}

def unpack(rows, start, end):
    result = {}
    for row in rows or []:
        try:
            t = int(row["time"])
            if t > 10**12:
                t //= 1000
            day = DAY(datetime.fromtimestamp(t, ZONE))
            v = row["value"]
            if isinstance(v, str):
                v = json.loads(v)
            if isinstance(v, list):
                v = v[0]
            if isinstance(v, bool):
                continue
            kwh = float(v) / 1000.0  # mcn02 powerCost is in Wh
            if start <= day <= end and math.isfinite(kwh) and 0 <= kwh <= 150:
                result[day] = round(kwh, 5)
        except (ValueError, TypeError, KeyError, IndexError, OverflowError, OSError):
            continue
    return result

def daily(api, device, count=366):
    today = NOW().replace(hour=0, minute=0, second=0, microsecond=0)
    start = today - timedelta(days=count-1)
    if device["model"] != "lumi.acpartner.mcn02":
        raise ValueError("Unsupported energy unit")
    args = dict(did=device["did"], key="powerCost", data_type="stat_day", limit=count,
                time_start=int(start.timestamp()), time_end=int(time.time()))
    return unpack(api.get_statistics(args), DAY(start), DAY(today))

def snapshot(ip, days):
    lines = ["[Energy]", "ip="+ip, "synced="+str(int(time.time()))]
    lines += [k+"="+str(v) for k,v in sorted(days.items())]
    write(CACHE, ("\r\n".join(lines)+"\r\n").encode("ascii"))

def cached(ip):
    if not CACHE.exists():
        return {}, 0
    lines = dict(s.split("=",1) for s in CACHE.read_text("ascii").splitlines() if "=" in s)
    if lines.get("ip") != ip:
        return {}, 0
    return {k:float(v) for k,v in lines.items() if len(k)==8 and k.isdigit()}, int(lines["synced"])

def sync(ip, send, interactive=False, choose=None):
    mutex = win32event.CreateMutex(None, False, r"Local\MijiaPowerSync")
    if win32event.WaitForSingleObject(mutex, 0) not in (0,128):
        send("error", "另一个窗口正在同步，请稍后重试")
        return
    try:
        if not AUTH.exists() and not interactive:
            return
        api = Account()
        if not AUTH.exists():
            BIND.unlink(missing_ok=True)
            CACHE.unlink(missing_ok=True)
            qr = api._get_qr_login_data()
            for key in ("loginUrl","lp"):
                parsed = urlparse(qr[key])
                if parsed.scheme != "https" or not (parsed.hostname or "").endswith(".xiaomi.com"):
                    raise ValueError("Unexpected QR domain")
            send("qr", qr["loginUrl"])
            api._complete_qr_login(qr)
            send("status", "登录成功，正在匹配空调伴侣…")
        device = read_binding()
        if choose:
            device = choose
        elif not device:
            if not interactive:
                return
            devices = {}
            for d in api.get_devices_list():
                if d.get("model") == "lumi.acpartner.mcn02" and d.get("did"):
                    devices[str(d["did"])] = dict(did=str(d["did"]), model=d["model"],
                        name=d.get("name") or "空调伴侣", ip=ip, lan=d.get("localip",""))
            found = [d for d in devices.values() if ip and d["lan"]==ip]
            if len(found)!=1:
                send("devices", list(devices.values()))
                return
            device = found[0]
        if device["ip"] != ip:
            send("error", "设备 IP 已变更，请退出云账号并重新绑定")
            return
        if device != read_binding():
            CACHE.unlink(missing_ok=True)
            write(BIND, json.dumps(device).encode())
        send("status", "正在读取米家每日用电量…")
        previous, ts = cached(ip)
        # Backfill on first use and manual sync. Refresh recent dates in the background.
        wide = interactive or len(previous) <= 31 or DAY(datetime.fromtimestamp(ts, ZONE)) != DAY(NOW())
        days = daily(api, device, 366 if wide else 7)
        if not days:
            send("error", "米家暂未返回日用电量，继续使用本地估算")
            return
        cutoff = DAY(NOW()-timedelta(days=365))
        saved = {k:v for k,v in previous.items() if cutoff <= k < DAY(NOW())}
        saved.update(days)
        snapshot(ip, saved)
        send("done", "已同步 %d 天  ·  "%len(days) +
             ("今日用电来自米家" if DAY(NOW()) in days else "今日暂无云数据，使用本地估算"))
    except LoginError:
        send("error", "授权过期或扫码超时，请退出后重新扫码")
    except requests.RequestException:
        send("error", "连接小米服务失败，请检查网络后重试")
    except APIError:
        send("error", "米家请求失败，请重试。若多次失败，请退出后重新登录。")
    except Exception as exc:
        send("error", "无法同步，请重试或退出后重新登录  ·  "+type(exc).__name__)
    finally:
        win32event.ReleaseMutex(mutex)
        mutex.Close()

def forget_account():
    mutex = win32event.CreateMutex(None, False, r"Local\MijiaPowerSync")
    if win32event.WaitForSingleObject(mutex, 0) not in (0,128):
        return False
    try:
        for p in (AUTH, BIND, CACHE, HOME / "energy-v160.bak"):
            p.unlink(missing_ok=True)
        return True
    finally:
        win32event.ReleaseMutex(mutex)
        mutex.Close()


def panel(ip):
    # -I omits the script directory. Load only this adjacent view, not the working directory.
    import runpy
    view = runpy.run_path(str(Path(__file__).with_name("panel.py")))
    service = {key: globals()[key] for key in (
        "HOME", "AUTH", "CACHE", "cached", "read_binding", "write", "sync", "forget_account")}
    window = view["CloudWindow"](ip, service)
    window.root.mainloop()


if __name__=="__main__":
    HOME.mkdir(exist_ok=True)
    ip=str(ipaddress.IPv4Address(sys.argv[2]))
    if sys.argv[1]=="--sync":
        sync(ip,lambda *_:None)
    else:
        panel(ip)
