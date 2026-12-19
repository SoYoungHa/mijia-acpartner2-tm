import os, sys, time, tempfile, runpy
from pathlib import Path
from unittest.mock import patch

with tempfile.TemporaryDirectory() as d, patch.dict(os.environ, LOCALAPPDATA=d):
    m=runpy.run_path(str(Path(__file__).with_name("sync.py")))
    today=m["DAY"](m["NOW"]())
    t=int(time.time())
    rows=[{"time":t, "value":"[12500]"}, {"time":t,"value":"[-1]"},
          {"time":t,"value":"not json"}, {"time":t,"value":[]}]
    days=m["unpack"](rows,today,today)
    assert days=={today:12.5}
    assert m["unpack"]([{"time":t*1000, "value":[0]}],today,today)=={today:0}
    m["HOME"].mkdir()
    m["snapshot"]("127.0.0.1",days)
    assert m["cached"]("127.0.0.1")[0]==days
    assert not m["cached"]("127.0.0.2")[0]
    print("Cloud unit, zero, invalid, cache and device checks passed")


    import csv
    from datetime import date
    ui = runpy.run_path(str(Path(__file__).with_name("panel.py")))
    series = {"20240228":1.5, "20240229":0, "20240302":2.0}
    for choice, n in (("7",7), ("30",30), ("202402",29), ("202403",2), ("all",2)):
        buckets, keys = ui["period"](series, choice, date(2024,3,2))
        assert len(buckets)==n
        assert abs(sum(v or 0 for k,v in buckets)-sum(series[k] for k in keys))<1e-10
    assert ui["previous"]("20240301")=="20240229"
    assert ui["cost"](10.0,0.55)=="¥5.50"
    assert ui["cost"](None,0.6)=="—"
    output=Path(d)/"sample.csv"
    ui["export_rows"](output,series,list(series),0.6)
    with output.open(encoding="utf-8-sig",newline="") as f:
        rows=list(csv.reader(f))
    assert len(rows)==4 and rows[1]==["2024-02-28","1.500","0.6","0.90"]
    print("Daily, monthly, leap year, price and CSV checks passed")
