#!/usr/bin/env python3
"""桌面小设备的 Mac 小服务：在局域网里提供 Token 用量、天气、提醒事项和日历。

只用 Python 标准库，加上同目录的 passport_eventkit.swift 就能单独运行。在和设备连同一个 Wi-Fi 的 Mac 上运行：

    python3 tools/passport_bridge.py --city 深圳

它做两件事：
  * 每 3 秒往局域网广播一条 {"svc": "passport-bridge", "v": 1, "port": 47822}（UDP 47821），
    设备据此找到 Mac 的地址，不用手填 IP；收不到广播的设备用 --notify MAC@IP 单独再发一份；
  * 在 47822 端口提供 HTTP 接口，设备按「确定」刷新时来拉：
      GET  /v1/token        Token 用量（格式见 token_payload()）
      GET  /v1/weather      天气（格式见 Weather.payload()）
      GET  /v1/remind       今天的提醒事项
      POST /v1/remind/done  {"id", "done"}：把一条提醒标成完成 / 未完成，写回「提醒事项」
      GET  /v1/cal          今天的日程（不含全天日程）
      GET  /v1/cal?from=<epoch>&days=N   从 from（当天 0 点）起 N 天的日程，含全天日程
      GET  /v1/remind?days=N             今天起 N 天内到期的提醒，带 ts / tm
      GET  /v1/weather?hours=H&days=D    更多小时 / 天，带风、降水概率、日出日落
      GET  /v1/weread       微信读书：本周阅读时长、在读的书和进度、每天一条划线
      GET  /v1/health       {"ok": true}
  缺设置或权限时接口回 {"v": 1, "error": "no_location" | "denied" | "no_tools"}，设备据此提示。

Token 用量从本机日志汇总，只统计数字，不读、不发送对话内容：
  * Claude Code：~/.claude/projects/**/*.jsonl 里每条回复的 usage（按 message.id + requestId 去重），
    token 数 = 输入 + 输出 + 写缓存 + 读缓存；
  * Codex：~/.codex/sessions/**/*.jsonl 里 token_count 事件的累计值之差（输入含读缓存 + 输出）。
「今天 / 本周 / 本月」按 Mac 的本地时间切分，本周从周一开始。5 小时窗口按 Claude Code 的
规则估算：从窗口里第一条消息所在的整点开始算 5 小时。

费用默认不算：没有可靠的价格来源就不显示。想显示的话，写一个价格文件（美元 / 百万 token）：

    ~/.config/passport-bridge/pricing.json
    {"claude-opus-5-5": {"input": 0, "output": 0, "cache_write": 0, "cache_read": 0}, ...}

某个时段里只要有一个模型没配价格，那个时段就不显示费用。

天气来自 Open-Meteo（免费、不用 API key）：--city 给城市名（显示在设备上；按「·」前的部分查经纬度），
也可以用 --lat / --lon 直接给经纬度。只有城市名和经纬度会发给 Open-Meteo。

提醒事项和日历用 macOS 的 EventKit 读本机数据（iCloud 等账户同步过来的也算）：第一次用到时用 swiftc
编译 tools/passport_eventkit.swift（需要 Xcode 命令行工具），macOS 会弹授权框，点「允许」即可。
加 --no-eventkit 可以不读。

微信读书用官方 Agent Skill 网关：在 https://weread.qq.com/r/weread-skills 扫码登录拿到 API Key，存进
~/.config/passport-bridge/weread_key（或设环境变量 WEREAD_API_KEY）。Key 只发给微信读书；
设备拿到的是书名、进度、阅读时长和一条划线，不含正文。

接口没有鉴权，只适合在自己家 / 自己的局域网里用。

一台 Mac 只用开一份：有好几块设备时，它们可以共用同一份。
"""
import argparse
import datetime as dt
import hashlib
import ipaddress
import json
import math
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

BEACON_PORT = 47821        # 与固件里的 BEACON_PORT 一致
HTTP_PORT = 47822  # 避开模拟页服务的 8765
BEACON_EVERY_S = 3
ARP_EVERY_S = 30           # --notify 的设备多久按 MAC 重查一次 IP
WINDOW_S = 5 * 3600
CACHE_S = 10               # 两次请求间隔很短时直接用上次的结果
DEFAULT_PRICING = Path.home() / ".config" / "passport-bridge" / "pricing.json"
DEFAULT_WEREAD_KEY = Path.home() / ".config" / "passport-bridge" / "weread_key"
WEATHER_CACHE_S = 600      # 天气 10 分钟拉一次
REMIND_CACHE_S = 15
CAL_CACHE_S = 60
REMIND_MAX, CAL_MAX = 20, 12          # 小屏幕设备只要今天的，最多这么多条
REMIND_RANGE_MAX, CAL_RANGE_MAX = 40, 120   # 带参数的多天版本（给大屏幕设备，多给一些）
WEREAD_CACHE_S = 600       # 微信读书 10 分钟拉一次
WEREAD_GATEWAY = "https://i.weread.qq.com/api/agent/gateway"
WEREAD_SKILL_VERSION = "1.0.6"   # 官方 skill 的版本（github.com/Tencent/WeChatReading）
WEREAD_READING_MAX, WEREAD_HL_MAX = 3, 160
TITLE_MAX, LOC_MAX = 30, 20           # 标题 / 地点最多发多少个字（设备上一行也放不下更多）
EVENTKIT_SRC = Path(__file__).resolve().with_name("passport_eventkit.swift")
EVENTKIT_CACHE = Path.home() / "Library" / "Caches" / "passport-bridge"
EVENTKIT_PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>local.passport-bridge.eventkit</string>
<key>CFBundleName</key><string>passport_eventkit</string>
<key>NSRemindersFullAccessUsageDescription</key><string>在桌面设备上显示今天的提醒事项</string>
<key>NSCalendarsFullAccessUsageDescription</key><string>在桌面设备上显示今天的日程</string>
</dict></plist>
"""

# 一条用量：(时间戳, 来源, 模型, 输入, 输出, 写缓存, 读缓存)
CLAUDE, CODEX = "claude", "codex"


def total(rec):
    return rec[3] + rec[4] + rec[5] + rec[6]


def parse_ts(s):
    return dt.datetime.fromisoformat(s.replace("Z", "+00:00")).timestamp()


class Tail:
    """增量读一个只追加的 jsonl 文件：每次只返回上次之后新写完的整行。"""

    def __init__(self, path):
        self.path = path
        self.offset = 0
        self.rest = b""
        self.state = {}

    def new_lines(self):
        try:
            size = self.path.stat().st_size
        except OSError:
            return []
        if size < self.offset:          # 文件被截断或替换：从头读
            self.offset, self.rest, self.state = 0, b"", {}
        if size == self.offset:
            return []
        with open(self.path, "rb") as f:
            f.seek(self.offset)
            data = f.read(size - self.offset)
        self.offset += len(data)
        lines = (self.rest + data).split(b"\n")
        self.rest = lines.pop()         # 最后一段可能还没写完
        return lines


class Usage:
    def __init__(self, claude_dirs, codex_dir, pricing):
        self.claude_dirs = claude_dirs
        self.codex_dir = codex_dir
        self.pricing = pricing
        self.tails = {}
        self.claude = {}                # 去重键 -> 记录
        self.codex = []
        self.lock = threading.Lock()
        self.cached = None
        self.cached_at = 0.0

    # ---------- 读日志 ----------
    def _files(self, root, since):
        if not root or not root.is_dir():
            return
        for path in root.rglob("*.jsonl"):
            try:
                if path.stat().st_mtime >= since:
                    yield path
            except OSError:
                continue

    def _tail(self, path):
        t = self.tails.get(path)
        if t is None:
            t = self.tails[path] = Tail(path)
        return t

    def _read_claude(self, tail):
        for line in tail.new_lines():
            if b'"usage"' not in line:
                continue
            try:
                d = json.loads(line)
            except ValueError:
                continue
            m = d.get("message")
            if not isinstance(m, dict) or not isinstance(m.get("usage"), dict) or not d.get("timestamp"):
                continue
            u = m["usage"]
            rec = (parse_ts(d["timestamp"]), CLAUDE, m.get("model") or "",
                   int(u.get("input_tokens") or 0), int(u.get("output_tokens") or 0),
                   int(u.get("cache_creation_input_tokens") or 0), int(u.get("cache_read_input_tokens") or 0))
            if total(rec) == 0:
                continue
            key = f"{m.get('id')}:{d.get('requestId')}" if m.get("id") else d.get("uuid") or str(rec)
            old = self.claude.get(key)
            if old is None or total(rec) > total(old):   # 同一条回复会记多行，取最完整的
                self.claude[key] = rec

    def _read_codex(self, tail):
        st = tail.state
        for line in tail.new_lines():
            if b"token_count" not in line and b"turn_context" not in line:
                continue
            try:
                d = json.loads(line)
            except ValueError:
                continue
            p = d.get("payload") or {}
            if d.get("type") == "turn_context":
                st["model"] = p.get("model") or ""
                continue
            info = p.get("info") if p.get("type") == "token_count" else None
            if not isinstance(info, dict) or not d.get("timestamp"):
                continue
            t = info.get("total_token_usage") or {}
            cur = (int(t.get("input_tokens") or 0), int(t.get("cached_input_tokens") or 0),
                   int(t.get("output_tokens") or 0))
            prev = st.get("prev", (0, 0, 0))
            if any(c < q for c, q in zip(cur, prev)):   # 计数重置
                prev = (0, 0, 0)
            st["prev"] = cur
            d_in, d_cached, d_out = (c - q for c, q in zip(cur, prev))
            if d_in + d_out <= 0:
                continue
            self.codex.append((parse_ts(d["timestamp"]), CODEX, st.get("model", ""),
                               max(d_in - d_cached, 0), d_out, 0, d_cached))

    def refresh(self, since):
        for root in self.claude_dirs:
            for path in self._files(root, since):
                self._read_claude(self._tail(path))
        for path in self._files(self.codex_dir, since):
            self._read_codex(self._tail(path))
        keep = since - 86400            # 丢掉用不到的旧记录
        self.claude = {k: r for k, r in self.claude.items() if r[0] >= keep}
        self.codex = [r for r in self.codex if r[0] >= keep]

    # ---------- 汇总 ----------
    def _cost(self, recs):
        cost = 0.0
        for r in recs:
            p = self.pricing.get(r[2])
            if not p:
                return None
            cost += (r[3] * p.get("input", 0) + r[4] * p.get("output", 0) +
                     r[5] * p.get("cache_write", 0) + r[6] * p.get("cache_read", 0)) / 1e6
        return round(cost, 2)

    def _window(self, now):
        stamps = sorted(r[0] for r in self.claude.values() if r[0] >= now - 24 * 3600)
        start = last = None
        for ts in stamps:
            if start is None or ts >= start + WINDOW_S or ts - last >= WINDOW_S:
                start = ts - ts % 3600          # 窗口从整点开始
            last = ts
        if start is None or now >= start + WINDOW_S or now - last >= WINDOW_S:
            return None
        return {"left_s": int(start + WINDOW_S - now), "frac": round((now - start) / WINDOW_S, 3)}

    def token_payload(self):
        """{"v": 1, "views": [今天, 本周, 本月], "days": [近 7 天，最后是今天], "today_wday": 0..6（0 = 周日）,
        "window": {"left_s", "frac"} 或 null}；每个 view = {"total", "claude", "codex", "cost"（美元或 null）}。"""
        with self.lock:
            now = time.time()
            if self.cached and now - self.cached_at < CACHE_S:
                return self.cached
            today = dt.datetime.now().astimezone().replace(hour=0, minute=0, second=0, microsecond=0)
            starts = [today, today - dt.timedelta(days=today.weekday()), today.replace(day=1)]
            day_starts = [today - dt.timedelta(days=6 - i) for i in range(7)]
            since = min(starts + day_starts).timestamp()
            self.refresh(since)
            recs = list(self.claude.values()) + self.codex
            views = []
            for s in starts:
                s = s.timestamp()
                sel = [r for r in recs if r[0] >= s]
                views.append({
                    "total": sum(total(r) for r in sel),
                    "claude": sum(total(r) for r in sel if r[1] == CLAUDE),
                    "codex": sum(total(r) for r in sel if r[1] == CODEX),
                    "cost": self._cost(sel) if self.pricing else None,
                })
            edges = [d.timestamp() for d in day_starts] + [float("inf")]
            days = [sum(total(r) for r in recs if edges[i] <= r[0] < edges[i + 1]) for i in range(7)]
            self.cached = {"v": 1, "views": views, "days": days,
                           "today_wday": (today.weekday() + 1) % 7, "window": self._window(now)}
            self.cached_at = now
            return self.cached


def jsround(v):
    return int(math.floor(v + 0.5))


def short(text, n):
    text = " ".join(str(text or "").split())   # 地点常带换行
    return text if len(text) <= n else text[:n - 1] + "…"


class Cached:
    """线程安全的「过期才重算」缓存。"""

    def __init__(self, ttl, fn):
        self.ttl, self.fn = ttl, fn
        self.lock = threading.Lock()
        self.at, self.value = 0.0, None

    def get(self):
        with self.lock:
            if self.value is None or time.time() - self.at > self.ttl:
                self.value = self.fn()
                self.at = time.time()
            return self.value

    def clear(self):
        with self.lock:
            self.value = None


def http_json(url, timeout=8):
    req = urllib.request.Request(url, headers={"User-Agent": "passport-bridge"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode())


class Weather:
    """Open-Meteo 天气，整理成设备要的样子。"""

    def __init__(self, city, lat, lon):
        self.city = city or ""
        self.coords = (lat, lon) if lat is not None and lon is not None else None
        self.cache = Cached(WEATHER_CACHE_S, self._fetch)
        self.ext = {}   # (hours, days) -> Cached：带参数的加长版
        self.ext_lock = threading.Lock()

    def _locate(self):
        if self.coords or not self.city:
            return self.coords
        name = self.city.split("·")[0].strip()
        q = urllib.parse.urlencode({"name": name, "count": 1, "language": "zh", "format": "json"})
        found = http_json(f"https://geocoding-api.open-meteo.com/v1/search?{q}").get("results") or []
        if found:
            self.coords = (found[0]["latitude"], found[0]["longitude"])
            print(f"天气位置：{self.city} → {found[0].get('name')}（{self.coords[0]:.2f}, {self.coords[1]:.2f}）", flush=True)
        else:
            print(f"Open-Meteo 查不到城市「{name}」，可以改用 --lat / --lon", file=sys.stderr)
        return self.coords

    def _fetch(self):
        try:
            coords = self._locate()
        except OSError as e:
            print(f"查城市失败: {e!r}", file=sys.stderr)
            return None                      # 网络问题：下次再试
        if not coords:
            return {"v": 1, "error": "no_location"}
        q = urllib.parse.urlencode({
            "latitude": coords[0], "longitude": coords[1], "timezone": "auto", "forecast_days": 3,
            "forecast_hours": 7,
            "current": "temperature_2m,relative_humidity_2m,apparent_temperature,weather_code",
            "hourly": "temperature_2m,weather_code",
            "daily": "weather_code,temperature_2m_max,temperature_2m_min",
        })
        try:
            j = http_json(f"https://api.open-meteo.com/v1/forecast?{q}")
        except OSError as e:
            print(f"拉天气失败: {e!r}", file=sys.stderr)
            return None
        cur, hourly, daily = j["current"], j["hourly"], j["daily"]
        times = hourly["time"]
        start = next((i for i, t in enumerate(times) if t[:13] == cur["time"][:13]), 0)
        idx = list(range(start, start + 6))
        assert idx[-1] < len(times), "逐小时预报不够 6 个"
        return {
            "v": 1, "city": self.city or f"{coords[0]:.2f}, {coords[1]:.2f}",
            "now": jsround(cur["temperature_2m"]), "feel": jsround(cur["apparent_temperature"]),
            "hum": jsround(cur["relative_humidity_2m"]), "code": int(cur["weather_code"]),
            "hi": jsround(daily["temperature_2m_max"][0]), "lo": jsround(daily["temperature_2m_min"][0]),
            "hour0": int(times[start][11:13]),
            "hours": [[int(hourly["weather_code"][i]), jsround(hourly["temperature_2m"][i])] for i in idx],
            "days": [[int(daily["weather_code"][i]), jsround(daily["temperature_2m_min"][i]),
                      jsround(daily["temperature_2m_max"][i])] for i in range(3)],
        }

    def payload(self):
        if not self.city and not self.coords:
            return {"v": 1, "error": "no_location"}
        value = self.cache.get()
        if value is None:
            self.cache.clear()
            return {"v": 1, "error": "upstream"}
        return value

    def _fetch_ext(self, hours, days):
        """加长版：hours 小时逐时（温度、天气、降水概率），days 天（含今天），外加风和今天的日出日落。"""
        try:
            coords = self._locate()
        except OSError as e:
            print(f"查城市失败: {e!r}", file=sys.stderr)
            return None
        if not coords:
            return {"v": 1, "error": "no_location"}
        q = urllib.parse.urlencode({
            "latitude": coords[0], "longitude": coords[1], "timezone": "auto", "forecast_days": max(days, 2),
            "forecast_hours": hours + 1, "wind_speed_unit": "kmh",
            "current": "temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,"
                       "wind_speed_10m,wind_direction_10m",
            "hourly": "temperature_2m,weather_code,precipitation_probability",
            "daily": "weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,"
                     "sunrise,sunset",
        })
        try:
            j = http_json(f"https://api.open-meteo.com/v1/forecast?{q}")
        except OSError as e:
            print(f"拉天气失败: {e!r}", file=sys.stderr)
            return None
        cur, hourly, daily = j["current"], j["hourly"], j["daily"]
        times = hourly["time"]
        start = next((i for i, t in enumerate(times) if t[:13] == cur["time"][:13]), 0)
        idx = [i for i in range(start, start + hours) if i < len(times)]
        pop_h = hourly.get("precipitation_probability") or [None] * len(times)
        pop_d = daily.get("precipitation_probability_max") or [None] * len(daily["time"])
        n_days = min(days, len(daily["time"]))
        return {
            "v": 1, "city": self.city or f"{coords[0]:.2f}, {coords[1]:.2f}", "at": int(time.time()),
            "now": jsround(cur["temperature_2m"]), "feel": jsround(cur["apparent_temperature"]),
            "hum": jsround(cur["relative_humidity_2m"]), "code": int(cur["weather_code"]),
            "wind": jsround(cur["wind_speed_10m"]), "wdir": jsround(cur["wind_direction_10m"]),
            "hi": jsround(daily["temperature_2m_max"][0]), "lo": jsround(daily["temperature_2m_min"][0]),
            "rise": daily["sunrise"][0][11:16], "set": daily["sunset"][0][11:16],
            "hour0": int(times[start][11:13]),
            "hours": [[int(hourly["weather_code"][i]), jsround(hourly["temperature_2m"][i]),
                       -1 if pop_h[i] is None else int(pop_h[i])] for i in idx],
            "days": [[int(daily["weather_code"][i]), jsround(daily["temperature_2m_min"][i]),
                      jsround(daily["temperature_2m_max"][i]), -1 if pop_d[i] is None else int(pop_d[i])]
                     for i in range(n_days)],
        }

    def payload_ext(self, hours, days):
        if not self.city and not self.coords:
            return {"v": 1, "error": "no_location"}
        key = (hours, days)
        with self.ext_lock:
            if key not in self.ext:
                if len(self.ext) > 8:
                    self.ext.clear()
                self.ext[key] = Cached(WEATHER_CACHE_S, lambda: self._fetch_ext(hours, days))
            c = self.ext[key]
        value = c.get()
        if value is None:
            c.clear()
            return {"v": 1, "error": "upstream"}
        return value


class WeRead:
    """微信读书（官方 Agent Skill 网关）：本周阅读时长、在读的书和进度、每天一条划线。

    API Key 在 https://weread.qq.com/r/weread-skills 扫码登录后拿到，存在
    ~/.config/passport-bridge/weread_key（或环境变量 WEREAD_API_KEY）。每次拉数据时现读，
    换 Key 不用重启。Key 只发给微信读书，不打印、不发给设备。
    """

    def __init__(self, key_file):
        self.key_file = key_file
        self.cache = Cached(WEREAD_CACHE_S, self._fetch)
        self.lock = threading.Lock()
        self.hl_day, self.hl = None, None   # 「今日回顾」一天只换一次

    def has_key(self):
        return bool(self._key())

    def _key(self):
        k = os.environ.get("WEREAD_API_KEY", "").strip()
        if not k and self.key_file.is_file():
            k = self.key_file.read_text().strip()
        return k

    def _call(self, key, api, **params):
        body = json.dumps({"api_name": api, "skill_version": WEREAD_SKILL_VERSION, **params}).encode()
        req = urllib.request.Request(WEREAD_GATEWAY, data=body, headers={
            "Authorization": f"Bearer {key}", "Content-Type": "application/json", "User-Agent": "passport-bridge"})
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                j = json.loads(r.read().decode())
        except urllib.error.HTTPError as e:
            if e.code in (401, 403):
                raise WeReadError("auth", e.code) from None
            raise
        code = j.get("errcode") or j.get("errCode") or 0
        if code:
            print(f"微信读书 {api} 回错误 {code}: {j.get('errmsg') or j.get('errMsg') or ''}", file=sys.stderr)
            raise WeReadError("auth" if code in (-2012, -2013) else "api", code)   # -2013 = 鉴权失败（Key 不对）
        data = j.get("data")
        return data if isinstance(data, dict) else j

    def _fetch(self):
        key = self._key()
        if not key:
            return {"v": 1, "error": "no_key"}
        try:
            return self._build(key)
        except WeReadError as e:
            return {"v": 1, "error": e.kind, "code": e.code}
        except (OSError, ValueError) as e:
            print(f"拉微信读书失败: {e!r}", file=sys.stderr)
            return None                      # 网络问题：下次再试

    def _build(self, key):
        now = dt.datetime.now().astimezone()
        today = now.replace(hour=0, minute=0, second=0, microsecond=0)
        monday = today - dt.timedelta(days=today.weekday())

        # 本周阅读：readTimes 的键是每天 0 点的时间戳（秒），值是秒数
        rd = self._call(key, "/readdata/detail", mode="weekly", baseTime=0)
        days = [0] * 7
        for k, sec in (rd.get("readTimes") or {}).items():
            try:
                d = dt.datetime.fromtimestamp(int(k)).astimezone()
            except (TypeError, ValueError, OSError):
                continue
            i = (d.replace(hour=0, minute=0, second=0, microsecond=0) - monday).days
            if 0 <= i < 7:
                days[i] += int(sec or 0)
        week = {"total": int(rd.get("totalReadTime") or sum(days)), "days": days,
                "read_days": int(rd.get("readDays") or sum(1 for d in days if d)),
                "compare": rd.get("compare") if isinstance(rd.get("compare"), (int, float)) else None}

        # 在读：书架上最近读过、还没读完的书（不含私密阅读）
        books = [b for b in (self._call(key, "/shelf/sync").get("books") or [])
                 if b.get("bookId") and not b.get("finishReading") and not b.get("secret")]
        books.sort(key=lambda b: b.get("readUpdateTime") or 0, reverse=True)
        reading = []
        for b in books[:WEREAD_READING_MAX]:
            p = self._call(key, "/book/getprogress", bookId=str(b["bookId"])).get("book") or {}
            reading.append({"title": short(b.get("title"), 40), "author": short(b.get("author"), 24),
                            "progress": int(p.get("progress") or 0),
                            "sec": int(p.get("readingTime") or p.get("recordReadingTime") or 0),   # 实测 readingTime 才有值
                            "last": int(b.get("readUpdateTime") or 0)})

        return {"v": 1, "now": int(time.time()), "week": week, "reading": reading, **self._highlight(key, today)}

    def _highlight(self, key, today):
        """每天按日期挑一条划线（同一天里固定不变）。"""
        with self.lock:
            if self.hl_day == today.date() and self.hl is not None:
                return self.hl
        nb = self._call(key, "/user/notebooks", count=50)
        books = [b for b in (nb.get("books") or []) if (b.get("noteCount") or 0) > 0 and b.get("bookId")]
        out = {"notes": {"books": int(nb.get("totalBookCount") or 0), "count": int(nb.get("totalNoteCount") or 0)},
               "hl": None}
        if books:
            seed = int(hashlib.md5(today.date().isoformat().encode()).hexdigest()[:8], 16)
            b = books[seed % len(books)]
            bl = self._call(key, "/book/bookmarklist", bookId=str(b["bookId"]))
            marks = [m for m in (bl.get("updated") or []) if (m.get("markText") or "").strip()]
            if marks:
                m = marks[(seed // len(books)) % len(marks)]
                chapters = {c.get("chapterUid"): c.get("title") for c in (bl.get("chapters") or [])}
                if m.get("chapterUid") not in chapters:   # 老书的划线列表常不带章节：再查一次目录（书改过版本时也可能查不到）
                    try:
                        ci = self._call(key, "/book/chapterinfo", bookId=str(b["bookId"]))
                        chapters = {c.get("chapterUid"): c.get("title") for c in (ci.get("chapters") or [])}
                    except WeReadError:
                        pass
                info = b.get("book") or {}
                out["hl"] = {"text": short(m.get("markText"), WEREAD_HL_MAX), "book": short(info.get("title"), 40),
                             "author": short(info.get("author"), 24),
                             "chapter": short(chapters.get(m.get("chapterUid")) or "", 30),
                             "ts": int(m.get("createTime") or 0)}
        with self.lock:
            self.hl_day, self.hl = today.date(), out
        return out

    def payload(self):
        value = self.cache.get()
        if value is None or value.get("error") == "no_key":   # 没 Key / 网络问题：不缓存，下次再试
            self.cache.clear()
            return value or {"v": 1, "error": "upstream"}
        return value


class WeReadError(Exception):
    def __init__(self, kind, code):
        super().__init__(kind)
        self.kind, self.code = kind, code


class EventKit:
    """提醒事项 / 日历：调用 tools/passport_eventkit.swift 编出来的小工具（按源码哈希缓存）。"""

    def __init__(self, enabled):
        self.enabled = enabled
        self.lock = threading.Lock()
        self.exe = None
        self.remind = Cached(REMIND_CACHE_S, self._reminders)
        self.cal = Cached(CAL_CACHE_S, self._events)
        self.ranges = {}   # 带参数的多天版本：(种类, 参数) -> Cached
        self.ranges_lock = threading.Lock()

    def _binary(self):
        with self.lock:
            if self.exe:
                return self.exe
            digest = hashlib.sha256(EVENTKIT_SRC.read_bytes()).hexdigest()[:12]
            exe = EVENTKIT_CACHE / f"passport_eventkit-{digest}"
            if not exe.exists():
                swiftc = shutil.which("swiftc")
                if not swiftc:
                    print("没找到 swiftc：在终端运行 xcode-select --install 装 Xcode 命令行工具", file=sys.stderr)
                    return None
                EVENTKIT_CACHE.mkdir(parents=True, exist_ok=True)
                plist = EVENTKIT_CACHE / "Info.plist"
                plist.write_text(EVENTKIT_PLIST, encoding="utf-8")
                print("第一次用提醒 / 日历：正在编译 EventKit 小工具…", flush=True)
                p = subprocess.run([swiftc, "-O", "-swift-version", "5", str(EVENTKIT_SRC), "-o", str(exe),
                                    "-Xlinker", "-sectcreate", "-Xlinker", "__TEXT", "-Xlinker", "__info_plist",
                                    "-Xlinker", str(plist)], capture_output=True, text=True, timeout=600)
                if p.returncode != 0:
                    print(f"编译失败:\n{p.stderr}", file=sys.stderr)
                    return None
            self.exe = exe
            return exe

    def run(self, *args):
        if not self.enabled:
            return {"error": "disabled"}
        exe = self._binary()
        if not exe:
            return {"error": "no_tools"}
        try:   # 第一次会等用户点授权框，给足时间
            p = subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=120)
            return json.loads(p.stdout)
        except (subprocess.TimeoutExpired, json.JSONDecodeError, OSError) as e:
            print(f"EventKit 小工具出错 {args[0]}: {e!r}", file=sys.stderr)
            return {"error": "eventkit"}

    def _reminders(self):
        j = self.run("reminders")
        if "error" in j:
            return {"v": 1, "error": j["error"]}
        items = [{"id": r["id"], "t": short(r["t"], TITLE_MAX), "due": r["due"], "done": r["done"]}
                 for r in j["items"]]
        # 太多时先保留没完成的（按到期顺序），再按到期顺序显示
        if len(items) > REMIND_MAX:
            keep = sorted(range(len(items)), key=lambda i: (items[i]["done"], i))[:REMIND_MAX]
            items = [items[i] for i in sorted(keep)]
        return {"v": 1, "items": items}

    def _events(self):
        j = self.run("events")
        if "error" in j:
            return {"v": 1, "error": j["error"]}
        evs = [{"s": e["s"], "dur": e["dur"], "alarm": e["alarm"], "t": short(e["t"], TITLE_MAX),
                "loc": short(e["loc"], LOC_MAX)} for e in j["events"]]
        if len(evs) > CAL_MAX:   # 保留从「现在」往前一个开始的 12 个
            first = max(0, next((i for i, e in enumerate(evs) if e["s"] > j["now"]), len(evs)) - 1)
            first = min(first, len(evs) - CAL_MAX)
            evs = evs[first:first + CAL_MAX]
        return {"v": 1, "now": j["now"], "events": evs}

    def _range(self, key, ttl, fn):
        with self.ranges_lock:
            if key not in self.ranges:
                if len(self.ranges) > 16:
                    self.ranges.clear()
                self.ranges[key] = Cached(ttl, fn)
            c = self.ranges[key]
        return c.get()

    def remind_days(self, days):
        def fn():
            j = self.run("reminders", str(days))
            if "error" in j:
                return {"v": 1, "error": j["error"]}
            items = [{"id": r["id"], "t": short(r["t"], TITLE_MAX), "due": r["due"], "done": r["done"],
                      "ts": r["ts"], "tm": bool(r.get("tm"))} for r in j["items"]]
            if len(items) > REMIND_RANGE_MAX:
                keep = sorted(range(len(items)), key=lambda i: (items[i]["done"], i))[:REMIND_RANGE_MAX]
                items = [items[i] for i in sorted(keep)]
            return {"v": 1, "items": items}
        return self._range(("remind", days), REMIND_CACHE_S, fn)

    def cal_days(self, start, days):
        def fn():
            j = self.run("events", str(start), str(days))
            if "error" in j:
                return {"v": 1, "error": j["error"]}
            evs = [{"s": e["s"], "dur": e["dur"], "all": bool(e.get("all")), "t": short(e["t"], TITLE_MAX),
                    "loc": short(e["loc"], LOC_MAX)} for e in j["events"]][:CAL_RANGE_MAX]
            return {"v": 1, "now": j["now"], "from": start, "days": days, "events": evs}
        return self._range(("cal", start, days), CAL_CACHE_S, fn)

    def complete(self, rid, done):
        j = self.run("complete", rid, "1" if done else "0")
        self.remind.clear()
        with self.ranges_lock:
            for key, c in self.ranges.items():
                if key[0] == "remind":
                    c.clear()
        return {"ok": bool(j.get("ok"))}


def make_handler(usage, weather, eventkit, weread):
    class Handler(BaseHTTPRequestHandler):
        def _json(self, code, obj):
            body = json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):  # noqa: N802
            url = urllib.parse.urlsplit(self.path)
            q = urllib.parse.parse_qs(url.query)
            if url.query and url.path == "/v1/weather":   # 带参数的加长版天气
                try:
                    hours = min(max(int(q.get("hours", ["12"])[0]), 1), 24)
                    days = min(max(int(q.get("days", ["7"])[0]), 1), 7)
                except ValueError:
                    return self._json(400, {"error": "bad request"})
                return self._safe(lambda: weather.payload_ext(hours, days))
            if url.query and url.path in ("/v1/cal", "/v1/remind"):   # 带参数的多天版本
                try:
                    days = min(max(int(q.get("days", ["1"])[0]), 1), 31)
                    if url.path == "/v1/cal":
                        start = int(q["from"][0])
                        return self._safe(lambda: eventkit.cal_days(start, days))
                    return self._safe(lambda: eventkit.remind_days(days))
                except (ValueError, KeyError):
                    return self._json(400, {"error": "bad request"})
            if self.path == "/v1/token":
                try:
                    self._json(200, usage.token_payload())
                except Exception as e:  # 日志格式变了也不至于让服务挂掉
                    print(f"token 汇总失败: {e!r}", file=sys.stderr)
                    self._json(500, {"error": "token"})
            elif self.path == "/v1/weather":
                self._safe(weather.payload)
            elif self.path == "/v1/remind":
                self._safe(eventkit.remind.get)
            elif self.path == "/v1/cal":
                self._safe(eventkit.cal.get)
            elif self.path == "/v1/weread":
                self._safe(weread.payload)
            elif self.path == "/v1/health":
                self._json(200, {"ok": True})
            else:
                self._json(404, {"error": "not found"})

        def do_POST(self):  # noqa: N802
            if self.path != "/v1/remind/done":
                return self._json(404, {"error": "not found"})
            try:
                n = int(self.headers.get("Content-Length") or 0)
                req = json.loads(self.rfile.read(min(n, 1024)) or b"{}")
                rid, done = str(req["id"]), bool(req["done"])
            except (ValueError, KeyError, TypeError):
                return self._json(400, {"ok": False, "error": "bad request"})
            self._safe(lambda: eventkit.complete(rid, done))

        def _safe(self, fn):
            try:
                self._json(200, fn())
            except Exception as e:  # 数据源出意外也不至于让服务挂掉
                print(f"{self.path} 出错: {e!r}", file=sys.stderr)
                self._json(500, {"error": "internal"})

        def log_message(self, fmt, *args):
            print(f"{time.strftime('%H:%M:%S')} {self.client_address[0]} {fmt % args}", flush=True)

    return Handler


def norm_mac(mac):
    """统一成 aa:bb:…（arp 会省掉每段开头的 0）；不是 MAC 就抛 ValueError。"""
    parts = [int(p, 16) for p in mac.split(":")]
    if len(parts) != 6 or not all(0 <= p <= 255 for p in parts):
        raise ValueError(mac)
    return ":".join(f"{p:02x}" for p in parts)


def notify_target(text):
    """--notify 的参数：MAC 或 MAC@IP。"""
    mac, _, ip = text.partition("@")
    try:
        return norm_mac(mac), str(ipaddress.IPv4Address(ip)) if ip else None
    except ValueError:
        raise argparse.ArgumentTypeError(f"要写成 MAC 或 MAC@IP：{text}") from None


def arp_table():
    """{MAC: {IP, …}}，来自系统的 ARP 表；查不到就是空的。"""
    try:
        out = subprocess.run(["/usr/sbin/arp", "-an"], capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return {}
    table = {}
    for ip, mac in re.findall(r"\(([\d.]+)\) at ([0-9a-f:]+) ", out):
        try:
            table.setdefault(norm_mac(mac), set()).add(ip)
        except ValueError:
            pass
    return table


def beacon(port, beacon_port, stop, notify=()):
    msg = json.dumps({"svc": "passport-bridge", "v": 1, "port": port}).encode()
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    ips = {mac: {ip} if ip else set() for mac, ip in notify}   # 查到之前先用给定的 IP
    next_arp = 0.0
    while not stop.is_set():
        try:
            s.sendto(msg, ("255.255.255.255", beacon_port))
        except OSError as e:
            print(f"广播失败（没联网？）: {e}", file=sys.stderr)
        if ips and time.monotonic() >= next_arp:
            next_arp = time.monotonic() + ARP_EVERY_S
            table = arp_table()
            for mac in ips:   # 设备不在线时查不到，继续用上次的 IP
                ips[mac] = table.get(mac) or ips[mac]
        for ip in set().union(*ips.values()):
            try:
                s.sendto(msg, (ip, beacon_port))
            except OSError:   # 设备关机了，下一轮再试
                pass
        stop.wait(BEACON_EVERY_S)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=HTTP_PORT)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--beacon-port", type=int, default=BEACON_PORT)
    ap.add_argument("--no-beacon", action="store_true", help="不广播（只在本机测试接口时用）")
    ap.add_argument("--notify", type=notify_target, action="append", default=[], metavar="MAC[@IP]",
                    help="这台设备收不到广播，单独再发一份（可多次给）；IP 是还没在 ARP 表里查到时先试的地址")
    ap.add_argument("--pricing", type=Path, default=DEFAULT_PRICING)
    ap.add_argument("--once", action="store_true", help="打印一次 /v1/token 的结果就退出")
    ap.add_argument("--city", help="天气用的城市，如 深圳 或「深圳 · 南山」（显示在设备上）")
    ap.add_argument("--lat", type=float, help="天气位置的纬度（和 --lon 一起用，代替按城市名查）")
    ap.add_argument("--lon", type=float, help="天气位置的经度")
    ap.add_argument("--no-eventkit", action="store_true", help="不读提醒事项和日历")
    ap.add_argument("--weread-key", type=Path, default=DEFAULT_WEREAD_KEY, help="微信读书 API Key 文件")
    args = ap.parse_args()
    if (args.lat is None) != (args.lon is None):
        ap.error("--lat 和 --lon 要一起给")

    if not args.once:   # 早点查，省得读完日志才发现端口被占
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            if probe.connect_ex(("127.0.0.1", args.port)) == 0:
                sys.exit(f"端口 {args.port} 已经有程序在用。小服务一台 Mac 开一份就够，设备可以共用；"
                         "真要再开一份，用 --port 换个端口。")

    pricing = json.loads(args.pricing.read_text()) if args.pricing.is_file() else {}
    home = Path.home()
    claude_dirs = [d for d in (home / ".claude" / "projects", home / ".config" / "claude" / "projects") if d.is_dir()]
    usage = Usage(claude_dirs, home / ".codex" / "sessions", pricing)

    t0 = time.time()
    print("正在读取用量日志（第一次会久一点）…", flush=True)
    first = usage.token_payload()
    print(f"读完了，用时 {time.time() - t0:.1f} 秒。今天 {first['views'][0]['total']:,} tokens"
          f"{'，已配置价格' if pricing else '，没有价格文件，不显示费用'}", flush=True)
    if args.once:
        print(json.dumps(first, ensure_ascii=False, indent=2))
        return

    weather = Weather(args.city, args.lat, args.lon)
    eventkit = EventKit(not args.no_eventkit)
    weread = WeRead(args.weread_key)
    print("微信读书：找到 API Key" if weread.has_key() else
          f"微信读书：没有 API Key（设备上会提示）。在 weread.qq.com/r/weread-skills 拿到后存进 {args.weread_key}", flush=True)
    if not args.city and args.lat is None:
        print("没给 --city：设备上的天气会提示设置城市", flush=True)
    if eventkit.enabled and eventkit._binary():
        status = eventkit.run("status")
        ask = [cmd for key, cmd in (("reminders", "reminders"), ("calendars", "events"))
               if status.get(key) == "notDetermined"]
        if ask:   # 趁人在 Mac 前把授权框弹出来（后台等，不耽误服务启动）
            print("提醒事项 / 日历还没授权：请在弹出的窗口里点「允许」", flush=True)
            threading.Thread(target=lambda: [eventkit.run(c) for c in ask], daemon=True).start()
        if any(v in ("denied", "restricted") for v in status.values()):
            print(f"提醒事项 / 日历的授权状态：{status}；在「系统设置 › 隐私与安全性」里允许这个终端", flush=True)

    stop = threading.Event()
    if not args.no_beacon:
        threading.Thread(target=beacon, args=(args.port, args.beacon_port, stop, args.notify), daemon=True).start()
    server = ThreadingHTTPServer((args.bind, args.port), make_handler(usage, weather, eventkit, weread))
    print(f"Mac 小服务已启动：http://{socket.gethostname()}:{args.port}/v1/"
          f"{'' if args.no_beacon else f'，每 {BEACON_EVERY_S} 秒在 UDP {args.beacon_port} 广播'}。Ctrl+C 退出。", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        server.server_close()


if __name__ == "__main__":
    main()
