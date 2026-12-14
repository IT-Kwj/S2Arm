# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""启动器出安卓包 + 推到已连接的手机（缺省开：12-04 维护者定 0.7.0 开放（Beta）；S2A_ANDROID_EXPORT=0 仍可关，只读这一处；参照 0.6.0 通用壳 program_pack.enabled 的做法）。

开关只在这里读一处：前端不自己读，靠 androidDevices 作业回报的 enabled 决定安卓卡开不开（关着时两端照旧「即将推出」）。

作业：
  androidDevices  → {enabled, adb, devices: [{serial, state, model}][, adbError: {code, message}]}：adb devices -l；开关关着不碰 adb；
                  adb 拿不到 / 报错不让作业失败，照回 enabled、devices=[]，原因放 adbError
  android         出这款的两件套 <游戏库>/Android/<程序号>/<名字>.s2arm + <名字>.img（格式同 iOS；pack/targets/android/adapter.build →
                  oneclick.sh / oneclick_win --target android），请求带 installSerial 就接着把两个文件推进那台手机上通用 S2Arm App 的
                  「放这里导入」文件夹并拉起 App（push_to_phone）。不再出、也不再装每款一个的 APK。
                  带 installSerial 时，上次出的两件套还在、输入（选中原件 / 出包版本 / 预编引擎 / S 级优化 / 横图）与记录（交付文件夹 .android_export.json）
                  逐项相同、两个文件大小与修改时间没变 → 只推送，结果带 reused=True
通用 App（org.s2arm.android）随发版单独出、发版钥签；玩家电脑不需要 Gradle / NDK / JDK。直连描述符要的通用 App 编译器身份随引擎发
（<引擎>/Binaries/Android/engine/identity.json，android/tools/engine_template.py 产出）；引擎里没带就由 package.py 从已提交源码现算（开发树）。

adb：Android SDK 里有就用它，没有就从 Google 官方地址下载 platform-tools 放进 ~/.s2arm/android/platform-tools（只下一次，tools/shared_paths.tsv 登记）。
"""
from __future__ import annotations
from core import make_dirs
import os
import re
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import hashlib
import urllib.request
import zipfile

from errors import Failure
import filelock
import layout

ON_BY_DEFAULT = True   # 12-04 维护者定 0.7.0 开放（Beta）；S2A_ANDROID_EXPORT=0 仍可关，只读这一处
PLATFORM_TOOLS_URL = "https://dl.google.com/android/repository/platform-tools-latest-{os}.zip"
ADB_EXE = "adb.exe" if os.name == "nt" else "adb"


def enabled():
    """安卓出包开没开。读作业进程自己的环境（c.env() 会清掉 S2A_*，从那里读永远是缺省，同 program_pack.enabled）。"""
    v = os.environ.get("S2A_ANDROID_EXPORT", "")
    return v == "1" if v in ("0", "1") else ON_BY_DEFAULT


def toolchain_dir():
    """玩家机上安卓出包自己的目录（下载的 platform-tools）。不放开发机人手预装的只读工具链目录（tools/shared_paths.tsv 里登记为脚本不写）"""
    return Path.home() / ".s2arm" / "android"


def engine_dir(c):
    """预编引擎目录：发版随引擎带的 <引擎>/Binaries/Android/engine（里面的 identity.json 是通用 App 里直连编译器的构建身份）；
    开发树没有它，可用作业进程环境 S2A_ANDROID_ENGINE 指一份（android/tools/engine_template.py 出的目录）。都没有 → None，package.py 从源码现算。"""
    d = Path(c.engine) / "Binaries" / "Android" / "engine"
    if (d / "identity.json").is_file():
        return d
    dev = os.environ.get("S2A_ANDROID_ENGINE")
    return Path(dev) if dev and (Path(dev) / "identity.json").is_file() else None


def _sdk_adb():
    homes = [os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT")]
    if sys.platform == "darwin":
        homes.append(str(Path.home() / "Library/Android/sdk"))
    elif os.name == "nt":
        homes.append(os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk"))
    else:
        homes.append(str(Path.home() / "Android/Sdk"))
    for home in filter(None, homes):
        adb = Path(home) / "platform-tools" / ADB_EXE
        if adb.is_file():
            return adb
    return None


def find_adb():
    own = toolchain_dir() / "platform-tools" / ADB_EXE
    if own.is_file():
        return own
    return _sdk_adb() or (Path(shutil.which("adb")) if shutil.which("adb") else None)


def fetch_adb(c=None):
    """下载 Google 官方 platform-tools（约 10 MB）解进 ~/.s2arm/android/platform-tools；已有就直接用。"""
    adb = find_adb()
    if adb:
        return adb
    system = {"darwin": "darwin", "win32": "windows"}.get(sys.platform, "linux")
    root = toolchain_dir()
    make_dirs(root)
    with filelock.held(root / "platform-tools.lock", wait_s=300):
        own = root / "platform-tools" / ADB_EXE
        if own.is_file():
            return own
        if c is not None:
            c.begin("下载安卓调试工具（adb）")
        url = PLATFORM_TOOLS_URL.format(os=system)
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            archive = Path(tmp) / "platform-tools.zip"
            try:
                with urllib.request.urlopen(url, timeout=120) as response, archive.open("wb") as out:
                    shutil.copyfileobj(response, out)
                with zipfile.ZipFile(archive) as z:
                    z.extractall(tmp)
            except (OSError, zipfile.BadZipFile) as error:
                raise Failure(f"下载安卓调试工具（adb）失败：{error}。检查网络后重试；也可以自己装 Android SDK Platform-Tools。",
                              code="adb_download_failed") from None
            extracted = Path(tmp) / "platform-tools"
            if not (extracted / ADB_EXE).is_file():
                raise Failure("下载的 platform-tools 里没有 adb。", code="adb_download_failed")
            if os.name != "nt":
                for name in ("adb", "fastboot"):
                    p = extracted / name
                    if p.is_file():
                        p.chmod(0o755)
            os.replace(extracted, root / "platform-tools")
    return own


def list_devices(adb, timeout=30):
    """adb devices -l → [{serial, state, model}]；state 原样（device / unauthorized / offline），未授权的也列出来让玩家看到。
    timeout：诊断包（library.phone_apps）给 5 秒，不让读手机拖住上传"""
    kw = dict(capture_output=True, text=True, timeout=timeout)
    if os.name == "nt":
        kw["creationflags"] = 0x08000000   # CREATE_NO_WINDOW
    out = subprocess.run([str(adb), "devices", "-l"], **kw)
    if out.returncode:
        raise Failure("adb devices 失败：" + (out.stderr or out.stdout).strip()[:300], code="adb_failed")
    devices = []
    for line in out.stdout.splitlines()[1:]:
        parts = line.split()
        if len(parts) < 2:
            continue
        info = dict(p.split(":", 1) for p in parts[2:] if ":" in p)
        devices.append(dict(serial=parts[0], state=parts[1], model=info.get("model", "").replace("_", " ")))
    return devices


def adb_error(error):
    """adb 拿不到 / 列不出手机的原因 → {code, message}（Failure 用它自己的码和上屏句；其余：锁等超时、adb 起不来、超时，按 adb_failed 带原文）"""
    if isinstance(error, Failure):
        return dict(code=error.code, message=str(error))
    return dict(code="adb_failed", message=f"adb 出错：{type(error).__name__}: {error}"[:300])


def devices_job(c):
    """开关只决定 enabled；adb 只管「推到哪台手机」那一行：拿不到 adb、adb devices 报错都照回 enabled=True，devices=[]，
    原因放 adbError = {code, message}（code 为 adb_download_failed / adb_failed），界面在手机那一行提示、给重试。adb 正常时没有 adbError 键。
    请求带 games=true（手机总控台，12-05）：每台已连好（state=device）的手机再带 appInstalled / appVersion / games（phone_games）"""
    if not enabled():
        return dict(enabled=False, adb=None, devices=[])
    adb = None
    try:
        adb = fetch_adb(c)
        devices = list_devices(adb)
        if (getattr(c, "r", None) or {}).get("games"):
            library = library_packs(c)
            for d in devices:
                if d["state"] == "device":
                    d.update(phone_games(adb, d["serial"], library))
        return dict(enabled=True, adb=str(adb), devices=devices)
    except Exception as error:   # 什么原因都不许让作业失败：失败了前端就把安卓卡锁成「即将推出」，玩家连两个文件都出不了
        return dict(enabled=True, adb=str(adb) if adb else None, devices=[], adbError=adb_error(error))


IMG_HEADER = 136   # pack/img.py HDR（<8sII16s64s5Q）：magic 8 + 格式 4 + 保留 4 + 程序号 16 + 资源包号 64 + 5×8


def img_pack_id(head):
    """IMG 头（前 136 字节）→ 资源包号；不是 IMG → None"""
    if len(head) < IMG_HEADER or head[:8] != b"S2AIMG01":
        return None
    return head[32:96].rstrip(b"\0").decode("ascii", "replace") or None


def library_packs(c):
    """游戏库里出过安卓两件套的款 → {程序号: {name, packId, packedBy}}（catalog_status 认可的那一对；读 .img 头取资源包号）"""
    out = {}
    try:
        games = c.catalog()["games"]
    except Exception:
        return out
    for game in games:
        gid = game["id"].upper()
        entry = dict(name=game.get("name") or "", packId=None, packedBy=None)
        status = catalog_status(c, game, None)
        if status:
            try:
                with open(status["img"], "rb") as f:
                    entry.update(packId=img_pack_id(f.read(IMG_HEADER)), packedBy=status["packedBy"])
            except OSError:
                pass
        out[gid] = entry
    return out


def app_version(adb, serial, timeout=60):
    """这台手机上通用 App 的 (versionName, versionCode)：dumpsys package 原值，读不到的项为 None（没装 / adb 出错一样）。
    手机总控台与诊断包（library.phone_apps）共用"""
    rc, text = _adb(adb, serial, "shell", "dumpsys", "package", APP_PACKAGE, timeout=timeout)
    if rc != 0:
        return None, None
    name, code = re.search(r"versionName=(\S+)", text), re.search(r"versionCode=(\d+)", text)
    return (name.group(1) if name else None), (int(code.group(1)) if code else None)


def phone_games(adb, serial, library):
    """手机总控台（12-05）：这台手机上通用 App 装没装、版本、导入过哪些游戏。
    游戏：App 导入时把 game.img 放在 媒体目录/games/<程序号>/game.img（TwoFileImport.install，adb 不用权限就能读）；
    读每份的 IMG 头取资源包号，与游戏库这一款的两件套（library_packs）比：相同 = matchesLibrary 真（手机上就是库里这一版），
    库里没出过安卓包 → None。读不到的一律当没有，不让作业失败"""
    rc, text = _adb(adb, serial, "shell", "pm", "path", APP_PACKAGE, timeout=60)
    installed = rc == 0 and "package:" in text
    version = app_version(adb, serial)[0] if installed else None
    games = []
    root = f"/sdcard/Android/media/{APP_PACKAGE}/games"
    rc, text = _adb(adb, serial, "shell",
                    f'for d in {root}/*/; do echo "== $d"; od -An -tx1 -N{IMG_HEADER} "${{d}}game.img" 2>/dev/null; done', timeout=120)
    if installed and rc == 0:
        for block in text.split("== ")[1:]:
            head, _, body = block.partition("\n")
            gid = head.strip().rstrip("/").rsplit("/", 1)[-1].upper()
            if not re.fullmatch(r"[0-9A-F]{16}", gid):
                continue
            try:
                pid = img_pack_id(bytes.fromhex("".join(body.split())))
            except ValueError:
                pid = None
            if pid is None:
                continue
            lib = library.get(gid) or {}
            matches = None if not lib.get("packId") else lib["packId"] == pid
            games.append(dict(gameId=gid, name=lib.get("name") or "", packId=pid, matchesLibrary=matches,
                              packedBy=lib.get("packedBy") if matches else None))
    return dict(appInstalled=installed, appVersion=version, games=sorted(games, key=lambda g: g["gameId"]))


APP_PACKAGE = "org.s2arm.android"   # 通用 S2Arm 安卓 App 的包名
IMPORT_DIR = f"/sdcard/Android/media/{APP_PACKAGE}/放这里导入"   # App 扫的导入文件夹（getExternalMediaDirs()[0]/放这里导入/，App 读写免权限）  # 非玩家句
INSTALL_REASONS = ("unauthorized", "offline", "storage", "app_missing", "stalled", "adb_missing", "other")   # android_install_failed 的 facts.reason
#   adb_missing：推送那一步拿不到 adb（下载失败、锁等超时），不经 install_reason 按原文判，build_job 直接给；前端认不出时按 other


def install_reason(text, app_found=True):
    """推到手机失败的原因（纯函数，按 adb 原文判）→ INSTALL_REASONS 之一：
    unauthorized（没允许 USB 调试）/ offline（断开、找不到设备）/ storage（手机空间不足）/ app_missing（pm path 查不到通用 App）/
    stalled（adb_watch 判的：很久没有进展，或装机超过按包大小算的时限）/ other"""
    if (text or "").startswith(STALLED):
        return "stalled"
    low = (text or "").lower()
    if "unauthorized" in low:
        return "unauthorized"
    if any(k in low for k in ("device offline", "not found", "no devices")):
        return "offline"
    if any(k in low for k in ("no space left", "enospc")) or "空间不足" in (text or ""):
        return "storage"
    if not app_found:
        return "app_missing"
    return "other"


def _adb(adb, serial, *args, timeout=600):
    """adb -s <序列号> …  → (退出码, 合并后的原文)。
    shell 后面多个参数：adb 会用空格拼成一条命令交给手机上的 sh 再拆，这里先按 shell 规则整条引好（shlex.join），
    带空格的路径仍是一个参数、元字符不被解释（12-09 vivo：「D2R Mobile」被拆成两段）。shell 后只给一条命令串 = 调用方手写的脚本，原样交出"""
    args = [str(a) for a in args]
    if args[:1] == ["shell"] and len(args) > 2:
        args = ["shell", shlex.join(args[1:])]
    kw = dict(capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)
    if os.name == "nt":
        kw["creationflags"] = 0x08000000   # CREATE_NO_WINDOW
    try:
        out = subprocess.run([str(adb), "-s", serial, *args], **kw)
    except subprocess.TimeoutExpired as e:
        return 1, f"adb 超时：{e}"  # 非玩家句
    except OSError as e:
        return 1, f"adb 起不来：{e}"  # 非玩家句
    return out.returncode, (out.stdout or "") + (out.stderr or "")


STALLED = "adb 没有进展："   # adb_watch 主动停下时原文的开头（install_reason 认它）  # 非玩家句
QUIET = 300                 # 推送：手机上的大小连续这么多秒没变才算卡死。只要还在涨，推多久都不停（大包慢线要几十分钟）
QUIET_POLL = 10             # 隔多少秒看一次手机上的大小


def phone_bytes(adb, serial, path):
    """手机上这个文件 / 目录现在占多少（du，KiB）；问不到回 None（断开、adb 没反应都算没进展）"""
    rc, text = _adb(adb, serial, "shell", _sh("du", "-sk", path) + " 2>/dev/null", timeout=60)
    head = text.split()[:1]
    return int(head[0]) if rc == 0 and head and head[0].isdigit() else None


def adb_watch(adb, serial, *args, grows=None, limit=None):
    """跑一条会很久的 adb（install / push），卡死就停 → (退出码, 合并后的原文)。
    grows：手机上会变大的那个路径，QUIET 秒没变化就停；limit：总时限（秒），给看不到进度的 install 用。两样至少给一样。
    停下时原文以 STALLED 开头，写清停在哪、等了多久"""
    assert grows or limit
    kw = dict(stdin=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    if os.name == "nt":
        kw["creationflags"] = 0x08000000   # CREATE_NO_WINDOW
    with tempfile.TemporaryFile() as log:   # 输出进文件：不读管道，写满了也不会把 adb 堵住
        try:
            proc = subprocess.Popen([str(adb), "-s", serial, *map(str, args)], stdout=log, **kw)
        except OSError as e:
            return 1, f"adb 起不来：{e}"  # 非玩家句
        start = moved = time.monotonic()
        size, why = None, None
        try:
            while why is None:
                try:
                    proc.wait(timeout=QUIET_POLL)
                    break
                except subprocess.TimeoutExpired:
                    pass
                if limit and time.monotonic() - start >= limit:
                    why = f"{args[0]} 跑了 {int(time.monotonic() - start)} 秒还没完（时限 {int(limit)} 秒）"  # 非玩家句
                elif grows:
                    now = phone_bytes(adb, serial, grows)
                    if now is not None and now != size:
                        size, moved = now, time.monotonic()
                    elif time.monotonic() - moved >= QUIET:
                        why = f"{args[0]} 连续 {int(time.monotonic() - moved)} 秒没写进去，手机上停在 {'问不到' if now is None else f'{now} KiB'}（{grows}）"  # 非玩家句
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
        log.seek(0)
        out = log.read().decode("utf-8", "replace")
    return (1, f"{STALLED}{why}\n{out}") if why else (proc.returncode, out)


def install_limit(apk):
    """adb install 的时限：看不到进度，按包大小算——10 分钟给手机上点确认和安装，外加每 MiB 1 秒传输"""
    return 600 + (Path(apk).stat().st_size >> 20)


def push_to_phone(adb, serial, s2arm, img, folder, progress=None):
    """两件套推进手机上通用 App 的「放这里导入」文件夹，再拉起 App（App 启动 / 回前台时扫这个文件夹导入）。
    先 pm path 查通用 App 在不在：不在就不推也不拉起（app_missing）。失败 → Failure android_install_failed，facts = {reason, serial, s2arm, img, folder}"""
    def fail(text, app_found=True):
        raise Failure("安卓包已出好，装到手机没成功。", code="android_install_failed", internal=text[-600:],
                      facts=dict(reason=install_reason(text, app_found), serial=serial, s2arm=str(s2arm), img=str(img), folder=str(folder)))
    rc, text = _adb(adb, serial, "shell", "pm", "path", APP_PACKAGE, timeout=60)
    if rc or "package:" not in text:
        fail(text, app_found=False)
    rc, text = _adb(adb, serial, "shell", "mkdir", "-p", IMPORT_DIR, timeout=60)
    if rc:
        fail(text)
    # progress(已推字节, 总字节)：两个文件合计，每核对上一块报一次（#3081：大包推送几十分钟界面一动不动，玩家只能 adb shell ls 看文件涨）
    sizes = [Path(x).stat().st_size for x in (img, s2arm)] if progress else [0, 0]
    for k, path in enumerate((img, s2arm)):   # .img 先、.s2arm 后：App 认 .s2arm 时同批的 .img 已在
        on = (lambda done, b=sum(sizes[:k]): progress(b + done, sum(sizes))) if progress else None
        try:
            text = push_resumable(adb, serial, Path(path), f"{IMPORT_DIR}/{Path(path).name}", on)
        except OSError as error:
            text = f"读不了电脑上的 {path}：{type(error).__name__}: {error}"  # 非玩家句
        if text is not None:
            fail(text)
    rc, text = _adb(adb, serial, "shell", "monkey", "-p", APP_PACKAGE, "-c", "android.intent.category.LAUNCHER", "1", timeout=60)
    if rc:
        fail(text)


PUSH_CHUNK = 256 << 20   # 分块：每块推满就核这一块的 sha256，对不上只重推这一块。必须是 1 MiB 的整数倍（手机上按 dd bs=1M 取块）
PUSH_STALLS = 5          # 连续这么多轮一个字节都没写进去才放弃（有进展就清零）
PUSH_BAD = 3             # 同一块连续这么多次推满后校验对不上才放弃（线 / 接口在坏数据，重推也没用）


def _sh(*words):
    return " ".join(shlex.quote(str(w)) for w in words)


def _remote_size(adb, serial, path):
    rc, text = _adb(adb, serial, "shell", _sh("stat", "-c", "%s", path) + " 2>/dev/null", timeout=60)
    return int(text.strip()) if rc == 0 and text.strip().isdigit() else None


def _feed(adb, serial, local, part, off, n):
    """本地 [off, off+n) 字节经 adb exec-in 追加到手机上的 part → (退出码, adb 原文)。断开 / 写失败 rc≠0，写进去多少由调用方回读手机上的大小定。
    本地文件打不开 / 读出错照抛 OSError（#3147：原先和 adb 断开一起吞掉，玩家只看到「没有进展」）"""
    kw = dict(stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if os.name == "nt":
        kw["creationflags"] = 0x08000000   # CREATE_NO_WINDOW
    try:
        # 重定向符不能过 shlex.quote（会成 '>>'，手机上变成 cat 读名叫 >> 的文件）；exec-in 不回传远端退出码，写进去多少只认回读的大小
        proc = subprocess.Popen([str(adb), "-s", serial, "exec-in", "cat >> " + shlex.quote(part)], **kw)
    except OSError as e:
        return 1, f"adb 起不来：{e}"  # 非玩家句
    try:
        with open(local, "rb") as f:
            f.seek(off)
            left = n
            while left:
                b = f.read(min(left, 1 << 20))
                if not b:
                    break
                try:
                    proc.stdin.write(b)
                except OSError:
                    break   # adb 先断：原因在它的输出里
                left -= len(b)
    except OSError:
        proc.kill()
        proc.communicate()
        raise
    # stdin 不自己关、交给 communicate 冲刷再关（它吞 BrokenPipeError）。先关了的话，Python 3.12 及以前（应用内置 3.12.16）的
    # communicate 照样冲刷这个已关的管道，抛 ValueError「flush of closed file」，每块都崩
    try:
        out, _ = proc.communicate(timeout=max(300, n >> 20))   # 至少按 1 MiB/s 给时限
    except subprocess.TimeoutExpired:
        proc.kill()
        return 1, "adb 推送超时"  # 非玩家句
    out = out.decode("utf-8", "replace") if isinstance(out, bytes) else (out or "")
    return proc.returncode, out


PIECE = "/data/local/tmp/s2a_push_piece"   # 换 adb push 传时，这一段在手机上的落脚点（拼进 .part 后即删）


def _feed_sync(adb, serial, local, part, off, n):
    """#3175：exec-in 写不进去时的另一条路——这一段先 adb push 到 PIECE，再在手机上接到 part 末尾 → (退出码, 原文)。
    exec-in 不回传手机那头的报错（玩家推到一半停住，诊断里只有「没有进展」）；push 和 shell 都带原文，接不上时知道为什么"""
    fd, tmp = tempfile.mkstemp(prefix="s2a-push-")
    try:
        with os.fdopen(fd, "wb") as out, open(local, "rb") as f:
            f.seek(off)
            left = n
            while left:
                b = f.read(min(left, 1 << 20))
                if not b:
                    break
                out.write(b)
                left -= len(b)
        rc, text = _adb(adb, serial, "push", tmp, PIECE, timeout=max(300, n >> 20))
        if rc:
            return rc, text
        return _adb(adb, serial, "shell", _sh("cat", PIECE) + " >> " + shlex.quote(part), timeout=max(120, n >> 20))
    finally:
        os.unlink(tmp)
        _adb(adb, serial, "shell", _sh("rm", "-f", PIECE), timeout=60)


def _chunk_matches(adb, serial, local, part, off, n):
    """手机上 part 的 [off, off+n) 与本地同位置字节的 sha256 一致？off 是 1 MiB 的整数倍（块起点）"""
    with open(local, "rb") as f:
        f.seek(off)
        h = hashlib.sha256()
        left = n
        while left:
            b = f.read(min(left, 1 << 20))
            if not b:
                break
            h.update(b)
            left -= len(b)
    rc, text = _adb(adb, serial, "shell", _sh("dd", "if=" + part, "bs=1048576", f"skip={off >> 20}") + " 2>/dev/null | "
                    + _sh("head", "-c", n) + " | sha256sum", timeout=max(120, n >> 20))
    return rc == 0 and text.split()[:1] == [h.hexdigest()]


def push_resumable(adb, serial, local, remote, on_progress=None):
    """#2909：把 local 推成手机上的 remote，分块推、每块核 sha256、断了续传不整份重来 → 成功 None，失败返回 adb 原文。
    先写导入文件夹里的隐藏文件 .<名字>.<字节数>-<修改时间>.part（App 只认 .s2arm / .img、跳过点开头的，半截永远不会被当成包），
    按 PUSH_CHUNK 分块经 exec-in 追加；断在块中间时回读手机上的实际大小，从那里接（已写进去的不重送）。
    每块推满就比手机上这一块和本地同位置的 sha256：对得上再推下一块，对不上把 .part 截回块起点只重推这一块（玩家实测：
    大文件偶发写坏，分块推完比对 sha256 能兜住）。所有块都对上 = 整个文件逐字节核过，才同目录改名成正式名。
    上次没推完留下的同源 .part 走同一套：已写满的块逐块核，坏的从那块起重推；换了源文件留下的 .part 删掉。
    一轮一个字节都没写进去，下一轮换另一条路（_feed / _feed_sync 交替）。连续 PUSH_STALLS 轮没有任何进展、或同一块连续 PUSH_BAD 次校验不一致才放弃。"""
    st = local.stat()
    size = st.st_size
    folder, name = remote.rsplit("/", 1)
    part = f"{folder}/.{name}.{size}-{int(st.st_mtime)}.part"
    rc, text = _adb(adb, serial, "shell", _sh("ls", "-a", folder), timeout=60)
    stale = [f"{folder}/{x}" for x in text.split() if x.startswith(f".{name}.") and x.endswith(".part") and f"{folder}/{x}" != part] if rc == 0 else []
    have = _remote_size(adb, serial, part) or 0
    if have > size:
        stale.append(part)
        have = 0
    if stale:
        _adb(adb, serial, "shell", _sh("rm", "-f", *stale), timeout=60)
    ok, bad, stalls, last = 0, 0, 0, ""   # ok：已核对上的前缀（块边界）
    while ok < size:
        end = min(ok + PUSH_CHUNK, size)
        while have < end:
            rc, text = (_feed_sync if stalls % 2 else _feed)(adb, serial, local, part, have, end - have)   # 没写进去就换另一条路，两条路交替试
            last = text.strip() or last   # 这一轮没原文不盖掉上一轮的
            now = _remote_size(adb, serial, part)
            if now is not None and now > end:   # 不该发生（同一份只有本进程在写）：截回已核对的前缀重来
                _adb(adb, serial, "shell", _sh("truncate", "-s", ok, part), timeout=60)
                now = ok
            if now is not None and now > have:
                have, stalls, last = now, 0, ""
                continue
            stalls += 1
            if stalls > PUSH_STALLS:
                return last or "adb 推送没有进展"  # 非玩家句
            _adb(adb, serial, "wait-for-device", timeout=60)
            time.sleep(min(2 * stalls, 10))
            if now is None:
                have = _remote_size(adb, serial, part) or 0
        if _chunk_matches(adb, serial, local, part, ok, end - ok):
            ok, bad = end, 0
            if on_progress:
                on_progress(ok)   # 只报核对上的前缀：推了没核对的不算进度
            continue
        bad += 1
        if bad >= PUSH_BAD:
            return f"推到手机的第 {ok >> 20} MiB 起这一块连续 {bad} 次校验不一致（sha256）"  # 非玩家句
        rc, text = _adb(adb, serial, "shell", _sh("truncate", "-s", ok, part), timeout=60)
        if rc:
            return text or "截断失败"  # 非玩家句
        have = ok
    rc, text = _adb(adb, serial, "shell", _sh("mv", "-f", part, remote), timeout=60)
    if rc:
        return text or "改名失败"  # 非玩家句
    return None


def build_job(c):
    if not enabled():
        raise Failure("安卓出包还没开放。", code="android_disabled")
    sys.path.insert(0, str(c.engine))
    import downstream
    # 玩家选了下游深度方案、方案登记了安卓：这一单不走一键出包，改用下游做包工具出导入包 + 登记的那份 APK（pack/jobs/downstream.py）
    scheme = downstream.requested(c, dict(id=c.r.get("gameId") or ""), "android")
    if scheme and downstream.target(scheme, "android"):
        return _build_downstream(c, scheme)
    from pack.targets.android import adapter
    extra = {}
    engine = engine_dir(c)
    if engine:
        extra["S2A_ANDROID_ENGINE"] = str(engine)
    # 商店横图（游戏库元数据，导入时抓好放在这款文件夹，同 iOS ipa.py 的 --banner）：交给安卓出包放进包里的 banner.jpg，
    #   手机上游戏库页（GameLibrary.java）横图优先、没有才退回 icon.jpg
    #   导入后马上出包会赶在后台抓横图前面（#2913：包里永远是方图标），先等 / 补抓这一款（library.banner_for_export，有上限、抓不到照出）
    import library
    banner = library.banner_for_export(c, c.r.get("gameId") or "")
    if banner is not None:
        extra["S2A_ANDROID_BANNER"] = str(banner)
    serial = c.r.get("installSerial") or None
    inputs = export_inputs(c, extra)
    # 整单进度：与打 iPhone 包同一套里程碑（milestones.py；体积口径同 ipa.py：选中的原件按 sha256 去重后求和），成功后各段实测记进本机历史
    import milestones as ms
    gid = c.r.get("gameId") or ""
    size_gb = _size_gb(c, gid)
    if serial:   # 「推到手机」：上次出的两件套还在、和游戏库这一款现在的输入对得上，就只推送，不整单重出（12-04）
        done = reusable(c, inputs)
        if done:
            print(f"[s2a] 两件套和上次出包时的输入一致、文件没动过，只推送：{done['s2arm']}", file=sys.stderr, flush=True)  # 非玩家句
            ms.plan(c, size_gb, "android_repush")
            ms.enter(c, "push")
            _push(c, serial, done)
            ms.record(c, size_gb, gameId=gid)
            return dict(done, installedSerial=serial, reused=True)
    ms.plan(c, size_gb, "android_push" if serial else "android_dual")
    ms.enter(c, "unpack")
    lines = ms.OneclickLines(c, Path(c.library) / "Android" / gid / "roots", "android")   # 一键出包逐行输出 → 里程碑（同打 iPhone 包；产物根在交付文件夹的 roots/）
    try:
        result = adapter.build(c, extra_env=extra, on_line=lines)   # 两件套照出：出包不用 adb，adb 下不到也不能拦在出包前
    finally:
        lines.close()
    remember(result, inputs)
    if serial:
        ms.enter(c, "push")
        _push(c, serial, result)
    ms.record(c, size_gb, gameId=gid)
    return dict(result, installedSerial=serial)


def _build_downstream(c, scheme):
    """下游深度方案的安卓一单（不走 adapter.build / 一键出包）：下游做包工具出导入包 + 登记的那份 APK（downstream.build_android），
    请求带 installSerial 就接着装到那台手机（装 APK、推游戏资源与导入包、拉起 App；downstream.install_android）。
    里程碑与「推到手机」同原版路线：只少了中间几步（安卓一份计划 android_downstream / _push）"""
    import downstream
    import milestones as ms
    gid = (c.r.get("gameId") or "").upper()
    game = next((g for g in c.catalog()["games"] if g["id"].upper() == gid), None)
    if not game:
        raise Failure("游戏库里没有这款游戏。")
    serial = c.r.get("installSerial") or None
    size_gb = _size_gb(c, gid)
    result = downstream.build_android(c, game, scheme, keep_input=bool(serial))
    try:
        if serial:
            ms.enter(c, "push")
            result.update(installedSerial=serial, installed=downstream.install_android(c, serial, result["downstream"]))
    finally:
        downstream.release_android_input(result["downstream"])   # 展开的 RomFS 是一整份游戏资源（5.6 GB）：装机完就删
    ms.record(c, size_gb, gameId=gid)
    return result


def _size_gb(c, gid):
    """这款选中的原件体积（GB，同 ipa.py：按 sha256 去重后求和）；游戏库里没这款 → 0（adapter.build 接着报「游戏库里没有这款游戏」）"""
    from library import selected_packages
    game = next((g for g in c.catalog()["games"] if g["id"] == gid), None)
    return sum(p.get("size", 0) for p in {p["sha256"]: p for p in selected_packages(game)}.values()) / 1e9 if game else 0.0


RECEIPT = ".android_export.json"   # 交付文件夹（<游戏库>/Android/<程序号>/）里记这一单的输入身份与两件套的大小 / 修改时间


def export_inputs(c, extra):
    """这款这次出包的输入身份（纯数据，能比）：选中的原件（类型 / 程序号 / 版本 / 身份 / 大小）、出包版本（界面版本字 + 提交号）、
    预编引擎 identity.json、S 级优化开关、商店横图（大小 + 修改时间）。哪样取不到 → None（不复用，照常出）"""
    try:
        gid = (c.r.get("gameId") or "").upper()
        game = next(g for g in c.catalog()["games"] if g["id"].upper() == gid)
        banner = extra.get("S2A_ANDROID_BANNER")
        st = os.stat(banner) if banner else None
        return dict(v=1, gameId=gid, packages=_packages(game), **shared_inputs(c),
                    sgrade=c.r.get("sgrade") is not False, banner=[st.st_size, st.st_mtime_ns] if st else None)
    except Exception:
        return None


def _packages(game):
    """选中的原件（类型 / 程序号 / 版本 / 身份 / 大小）：出包记录与游戏库「要不要重出」同用这一份口径"""
    from space_rule import selected_packages
    return [[p.get("type"), p.get("titleId"), p.get("version"), p.get("sha256"), p.get("size")] for p in selected_packages(game)]


def shared_inputs(c):
    """各款共用的输入身份：出包版本（界面版本字 + 提交号）、预编引擎 identity.json 的 sha256（没带引擎 → 空串）"""
    import hashlib
    import core
    engine = engine_dir(c)
    ident = hashlib.sha256((engine / "identity.json").read_bytes()).hexdigest() if engine else ""
    return dict(packedBy=core.packed_by(c.engine), engine=ident)


def _stamp(path):
    st = os.stat(path)
    return [str(path), st.st_size, st.st_mtime_ns]


def remember(result, inputs):
    """出好后在交付文件夹记一笔（原子写）；记不成不影响这一单（下次照常重出）"""
    if inputs is None:
        return
    try:
        import json
        folder = Path(result["folder"])
        data = dict(inputs=inputs, s2arm=_stamp(result["s2arm"]), img=_stamp(result["img"]))
        tmp = folder / f".{RECEIPT}.{os.getpid()}.tmp"
        tmp.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
        os.replace(tmp, folder / RECEIPT)
    except Exception as error:
        print(f"[s2a] 出包记录没写成（下次推送会重出）：{type(error).__name__}: {error}", file=sys.stderr, flush=True)  # 非玩家句


def reusable(c, inputs):
    """上次出的两件套能不能直接推：记录在、输入逐项相同、两个文件都在且大小 / 修改时间没变 → 作业结果（同 adapter.build 的字段）；否则 None"""
    if inputs is None:
        return None
    try:
        import json
        folder = Path(c.library) / "Android" / inputs["gameId"]
        rec = json.loads((folder / RECEIPT).read_text(encoding="utf-8"))
        if rec.get("inputs") != inputs:
            return None
        s2arm, img = Path(rec["s2arm"][0]), Path(rec["img"][0])
        if s2arm.parent != folder or img.parent != folder or _stamp(s2arm) != rec["s2arm"] or _stamp(img) != rec["img"]:
            return None
        return dict(target="android", s2arm=str(s2arm), img=str(img), folder=str(folder),
                    outputBytes=s2arm.stat().st_size + img.stat().st_size)
    except Exception:
        return None


def catalog_status(c, game, shared):
    """游戏库目录里这款的安卓状态（12-05，0.7.2 两端库卡「已出安卓包」标记与「更新这款」用；作业层算一处，两端只读）：
    没出过、记录不在或两件套被删 / 动过 → None；否则 {s2arm, img, folder, packedBy, at, update}。
    update = 和上次出包比变了的输入：game（选中的原件 / 更新版本）、launcher（出包版本）、engine（预编引擎）；空 = 不用重出。
    shared 是 shared_inputs(c)（读库时各款共用，只算一次）；取不到 → 不判 launcher / engine。
    S 级优化开关、商店横图不进 update：前者是玩家每次出包时选的，后者不影响能不能玩（「推到手机」复用仍按 export_inputs 全量比）"""
    try:
        import json
        folder = Path(c.library) / "Android" / game["id"].upper()
        rec = json.loads((folder / RECEIPT).read_text(encoding="utf-8"))
        s2arm, img = Path(rec["s2arm"][0]), Path(rec["img"][0])
        if s2arm.parent != folder or img.parent != folder or _stamp(s2arm) != rec["s2arm"] or _stamp(img) != rec["img"]:
            return None
        inputs = rec.get("inputs") or {}
    except Exception:
        return None
    update = []
    if inputs.get("packages") != _packages(game):
        update.append("game")
    if shared and inputs.get("packedBy") != shared["packedBy"]:
        update.append("launcher")
    if shared and inputs.get("engine") != shared["engine"]:
        update.append("engine")
    return dict(s2arm=str(s2arm), img=str(img), folder=str(folder), packedBy=inputs.get("packedBy") or {},
                at=rec["s2arm"][2] // 1_000_000_000, update=update)


def _push(c, serial, result):
    """推两件套（这一段的里程碑「推到手机」由 build_job 进）；推送那一步才取 adb，取不到按推送失败报（两个文件已出好，facts 带路径），reason=adb_missing"""
    try:
        adb = fetch_adb(c)
    except Exception as error:   # 推送那一步才取 adb；取不到按推送失败报（两个文件已出好，facts 带路径），reason=adb_missing
        info = adb_error(error)
        raise Failure("安卓包已出好，装到手机没成功。", code="android_install_failed", internal=f"{info['code']}: {info['message']}"[-600:],
                      facts=dict(reason="adb_missing", serial=serial, s2arm=str(result["s2arm"]), img=str(result["img"]),
                                 folder=str(result["folder"]))) from None
    push_to_phone(adb, serial, result["s2arm"], result["img"], result["folder"], progress=getattr(c, "progress", None))
