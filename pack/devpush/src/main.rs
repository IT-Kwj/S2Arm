// s2a-devpush：经 usbmuxd（USB 或 Wi-Fi）用 house_arrest VendContainer + AFC 读写已装 App 的容器（开发签名的 App 才允许）。
//   s2a-devpush <udid> <包名> put <本地文件> <容器内路径>   逐级建父目录后整文件写入
//   s2a-devpush <udid> <包名> get <容器内路径> <本地文件>
//   s2a-devpush <udid> <包名> ls <容器内目录>
//   s2a-devpush <udid> <包名> put-tar <清单> <本地根> <容器内路径>   清单里的文件（每行一个相对路径，UTF-8）边读边打成 pax tar 直接写进手机，不落临时 tar
//     先写 <容器内路径>.part，写完整才改名就位
//   s2a-devpush - - tar-local <清单> <本地根> <本地输出>          同一字节流写本地文件（单测 / 对照用，不连手机）
//   s2a-devpush <udid> <包名> tar-ok <容器内路径>                 推送包写完整了吗（同 pack_apply.c 契约 ③：大小是 512 的整倍、≥ 1024、末尾 1024 字节全零）：打印 ok / bad
//   s2a-devpush - - tar-ok-local <本地文件>                       同上，本地文件
//   s2a-devpush <udid> - install <ipa>               装已签名的 ipa（AFC 传到 PublicStaging + installation_proxy；测试台经转发的设备服务装机用，玩家装机走 Impactor）
//   s2a-devpush <udid> <包名> uninstall -               卸 App（连容器）：免费账号一台手机最多 3 个 App，测试台腾位用
//   s2a-devpush - - devices                              连着的设备（USB 在前）：每行一个 UDID
//   s2a-devpush <udid> - apps                          手机上装的用户 App：每行「包名<TAB>可执行文件名<TAB>团队号<TAB>版本<TAB>类别<TAB>有壳号<TAB>主屏名」（认别的工具装的 S2Arm）
//   s2a-devpush <udid> - pair [电脑名]                 和手机配对并把配对记录存进本机设备服务（#1973）：设备服务里已有这台的记录且能用 → 打「pair 已配对」；
//     没有 → 向手机发起配对（手机弹「要信任此电脑吗」，等玩家点，最多 PAIR_WAIT_SECONDS 秒）→ 用新记录试开一次会话 → SavePairRecord → 打「pair 已配对（新）」。
//     Windows 上只有 iTunes / Apple Devices 会发起配对；它们没开时手机点了「信任」也没有记录，签名工具报「device does not have pairing file」
//   S2A_DEVPUSH_DOCUMENTS=1：进不了整个容器（不是开发签名）时退到只进 Documents（要 App 开了文件共享），自签导出「推到手机」用
//   s2a-devpush <udid> <包名> launch [变量=值…]     起 App（先结束在跑的同包进程），带环境变量；打印 pid。Windows 测试台起局 / 只解包用（Mac 用 devicectl）：
//     经 lockdown 的 CoreDeviceProxy 建用户态隧道（不要管理员、不装驱动）→ RSD → CoreDevice app_service（同 Xcode / devicectl 的起 App 服务；iOS 17+，要开发者模式与已挂开发者镜像）
// 退出码：0 成功；1 连不上 / 读写失败（错误打到标准错误）
// S2A_DEVPUSH_PROGRESS=1：put / put-tar（及本地 tar 对照）约每秒输出 S2A_DEVPUSH_PROGRESS <已刷出有效载荷字节>，不含 tar 头与补齐。
// 和手机读写文件的操作连续 STALL_SECONDS 秒没有任何进展（一块都没写进去）就报错退 1：连接中途断了（拔线、Wi-Fi 断开、推送中途 App 被重装），
//   AFC 会一直阻塞不返回，原先整个装机就停在那里没有任何输出（真机实测进度停在 86%、20 分钟不动）。S2A_DEVPUSH_STALL_SECONDS 可改（单测用）
use idevice::{IdeviceService, afc::opcode::AfcFopenMode, core_device::CoreDeviceServiceClient, core_device_proxy::CoreDeviceProxy, house_arrest::HouseArrestClient, rsd::RsdHandshake, usbmuxd::{UsbmuxdAddr, UsbmuxdConnection}};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncSeek, AsyncSeekExt, AsyncWrite, AsyncWriteExt};
use std::time::{Duration, Instant};
use std::sync::{Arc, atomic::{AtomicU64, Ordering}};

/// 最近一次有进展的时刻（相对进程起点的毫秒）：每写进一块数据就更新；看门狗线程据此判「卡住」
static ALIVE: std::sync::LazyLock<Arc<AtomicU64>> = std::sync::LazyLock::new(|| Arc::new(AtomicU64::new(0)));
static START: std::sync::LazyLock<Instant> = std::sync::LazyLock::new(Instant::now);
const STALL_SECONDS: u64 = 90;   // 同手机游戏库判「传输中断」的 90 秒（S2ArmShellHostModel.transferStall）：电脑经 devicectl 写 ≤1 GB 一批落盘实测约 33 秒，留余量

fn now_ms() -> u64 { START.elapsed().as_millis() as u64 }

/// 卡住了吗：最近一次进展到现在超过 limit
fn stalled(alive_ms: u64, now_ms: u64, limit: Duration) -> bool { now_ms.saturating_sub(alive_ms) > limit.as_millis() as u64 }

/// 看门狗线程：AFC 在 idevice 里用 block_in_place 同步阻塞，异步超时打断不了，只能另起线程判、到点结束进程
fn arm_watchdog() {
    let limit = Duration::from_secs(std::env::var("S2A_DEVPUSH_STALL_SECONDS").ok().and_then(|v| v.parse().ok()).filter(|v: &u64| *v > 0).unwrap_or(STALL_SECONDS));
    ALIVE.store(now_ms(), Ordering::Relaxed);
    std::thread::spawn(move || loop {
        std::thread::sleep(Duration::from_millis(500));
        if stalled(ALIVE.load(Ordering::Relaxed), now_ms(), limit) {
            eprintln!("{} 秒没有任何进展：和手机的连接可能断了（拔线、Wi-Fi 断开或推送中途 App 被重装），这次中止；重新装机会接着传", limit.as_secs());
            std::process::exit(1);
        }
    });
}

// 仅显式请求时输出机器行；有效载荷不含 tar 头 / 补齐，只有 flush 成功才上报。
struct Progress<F> {
    enabled: bool,
    last: Instant,
    interval: Duration,
    emit: F,
    alive: Arc<AtomicU64>,   // 每写进一块就记一下（不管上不上报进度）：看门狗按它判卡住
}

impl<F: FnMut(u64)> Progress<F> {
    async fn report<W: AsyncWrite + Unpin>(&mut self, w: &mut W, payload: u64) -> Result<(), String> {
        self.alive.store(now_ms(), Ordering::Relaxed);
        if self.enabled && self.last.elapsed() >= self.interval {
            w.flush().await.map_err(|e| format!("写入刷新失败：{e}"))?;
            (self.emit)(payload);
            self.last = Instant::now();
        }
        Ok(())
    }
}

fn progress() -> Progress<impl FnMut(u64)> {
    Progress {
        enabled: std::env::var("S2A_DEVPUSH_PROGRESS").as_deref() == Ok("1"),
        last: Instant::now(), interval: Duration::from_secs(1),
        emit: |n| println!("S2A_DEVPUSH_PROGRESS {n}"),
        alive: ALIVE.clone(),
    }
}

#[cfg(test)]
mod progress_tests {
    use super::*;
    use std::{pin::Pin, task::{Context, Poll}};

    fn recorder<'a>(seen: &'a mut Vec<u64>) -> Progress<impl FnMut(u64) + 'a> {
        Progress { enabled: true, last: Instant::now(), interval: Duration::ZERO, emit: |n| seen.push(n), alive: Arc::new(AtomicU64::new(0)) }
    }

    #[test]
    fn stall_is_strictly_longer_than_the_limit() {   // 期望手写：90 秒上限，最近进展在 1000 ms
        let limit = Duration::from_secs(90);
        assert!(!stalled(1_000, 91_000, limit));   // 正好 90 秒：还不算
        assert!(stalled(1_000, 91_001, limit));
        assert!(!stalled(5_000, 1_000, limit));    // 进展时刻比「现在」还新（并发写入）：不算
    }

    #[tokio::test]
    async fn every_written_chunk_marks_progress_even_when_not_reporting() {
        // 不开字节进度上报（S2A_DEVPUSH_PROGRESS 没设）也要每写进一块就更新进展时刻，否则看门狗会把正常的长传输判成卡住
        let alive = Arc::new(AtomicU64::new(0));
        let mut p = Progress { enabled: false, last: Instant::now(), interval: Duration::ZERO, emit: |_| {}, alive: alive.clone() };
        std::thread::sleep(Duration::from_millis(20));
        let input = vec![7u8; (1 << 20) + 1]; let mut output = Vec::new();
        write_file(&mut input.as_slice(), &mut output, &mut p).await.unwrap();
        assert!(alive.load(Ordering::Relaxed) >= 20, "写入后进展时刻没更新：{}", alive.load(Ordering::Relaxed));
        assert_eq!(output, input);
    }

    #[tokio::test]
    async fn file_reports_chunks_before_eof_and_preserves_bytes() {
        let input = vec![42u8; (2 << 20) + 3]; let mut output = Vec::new(); let mut seen = Vec::new();
        let n = write_file(&mut input.as_slice(), &mut output, &mut recorder(&mut seen)).await.unwrap();
        assert_eq!(n, 2_097_155);
        assert_eq!(seen, [1_048_576, 2_097_152, 2_097_155]);
        assert_eq!(output, input);
    }

    struct FlushFails;
    impl AsyncWrite for FlushFails {
        fn poll_write(self: Pin<&mut Self>, _: &mut Context<'_>, b: &[u8]) -> Poll<std::io::Result<usize>> { Poll::Ready(Ok(b.len())) }
        fn poll_flush(self: Pin<&mut Self>, _: &mut Context<'_>) -> Poll<std::io::Result<()>> { Poll::Ready(Err(std::io::Error::other("flush failed"))) }
        fn poll_shutdown(self: Pin<&mut Self>, _: &mut Context<'_>) -> Poll<std::io::Result<()>> { Poll::Ready(Ok(())) }
    }

    #[tokio::test]
    async fn failed_flush_does_not_report_buffered_bytes() {
        let mut seen = Vec::new();
        assert!(write_file(&mut &b"abc"[..], &mut FlushFails, &mut recorder(&mut seen)).await.is_err());
        assert!(seen.is_empty());
    }

    #[tokio::test]
    async fn reporting_is_throttled_and_opt_in() {
        let mut seen = Vec::new(); let mut output = Vec::new();
        {
            let mut p = recorder(&mut seen); p.interval = Duration::from_secs(3600);
            p.report(&mut output, 10).await.unwrap();
            p.interval = Duration::ZERO; p.enabled = false;
            p.report(&mut output, 20).await.unwrap();
            p.enabled = true; p.report(&mut output, 30).await.unwrap();
        }
        assert_eq!(seen, [30]);
    }
}

async fn write_file<R: AsyncRead + Unpin, W: AsyncWrite + Unpin, F: FnMut(u64)>(src: &mut R, dst: &mut W, progress: &mut Progress<F>) -> Result<u64, String> {
    let mut w = tokio::io::BufWriter::with_capacity(4 << 20, dst);
    let mut buf = vec![0u8; 1 << 20]; let mut total = 0;
    loop {
        let n = src.read(&mut buf).await.map_err(|e| format!("读文件失败：{e}"))?;
        if n == 0 { break; }
        w.write_all(&buf[..n]).await.map_err(|e| format!("写文件失败：{e}"))?;
        total += n as u64;
        progress.report(&mut w, total).await?;
    }
    w.flush().await.map_err(|e| format!("写文件失败：{e}"))?;
    Ok(total)
}

const SNDBUF: u32 = 8 << 20;   // 连设备服务的套接字发送缓冲；S2A_DEVPUSH_SNDBUF 可改，0 = 用 idevice 缺省的套接字

/// 读写容器（house_arrest + AFC）用的连接：idevice 连设备服务用缺省 TcpStream，一个 1 MB 的 AFC 包按 64 KB 分片非阻塞 send，
///   Windows 缺省发送缓冲 64 KB，每片都要等 AppleMobileDeviceProcess 读走才能发下一片。这里放大发送缓冲、关 Nagle，再交 usbmuxd Connect。
///   只在设备服务走 TCP（Windows）时生效；Unix 套接字（Mac / Linux）照旧用 idevice 自己的连接。
///   读数（12-03，Windows + iPad M2，USB 3 10 Gb/s，iPad 剩余约 13.3 GiB，put 2 GiB 随机文件，main / 本改动 / S2A_DEVPUSH_SNDBUF=0 负对照交替各 3 局，MiB/s）：
///   期望 90–97（main 51–54）→ main 44.2 / 44.8 / 44.6，本改动 80.2 / 81.5 / 80.3，负对照 43.6 / 44.5 / 44.2。
///   仍是一问一答：每个 1 MB 包等回包约占用时 87%（12-02 插桩，2 GiB 29.6 s 中 25.6 s），再快要靠多包在途。同机 USB 2.0 高速链路：main 26.5 → 本改动 29.6（中位）
#[derive(Debug, Clone)]
struct MuxProvider { inner: idevice::provider::UsbmuxdProvider, sndbuf: u32 }

impl idevice::provider::IdeviceProvider for MuxProvider {
    fn connect(&self, port: u16) -> std::pin::Pin<Box<dyn Future<Output = Result<idevice::Idevice, idevice::IdeviceError>> + Send>> {
        let (inner, sndbuf) = (self.inner.clone(), self.sndbuf);
        Box::pin(async move {
            #[allow(unreachable_patterns)]
            let addr = match inner.addr { UsbmuxdAddr::TcpSocket(a) if sndbuf > 0 => a, _ => return inner.connect(port).await };
            let s = mux_socket(addr, sndbuf).await?;
            UsbmuxdConnection::new(Box::new(s), inner.tag).connect_to_device(inner.device_id, port, inner.label.clone()).await
        })
    }
    fn label(&self) -> &str { &self.inner.label }
    fn get_pairing_file(&self) -> std::pin::Pin<Box<dyn Future<Output = Result<idevice::pairing_file::PairingFile, idevice::IdeviceError>> + Send>> { self.inner.get_pairing_file() }
}

/// 连设备服务（TCP）的套接字：先放大发送缓冲再连，连上后关 Nagle
async fn mux_socket(addr: std::net::SocketAddr, sndbuf: u32) -> std::io::Result<tokio::net::TcpStream> {
    let s = if addr.is_ipv4() { tokio::net::TcpSocket::new_v4()? } else { tokio::net::TcpSocket::new_v6()? };
    s.set_send_buffer_size(sndbuf)?;
    let s = s.connect(addr).await?;
    s.set_nodelay(true)?;
    Ok(s)
}

// 只在 Windows 跑：只有 Windows 的设备服务走 TCP；macOS 单个套接字缓冲上限不到 8 MB（kern.ipc.maxsockbuf），设 8 MB 直接报错
#[cfg(all(test, windows))]
mod mux_socket_tests {
    use super::*;
    fn sndbuf_of(s: tokio::net::TcpStream) -> u32 { tokio::net::TcpSocket::from_std_stream(s.into_std().unwrap()).send_buffer_size().unwrap() }

    #[tokio::test]
    async fn house_arrest_socket_has_big_send_buffer_and_no_nagle() {   // 期望手写：SNDBUF = 8 MB；Windows 缺省 64 KB
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap(); let addr = l.local_addr().unwrap();
        let plain = sndbuf_of(tokio::net::TcpStream::connect(addr).await.unwrap());   // idevice UsbmuxdAddr::to_socket 的连法，main 上 house_arrest 用的就是它
        assert!(plain < SNDBUF, "缺省套接字发送缓冲 {plain} 已不小于 {SNDBUF}，这条判据失效");
        let s = mux_socket(addr, SNDBUF).await.unwrap();
        assert!(s.nodelay().unwrap(), "连设备服务的套接字没关 Nagle");
        let got = sndbuf_of(s);
        assert!(got >= SNDBUF, "连设备服务的套接字发送缓冲 {got} < {SNDBUF}（缺省 {plain}）");
    }
}

// pax tar（11-06 Windows 端到端线：push_win 原先每批先在出包机盘上打 1 GB 临时 tar 再整文件写进手机，和同机出包抢盘，01007EF00011E000推包最慢 4.6 MB/s）：
//   手机端 runtime/src/pack_apply.c 只认普通文件 + pax 扩展头（path / size），结尾两块全零。每个文件都发一条 pax 头带完整路径（不受 ustar 100 字节名限制），
//   再发 ustar 头 + 内容 + 补齐到 512。手机端解完即删 .incoming 里的这个文件，所以中途断了留下的是截短包，push_win 下次会用空包盖掉（同 tools/push_pack.sh）
fn hdr(name: &[u8], size: u64, typ: u8) -> [u8; 512] {
    let mut h = [0u8; 512];
    let n = name.len().min(100); h[..n].copy_from_slice(&name[..n]);
    h[100..108].copy_from_slice(b"0000644\0"); h[108..116].copy_from_slice(b"0000000\0"); h[116..124].copy_from_slice(b"0000000\0");
    let sz = if size < 0o77777777777 { size } else { 0 };   // 超 8 GB 由 pax size 记
    h[124..136].copy_from_slice(format!("{:011o}\0", sz).as_bytes());
    h[136..148].copy_from_slice(b"00000000000\0");
    h[156] = typ; h[257..263].copy_from_slice(b"ustar\0"); h[263..265].copy_from_slice(b"00");
    for b in &mut h[148..156] { *b = b' '; }
    let sum: u32 = h.iter().map(|&b| b as u32).sum();
    h[148..156].copy_from_slice(format!("{:06o}\0 ", sum).as_bytes());
    h
}

fn pax_record(key: &str, val: &[u8]) -> Vec<u8> {   // 「长度 键=值\n」，长度含自身位数
    let body = 1 + key.len() + 1 + val.len() + 1;
    let mut n = body + 1; while (n.to_string().len() + body) != n { n = n.to_string().len() + body; }
    let mut r = format!("{n} {key}=").into_bytes(); r.extend_from_slice(val); r.push(b'\n'); r
}

/// tar 字节流的布局（清单 + 各文件大小唯一确定）：一段段「头 / 补齐」（内存字节）或「某文件的内容」，带各段在流里的起点。
///   put-tar 按它把整条流切成几段、几条连接各写各的区间（同一份字节，谁写都一样）；tar-local 同一套，单测据此核多连接写出的字节与单连接逐字节相同
enum Part { Bytes(Vec<u8>), File(usize, u64) }
struct Layout { parts: Vec<(u64, Part)>, body: u64 }   // body：不含末尾 1024 字节全零归档尾（它最后由主连接写，见 put-tar）

fn layout(list: &[String], root: &str) -> Result<Layout, String> {
    // 各文件大小并行取（12-03 iPhone 实机：负载 70–90 的外接盘上一次元数据操作约 2 ms，1.1 万个文件逐个 stat + open 串起来约 40 秒，
    //   比写手机（11 秒）和读内容（17 秒）都多）
    let sizes = std::thread::scope(|sc| {
        let per = list.len().div_ceil(STAT_THREADS).max(1);
        let hs: Vec<_> = list.chunks(per).map(|ch| sc.spawn(move || ch.iter().map(|rel| {
            let path = std::path::Path::new(root).join(rel);
            std::fs::metadata(&path).map(|m| m.len()).map_err(|e| format!("读不了 {}：{e}", path.display()))
        }).collect::<Result<Vec<u64>, String>>())).collect();
        hs.into_iter().map(|h| h.join().unwrap()).collect::<Result<Vec<Vec<u64>>, String>>()
    })?.concat();
    let (mut parts, mut at, mut head) = (Vec::with_capacity(list.len() * 2), 0u64, Vec::new());
    for (i, (rel, &size)) in list.iter().zip(&sizes).enumerate() {
        let mut pax = pax_record("path", rel.as_bytes());
        if size >= 0o77777777777 { pax.extend(pax_record("size", size.to_string().as_bytes())); }
        head.extend_from_slice(&hdr(b"PaxHeader", pax.len() as u64, b'x')); head.extend_from_slice(&pax); head.resize(head.len() + (512 - pax.len() % 512) % 512, 0);
        head.extend_from_slice(&hdr(rel.as_bytes(), size, b'0'));
        let n = head.len() as u64; parts.push((at, Part::Bytes(std::mem::take(&mut head)))); at += n;
        if size > 0 { parts.push((at, Part::File(i, size))); at += size; }
        head = vec![0u8; ((512 - size % 512) % 512) as usize];   // 补齐并进下一个文件的头（最后一个文件的补齐单独成段）
    }
    if !head.is_empty() { let n = head.len() as u64; parts.push((at, Part::Bytes(head))); at += n; }
    Ok(Layout { parts, body: at })
}

/// 攒满 4 MB 再写（AFC 每次写是一问一答，小文件每个要写头 / 内容 / 补齐三次：11-06 Windows 原生 USB 15.4 万个平均 6 KB 的文件经 USB 约 1100 秒）；
///   每真写进去一块就把其中的有效载荷（文件内容，不含头与补齐）加进共享计数、记一次进展（看门狗据此判卡住）
struct Sink<'a, W> { w: W, buf: Vec<u8>, pending: u64, flushed: &'a AtomicU64 }

impl<W: AsyncWrite + Unpin> Sink<'_, W> {
    async fn put(&mut self, b: &[u8], payload: bool) -> Result<(), String> {
        self.buf.extend_from_slice(b); if payload { self.pending += b.len() as u64; }
        if self.buf.len() >= SINK { self.flush().await?; }
        Ok(())
    }
    async fn flush(&mut self) -> Result<(), String> {
        if !self.buf.is_empty() { self.w.write_all(&self.buf).await.map_err(|e| format!("写进手机失败：{e}"))?; self.buf.clear(); }
        self.w.flush().await.map_err(|e| format!("写入刷新失败：{e}"))?;
        self.flushed.fetch_add(std::mem::take(&mut self.pending), Ordering::Relaxed);
        ALIVE.store(now_ms(), Ordering::Relaxed);
        Ok(())
    }
}

const SINK: usize = 4 << 20;

/// 写流里 [lo, hi) 这一段（调用方已把 w 定位到 lo）→ 写的字节数
/// 整条 tar 写进 w（含末尾 1024 字节全零归档尾）→ 写的字节数
async fn write_stream<W: AsyncWrite + Unpin>(w: W, lay: &Layout, list: &[String], root: &str, flushed: &AtomicU64) -> Result<u64, String> {
    let mut s = Sink { w, buf: Vec::with_capacity(SINK + (1 << 20)), pending: 0, flushed };
    // 小文件预读：同时打开、读入后面至多 AHEAD_FILES 个（合计至多 AHEAD_BYTES）小文件，写的一侧照原顺序取——
    //   每个文件的打开等元数据延迟彼此重叠，不再按文件个数串行叠加
    let small = |j: usize| matches!(lay.parts[j].1, Part::File(_, n) if n <= SMALL);
    let (mut ahead, mut next, mut inflight) = (std::collections::VecDeque::new(), 0usize, 0u64);
    let mut buf = vec![0u8; 1 << 20];
    for j in 0..lay.parts.len() {
        while next < lay.parts.len() && ahead.len() < AHEAD_FILES && inflight < AHEAD_BYTES {
            if small(next) {
                let Part::File(i, n) = lay.parts[next].1 else { unreachable!() };
                let (rel, path) = (list[i].clone(), std::path::Path::new(root).join(&list[i]));
                let permit = OPENS.clone().acquire_owned().await.map_err(|e| e.to_string())?;
                ahead.push_back(tokio::task::spawn_blocking(move || -> Result<Vec<u8>, String> {
                    let _permit = permit;
                    use std::io::Read;
                    let mut v = vec![0u8; n as usize];
                    std::fs::File::open(&path).and_then(|mut f| f.read_exact(&mut v)).map_err(|e| format!("读 {rel} 失败（清单之后文件变短了？）：{e}"))?;
                    Ok(v)
                }));
                inflight += n;
            }
            next += 1;
        }
        match &lay.parts[j].1 {
            Part::Bytes(b) => s.put(b, false).await?,
            Part::File(..) if small(j) => {
                let v = ahead.pop_front().unwrap().await.map_err(|e| e.to_string())??;
                inflight -= v.len() as u64;
                s.put(&v, true).await?;
            }
            Part::File(i, n) => {   // 大文件：边读边写
                let rel = &list[*i]; let path = std::path::Path::new(root).join(rel);
                let mut f = tokio::fs::File::open(&path).await.map_err(|e| format!("读不了 {}：{e}", path.display()))?;
                let mut left = *n;
                while left > 0 {
                    let k = left.min(buf.len() as u64) as usize;
                    f.read_exact(&mut buf[..k]).await.map_err(|e| format!("读 {rel} 失败（清单之后文件变短了？）：{e}"))?;
                    s.put(&buf[..k], true).await?; left -= k as u64;
                }
            }
        }
    }
    s.put(&[0u8; 1024], false).await?;
    s.flush().await?;
    Ok(lay.body + 1024)
}

/// 预读同时打开的文件数（全进程、各段连接共用）：macOS 缺省每进程只能开 256 个文件（ulimit -n），12-03 每段 128 个、2 段同开撞了 os error 24
static OPENS: std::sync::LazyLock<Arc<tokio::sync::Semaphore>> = std::sync::LazyLock::new(|| Arc::new(tokio::sync::Semaphore::new(64)));
const STAT_THREADS: usize = 16;
const SMALL: u64 = 4 << 20;            // 不超过它的文件整个预读进内存
const AHEAD_FILES: usize = 128;
const AHEAD_BYTES: u64 = 64 << 20;

/// S2A_DEVPUSH_PROGRESS=1：每秒打一行「S2A_DEVPUSH_PROGRESS <已写进手机的有效载荷字节>」（只数已真写进去的块）；返回收尾函数（打最后一行）
fn progress_lines(flushed: Arc<AtomicU64>) -> impl FnOnce() {
    let on = std::env::var("S2A_DEVPUSH_PROGRESS").as_deref() == Ok("1");
    let stop = Arc::new(std::sync::atomic::AtomicBool::new(false));
    let t = on.then(|| { let (f, st) = (flushed.clone(), stop.clone()); std::thread::spawn(move || {
        let mut last = 0;
        while !st.load(Ordering::Relaxed) { std::thread::sleep(Duration::from_secs(1)); let n = f.load(Ordering::Relaxed); if n != last { println!("S2A_DEVPUSH_PROGRESS {n}"); last = n; } }
    }) });
    move || { stop.store(true, Ordering::Relaxed); if let Some(t) = t { let _ = t.join(); println!("S2A_DEVPUSH_PROGRESS {}", flushed.load(Ordering::Relaxed)); } }
}

#[cfg(test)]
mod tar_tests {
    use super::*;

    fn fixture(tag: &str) -> (std::path::PathBuf, Vec<String>) {
        // 原创夹具：一个空文件、几个不满一块的、一个跨多段的大文件、中文名、超 100 字节的长路径
        let root = std::env::temp_dir().join(format!("s2a-tar-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root); std::fs::create_dir_all(root.join("d")).unwrap();
        let long = format!("d/{}.bin", "长".repeat(40));
        let files: Vec<(String, Vec<u8>)> = vec![
            ("空.bin".into(), vec![]), ("a.bin".into(), vec![1u8; 1003]), ("d/b.bin".into(), (0..70_000_000u32).map(|i| (i % 251) as u8).collect()),
            (long, vec![9u8; 512]), ("合成.bin".into(), vec![42u8; 5]),
        ];
        for (n, d) in &files { std::fs::write(root.join(n), d).unwrap(); }
        (root, files.into_iter().map(|(n, _)| n).collect())
    }

    #[tokio::test]
    async fn stream_is_a_plain_tar_and_counts_only_file_payload() {
        // 期望不跑被测实现算：系统 tar 认得出每个文件的路径与内容（pax path 头）；有效载荷只数文件内容；末尾 1024 字节全零。
        //   夹具里 400 个小文件走预读、一个 70 MB 的大文件边读边写，顺序得照清单
        let (root, mut list) = fixture("same");
        std::fs::create_dir_all(root.join("s")).unwrap();
        for i in 0..400 { let n = format!("s/{i:03}.bin"); std::fs::write(root.join(&n), vec![(i % 251) as u8; i * 37]).unwrap(); list.insert(1, n); }
        let lay = layout(&list, root.to_str().unwrap()).unwrap(); let flushed = AtomicU64::new(0);
        let mut out = Vec::new();
        let n = write_stream(&mut out, &lay, &list, root.to_str().unwrap(), &flushed).await.unwrap();
        assert_eq!(n, out.len() as u64);
        assert_eq!(flushed.load(Ordering::Relaxed), 1003 + 70_000_000 + 512 + 5 + (0..400u64).map(|i| i * 37).sum::<u64>());
        assert!(out.len() % 512 == 0 && out[out.len() - 1024..].iter().all(|b| *b == 0));
        std::fs::write(root.join("out.tar"), &out).unwrap();
        let x = root.join("x"); std::fs::create_dir(&x).unwrap();
        assert!(std::process::Command::new("tar").arg("-xf").arg(root.join("out.tar")).arg("-C").arg(&x).status().unwrap().success());
        for rel in &list { assert_eq!(std::fs::read(x.join(rel)).unwrap(), std::fs::read(root.join(rel)).unwrap(), "{rel} 解出来不对"); }
        std::fs::remove_dir_all(root).unwrap();
    }
}

async fn tar_ok<R: AsyncRead + AsyncSeek + Unpin>(r: &mut R) -> Result<bool, String> {
    let size = r.seek(std::io::SeekFrom::End(0)).await.map_err(|e| e.to_string())?;
    if size < 1024 || size % 512 != 0 { return Ok(false); }
    r.seek(std::io::SeekFrom::Start(size - 1024)).await.map_err(|e| e.to_string())?;
    let mut tail = [0u8; 1024]; r.read_exact(&mut tail).await.map_err(|e| e.to_string())?;
    Ok(tail.iter().all(|&b| b == 0))
}

const PAIR_WAIT_SECONDS: u64 = 180;

// 配对（#1973）：同 idevice tools/src/pair.rs 的做法——lockdown Pair（手机弹信任框，未回应时设备回 PairingDialogResponsePending、库内每秒重发）
//   → 用新记录开一次会话核对 → 记录里补 UDID → 交设备服务 SavePairRecord（之后签名工具、iTunes 都读这一份）
async fn pair(mux: &mut UsbmuxdConnection, provider: &idevice::provider::UsbmuxdProvider, udid: &str, name: Option<&str>) -> Result<(), String> {
    if let Ok(existing) = mux.get_pair_record(udid).await {
        let mut lc = idevice::lockdown::LockdownClient::connect(provider).await.map_err(|e| format!("连不上手机的 lockdown：{e}"))?;
        if lc.start_session(&existing).await.is_ok() { println!("pair 已配对"); return Ok(()); }
        eprintln!("设备服务里这台的配对记录用不了（手机上可能点过「还原位置与隐私」或换过电脑），重新配对");
    }
    let buid = mux.get_buid().await.map_err(|e| format!("读不到设备服务的系统编号：{e}"))?;
    let mut lc = idevice::lockdown::LockdownClient::connect(provider).await.map_err(|e| format!("连不上手机的 lockdown：{e}"))?;
    println!("pair 等手机上点「信任」");
    let host_id = uuid::Uuid::new_v4().to_string().to_uppercase();
    let mut record = lc.pair(host_id, buid, name).await.map_err(|e| match e {
        idevice::IdeviceError::UserDeniedPairing => "手机上点了「不信任」：拔下数据线再插上，在弹出的框里点「信任」".to_string(),
        idevice::IdeviceError::PasswordProtected => "手机锁着：先解锁手机（停在主屏幕），再装一次".to_string(),
        e => format!("配对没成：{e}"),
    })?;
    lc.start_session(&record).await.map_err(|e| format!("配对后试开会话失败：{e}"))?;
    record.udid = Some(udid.to_string());
    let bytes = record.serialize().map_err(|e| format!("配对记录写不出：{e}"))?;
    mux.save_pair_record(udid, bytes).await.map_err(|e| format!("设备服务没收下配对记录：{e}"))?;
    println!("pair 已配对（新）");
    Ok(())
}

fn read_list(p: &str) -> Result<Vec<String>, String> {
    Ok(std::fs::read_to_string(p).map_err(|e| format!("读不了清单 {p}：{e}"))?.lines().filter(|l| !l.is_empty()).map(String::from).collect())
}

async fn run(a: &[String]) -> Result<(), String> {
    let (udid, bundle, op) = (&a[1], &a[2], a[3].as_str());
    if op == "tar-ok-local" {
        let mut f = tokio::fs::File::open(&a[4]).await.map_err(|e| format!("读不了 {}：{e}", a[4]))?;
        println!("{}", if tar_ok(&mut f).await? { "ok" } else { "bad" }); return Ok(());
    }
    if op == "tar-local" {
        // 同 put-tar 的写法，写的是本地文件：单测 / 对照用
        let (list, root) = (read_list(&a[4])?, &a[5]);
        let lay = layout(&list, root)?;
        let f = tokio::fs::File::create(&a[6]).await.map_err(|e| format!("建不了 {}：{e}", a[6]))?;
        let flushed = Arc::new(AtomicU64::new(0)); let done = progress_lines(flushed.clone());
        write_stream(f, &lay, &list, root, &flushed).await?;
        done();
        println!("tar-local {} 字节 → {}", lay.body + 1024, a[6]); return Ok(());
    }
    // 找设备与连设备走同一个设备服务地址（USBMUXD_SOCKET_ADDRESS，缺省本机）：原先找设备固定连本机、连设备才看环境变量，
    //   设了地址时两边设备编号对不上（11-06 Windows 端到端线：手机插在别的机器上、经它的设备服务推包）
    // 和手机读写文件的操作：从连设备服务起，连不上 / 写不进去超过上限就报错退出（装 ipa、起 App 另有自己的等待，不在内）
    if !matches!(op, "launch" | "install" | "uninstall" | "pair") { arm_watchdog(); }
    let addr = UsbmuxdAddr::from_env_var().map_err(|e| e.to_string())?;
    let sock = addr.to_socket().await.map_err(|e| format!("连不上 Apple 设备服务：{e}"))?;
    let mut mux = UsbmuxdConnection::new(sock, 0);
    if op == "devices" {   // 连着的设备（USB 优先、同一台去重）：每行一个 UDID。自签导出「推到手机」只要手机信任了这台电脑，不要开发者模式 / Xcode 账号
        let mut seen: Vec<String> = Vec::new();
        let mut list = mux.get_devices().await.map_err(|e| format!("列设备失败：{e}"))?;
        list.sort_by_key(|d| !matches!(d.connection_type, idevice::usbmuxd::Connection::Usb));
        for d in list { if !seen.contains(&d.udid) { println!("{}", d.udid); seen.push(d.udid); } }
        return Ok(());
    }
    // 同一台手机 usbmuxd 常同时列 USB 与 Wi-Fi 两条（同一 UDID）：idevice 的 get_device 取第一条，排到 Wi-Fi 那条就走无线，
    //   推送从百来 MB/s 掉到个位数（11-17 Duo 实测：同时刻同一文件 devicectl 205 MiB/s、本工具 8.2 MiB/s）。同 devices 一样 USB 优先
    let mut found = mux.get_devices().await.map_err(|e| format!("找不到设备 {udid}：{e}"))?;
    found.retain(|d| d.udid == *udid);
    found.sort_by_key(|d| !matches!(d.connection_type, idevice::usbmuxd::Connection::Usb));
    let dev = found.into_iter().next().ok_or_else(|| format!("找不到设备 {udid}：{}", idevice::IdeviceError::DeviceNotFound))?;
    let provider = dev.to_provider(addr.clone(), "s2a-devpush");
    if op == "pair" {
        return tokio::time::timeout(Duration::from_secs(PAIR_WAIT_SECONDS), pair(&mut mux, &provider, &dev.udid, a.get(4).map(String::as_str))).await
            .map_err(|_| format!("等了 {PAIR_WAIT_SECONDS} 秒，手机上还没点「信任」：解锁手机、在弹出的「要信任此电脑吗」里点「信任」并输入锁屏密码，再装一次"))?;
    }
    if op == "launch" {
        // CoreDevice app_service：idevice（钉的提交）自带的 launch_application 请求缺新系统要的字段（iOS 27 实测依次报缺 standardIOIdentifiers、
        //   platformSpecificOptions 不能是空数据），这里按 Xcode 同款请求自己拼
        let mut env = plist::Dictionary::new();
        for kv in &a[4.min(a.len())..] { if let Some((k, v)) = kv.split_once('=') { env.insert(k.to_string(), plist::Value::String(v.to_string())); } }
        let proxy = CoreDeviceProxy::connect(&provider).await.map_err(|e| format!("CoreDeviceProxy 连不上（要 iOS 17+、开发者模式）：{e}"))?;
        let rsd_port = proxy.tunnel_info().server_rsd_port;
        let mut adapter = proxy.create_software_tunnel().map_err(|e| format!("建不了用户态隧道：{e}"))?.to_async_handle();
        let stream = adapter.connect(rsd_port).await.map_err(|e| format!("连不上 RSD：{e}"))?;
        let hs = RsdHandshake::new(stream).await.map_err(|e| format!("RSD 握手失败：{e}"))?;
        let port = hs.services.get("com.apple.coredevice.appservice").ok_or("RSD 里没有 app_service（开发者镜像没挂？）")?.port;
        let st = adapter.connect(port).await.map_err(|e| format!("连不上 app_service：{e}"))?;
        let mut cd = CoreDeviceServiceClient::new(st).await.map_err(|e| format!("app_service 握手失败：{e}"))?;
        let mut spec = plist::Dictionary::new(); let mut bi = plist::Dictionary::new(); bi.insert("_0".into(), bundle.clone().into()); spec.insert("bundleIdentifier".into(), bi.into());
        let mut user = plist::Dictionary::new(); user.insert("active".into(), true.into());
        let mut opt = plist::Dictionary::new();
        opt.insert("arguments".into(), plist::Value::Array(vec![])); opt.insert("environmentVariables".into(), env.into());
        opt.insert("standardIOUsesPseudoterminals".into(), true.into()); opt.insert("startStopped".into(), false.into()); opt.insert("terminateExisting".into(), true.into());
        opt.insert("user".into(), user.into()); let mut pso = Vec::new(); plist::to_writer_xml(&mut pso, &plist::Dictionary::new()).map_err(|e| e.to_string())?; opt.insert("platformSpecificOptions".into(), plist::Value::Data(pso));
        let mut req = plist::Dictionary::new(); req.insert("applicationSpecifier".into(), spec.into()); req.insert("options".into(), opt.into()); req.insert("standardIOIdentifiers".into(), plist::Dictionary::new().into());
        let r = cd.invoke_with_plist("com.apple.coredevice.feature.launchapplication", req).await.map_err(|e| format!("起 {bundle} 失败：{e}"))?;
        let pid = r.as_dictionary().and_then(|d| d.get("processToken")).and_then(|t| t.as_dictionary()).and_then(|t| t.get("processIdentifier")).and_then(|p| p.as_signed_integer());
        println!("launch {bundle} pid {}", pid.map(|p| p.to_string()).unwrap_or_else(|| "?".into()));
        return Ok(());
    }
    if op == "apps" {   // 手机上装的用户 App：每行「包名<TAB>可执行文件名<TAB>团队号<TAB>版本<TAB>类别<TAB>有壳号<TAB>主屏名」（团队号取签名权限 com.apple.developer.team-identifier，版本取 CFBundleShortVersionString，没有留空）。
        //   交签名身份前认手机上的 S2Arm 用：AltStore / SideStore / ESign 装的会改包名，不能只按启动器自己的包名找
        let mut ip = idevice::installation_proxy::InstallationProxyClient::connect(&provider).await.map_err(|e| format!("installation_proxy 连不上：{e}"))?;
        let apps = ip.get_apps(Some("User"), None).await.map_err(|e| format!("列不出手机上的 App：{e}"))?;
        let mut rows: Vec<String> = apps.iter().map(|(id, v)| {
            let d = v.as_dictionary();
            let exe = d.and_then(|d| d.get("CFBundleExecutable")).and_then(|x| x.as_string()).unwrap_or("");
            let team = d.and_then(|d| d.get("Entitlements")).and_then(|e| e.as_dictionary())
                .and_then(|e| e.get("com.apple.developer.team-identifier")).and_then(|t| t.as_string()).unwrap_or("");
            // 版本：推游戏前比别的工具 / 别的电脑装的 S2Arm 是不是旧版（install.push_game，#1842：旧 App 收新程序包、断音修复没到手）
            let ver = d.and_then(|d| d.get("CFBundleShortVersionString")).and_then(|x| x.as_string()).unwrap_or("");
            // 类别：Info.plist S2AKind（container 通用壳 / standalone 独立 App，pack/ship_ext.py 组装时写）；老包没有这个键留空，电脑按包名形状兜底（install.installed_s2arm_on）
            let kind = d.and_then(|d| d.get("S2AKind")).and_then(|x| x.as_string()).unwrap_or("");
            // 壳号在不在（S2AShellId，通用壳与独立 App 都有）+ 主屏名：老独立 App 没有 S2AKind，但带壳号、主屏名是游戏名而不是 S2Arm，推之前要说明
            let shell = if d.and_then(|d| d.get("S2AShellId")).is_some() { "1" } else { "" };
            let name: String = d.and_then(|d| d.get("CFBundleDisplayName").or_else(|| d.get("CFBundleName"))).and_then(|x| x.as_string()).unwrap_or("")
                .chars().map(|ch| if ch.is_control() { ' ' } else { ch }).collect();
            format!("{id}\t{exe}\t{team}\t{ver}\t{kind}\t{shell}\t{name}")
        }).collect();
        rows.sort();
        for r in rows { println!("{r}"); }
        return Ok(());
    }
    if op == "uninstall" {   // 卸 App（连容器一起删）：免费开发者账号一台手机最多 3 个 App，测试台腾位用
        let mut ip = idevice::installation_proxy::InstallationProxyClient::connect(&provider).await.map_err(|e| format!("installation_proxy 连不上：{e}"))?;
        ip.uninstall(bundle.clone(), None).await.map_err(|e| format!("卸 {bundle} 失败：{e}"))?;
        println!("uninstall {bundle} 完成");
        return Ok(());
    }
    if op == "install" {
        idevice::utils::installation::install_package(&provider, &a[4], None).await.map_err(|e| format!("装 {} 失败：{e}", a[4]))?;
        println!("install {} 完成", a[4]);
        return Ok(());
    }
    let afc_provider = MuxProvider { inner: provider.clone(), sndbuf: std::env::var("S2A_DEVPUSH_SNDBUF").ok().and_then(|v| v.parse().ok()).unwrap_or(SNDBUF) };
    let ha = HouseArrestClient::connect(&afc_provider).await.map_err(|e| format!("house_arrest 连不上：{e}"))?;
    let mut afc = match ha.vend_container(bundle.clone()).await {
        Ok(afc) => afc,
        // 不是开发签名的 App（自签玩家用发布证书签的）进不了整个容器，但打开了「文件共享」的 App 可以只进 Documents（VendDocuments）：
        //   路径照样是 Documents/…，只是 Documents 以外的读写会被拒。自签导出「推到手机」只写 Documents/放这里导入，够用
        Err(_) if std::env::var("S2A_DEVPUSH_DOCUMENTS").is_ok_and(|v| v == "1") => {
            HouseArrestClient::connect(&afc_provider).await.map_err(|e| format!("house_arrest 连不上：{e}"))?
                .vend_documents(bundle.clone()).await.map_err(|e| format!("进不了 {bundle} 的 Documents（App 没打开文件共享或没装）：{e}"))?
        }
        Err(e) => {
            // 进不了容器：App 没装、不是开发签名、锁屏 / 断开都只回同一类原文（11-11 手机删了 S2Arm 后实测只有「device socket io failed」）。
            //   再用 installation_proxy 按包名查一次：确实没装就打结构化标记 S2A_APP_MISSING（作业层 WinPhone.app_missing 认它），查得到装着或查不了都照原文报
            let missing = match idevice::installation_proxy::InstallationProxyClient::connect(&provider).await {
                Ok(mut ip) => match ip.get_apps(Some("Any"), Some(vec![bundle.clone()])).await { Ok(apps) => Some(!apps.contains_key(bundle.as_str())), Err(_) => None },
                Err(_) => None,
            };
            return Err(match missing {
                Some(true) => format!("S2A_APP_MISSING：手机上没装 {bundle}（installation_proxy 查过；进容器原文：{e}）"),
                Some(false) => format!("取不到 {bundle} 的容器（App 装着，可能锁屏 / 不是开发签名）：{e}"),
                None => format!("取不到 {bundle} 的容器（App 没装或不是开发签名）：{e}"),
            });
        }
    };
    match op {
        "put" => {
            let (local, remote) = (&a[4], a[5].trim_start_matches('/').to_string());
            let mut parts: Vec<&str> = remote.split('/').collect(); parts.pop();
            let mut cur = String::new();
            for p in parts { if p.is_empty() { continue; } cur = if cur.is_empty() { p.to_string() } else { format!("{cur}/{p}") }; let _ = afc.mk_dir(cur.clone()).await; }
            // 本地名「-」= 从标准输入读（12-09）：推送端边拼边喂（库内形态的镜像不在电脑上落整份，tools/push_pack.py Devpush.put_stream）；
            //   读到 EOF 就收，长度由调用方推完核机上实长
            let f = if local == "-" { None } else { Some(tokio::fs::File::open(local).await.map_err(|e| format!("读不了 {local}：{e}"))?) };   // 流式：镜像可达十几 GB，不整份读进内存
            let dst = afc.open(remote.clone(), AfcFopenMode::WrOnly).await.map_err(|e| format!("打不开 {remote}：{e}"))?;
            let mut dst = Box::pin(dst);
            let total = match f {
                Some(mut src) => write_file(&mut src, &mut dst, &mut progress()).await,
                None => write_file(&mut tokio::io::stdin(), &mut dst, &mut progress()).await,
            }.map_err(|e| format!("推 {remote} 失败：{e}"))?;
            println!("put {total} 字节 → {remote}");
        }
        "put-at" => {   // 单文件 IMG 断点续传（v0.3.0）：机上已有前 offset 字节是同一份（调用方按 head 核过头），本地从 offset 起接着写进机上同一位置；
            //   不截短（r+ 打开），调用方只在机上长度 ≤ 本地长度时用，写完由调用方再核总长
            let (local, remote) = (&a[4], a[5].trim_start_matches('/').to_string());
            let off: u64 = a.get(6).and_then(|v| v.parse().ok()).ok_or("put-at 缺偏移")?;
            //   本地名「-」= 从标准输入读：推送端只喂 off 之后的字节（边拼边推的库内形态镜像续传）
            let src = if local == "-" { None } else {
                let mut src = tokio::fs::File::open(local).await.map_err(|e| format!("读不了 {local}：{e}"))?;
                src.seek(std::io::SeekFrom::Start(off)).await.map_err(|e| format!("读 {local} 定位失败：{e}"))?;
                Some(src)
            };
            let f = afc.open(remote.clone(), AfcFopenMode::Rw).await.map_err(|e| format!("打不开 {remote}：{e}"))?;
            let mut f = Box::pin(f);
            f.seek(std::io::SeekFrom::Start(off)).await.map_err(|e| format!("{remote} 定位失败：{e}"))?;
            let total = match src {
                Some(mut src) => write_file(&mut src, &mut f, &mut progress()).await,
                None => write_file(&mut tokio::io::stdin(), &mut f, &mut progress()).await,
            }.map_err(|e| format!("续推 {remote} 失败：{e}"))?;
            println!("put-at {off}+{total} 字节 → {remote}");
        }
        "head" => {   // 机上文件的长度与开头至多 n 字节写到本地（续传前核是不是同一份 IMG）：不在 → 打「head -1」、退 0
            let (remote, n, local) = (a[4].trim_start_matches('/').to_string(), a.get(5).and_then(|v| v.parse::<u64>().ok()).ok_or("head 缺字节数")?, &a[6]);
            let size = match afc.get_file_info(remote.clone()).await { Ok(i) => i.size as u64, Err(_) => { println!("head -1"); return Ok(()); } };
            let mut f = afc.open(remote.clone(), AfcFopenMode::RdOnly).await.map_err(|e| format!("打不开 {remote}：{e}"))?;
            let mut buf = vec![0u8; n.min(size) as usize]; let mut got = 0;
            while got < buf.len() { let k = f.read(&mut buf[got..]).await.map_err(|e| format!("读 {remote} 失败：{e}"))?; if k == 0 { break; } got += k; }
            tokio::fs::write(local, &buf[..got]).await.map_err(|e| e.to_string())?;
            println!("head {size}");
        }
        "put-tar" => {
            let (list, root, remote) = (read_list(&a[4])?, &a[5], a[6].trim_start_matches('/').to_string());
            let mut parts: Vec<&str> = remote.split('/').collect(); parts.pop();
            let mut cur = String::new();
            for p in parts { if p.is_empty() { continue; } cur = if cur.is_empty() { p.to_string() } else { format!("{cur}/{p}") }; let _ = afc.mk_dir(cur.clone()).await; }
            // 12-03 iPhone 实机拆账：裸 AFC 单连接 111 MB/s、手机等回包 < 1 ms；改前推 1.1 万个小文件只有 20 MiB/s，慢在本机逐个文件串行 stat + open
            //   （负载高的外接盘上每次约 2 ms），改成并行取大小 + 小文件预读（layout / write_stream）。
            //   先写到 <名>.part（手机只解 .tar），整条写完（含归档尾）再改名就位：手机上看到的 .tar 一定是写完整的，中途断了留下的 .part 由推送端下次清掉
            let part = format!("{remote}.part");
            let lay = layout(&list, root)?;
            let f = afc.open(part.clone(), AfcFopenMode::WrOnly).await.map_err(|e| format!("打不开 {part}：{e}"))?;
            let flushed = Arc::new(AtomicU64::new(0)); let done = progress_lines(flushed.clone());
            let r = write_stream(Box::pin(f), &lay, &list, root, &flushed).await;
            done();
            r.map_err(|e| format!("推 {remote} 失败：{e}"))?;
            afc.rename(part.clone(), remote.clone()).await.map_err(|e| format!("改名 {part} → {remote} 失败：{e}"))?;
            println!("put-tar {} 个文件 {} 字节 → {remote}", list.len(), lay.body + 1024);
        }
        "tar-ok" => {
            let remote = a[4].trim_start_matches('/').to_string();
            let mut f = afc.open(remote.clone(), AfcFopenMode::RdOnly).await.map_err(|e| format!("打不开 {remote}：{e}"))?;
            println!("{}", if tar_ok(&mut f).await? { "ok" } else { "bad" });
        }
        "get" => {
            let (remote, local) = (a[4].trim_start_matches('/').to_string(), &a[5]);
            let mut f = afc.open(remote.clone(), AfcFopenMode::RdOnly).await.map_err(|e| format!("打不开 {remote}：{e}"))?;
            let data = f.read_entire().await.map_err(|e| format!("读 {remote} 失败：{e}"))?;
            tokio::fs::write(local, &data).await.map_err(|e| e.to_string())?;
            println!("get {} 字节 ← {remote}", data.len());
        }
        "get-tree" => {   // 整目录拉回本机（存档备份）：目录不在 = 0 个文件、退 0。
            //   12-06 空目录也在本机建出来（存档槽 0 / 1 这类空目录要原样导回）：调用方不用再逐个目录起一次本工具去列（实机存档 388 个目录时逐个列 108 分钟）
            let (root, local) = (a[4].trim_start_matches('/').to_string(), a[5].clone());
            let (mut stack, mut n, mut nd) = (vec![root.clone()], 0u64, 0u64);
            while let Some(dir) = stack.pop() {
                let names = match afc.list_dir(dir.clone()).await {
                    Ok(v) => v,
                    Err(_) if dir == root && afc.get_file_info(root.clone()).await.is_err() => break,
                    Err(e) => return Err(format!("列 {dir} 失败：{e}")),
                };
                let here = if dir == root { std::path::PathBuf::from(&local) } else { std::path::Path::new(&local).join(&dir[root.len() + 1..]) };
                tokio::fs::create_dir_all(&here).await.map_err(|e| e.to_string())?; nd += 1;
                for name in names.into_iter().filter(|x| x != "." && x != "..") {
                    let path = format!("{dir}/{name}");
                    if afc.get_file_info(path.clone()).await.map_err(|e| format!("读 {path} 失败：{e}"))?.st_ifmt == "S_IFDIR" { stack.push(path); continue; }
                    let dest = std::path::Path::new(&local).join(&path[root.len() + 1..]);
                    tokio::fs::create_dir_all(dest.parent().unwrap()).await.map_err(|e| e.to_string())?;
                    let mut f = afc.open(path.clone(), AfcFopenMode::RdOnly).await.map_err(|e| format!("打不开 {path}：{e}"))?;
                    let data = f.read_entire().await.map_err(|e| format!("读 {path} 失败：{e}"))?;
                    drop(f);
                    tokio::fs::write(&dest, &data).await.map_err(|e| e.to_string())?;
                    n += 1; ALIVE.store(now_ms(), Ordering::Relaxed);   // 存档多：每拉完一个文件算一次进展
                }
            }
            println!("get-tree {n} 个文件 {nd} 个目录 ← {root}");
        }
        "du" => {   // 量占用（0.6.0 总控台「手机上每款占多少」）：du <目录> [<目录> …] 每个目录一行「du <字节> <文件数> <目录>」，目录不在 → 字节 -1；只读文件信息、不读内容
            for root in a[4..].iter().map(|r| r.trim_start_matches('/').to_string()) {
                if afc.get_file_info(root.clone()).await.is_err() { println!("du -1 0 {root}"); continue; }
                let (mut stack, mut bytes, mut files) = (vec![root.clone()], 0u64, 0u64);
                while let Some(dir) = stack.pop() {
                    let names = afc.list_dir(dir.clone()).await.map_err(|e| format!("列 {dir} 失败：{e}"))?;
                    for name in names.into_iter().filter(|x| x != "." && x != "..") {
                        let path = format!("{dir}/{name}");
                        let info = afc.get_file_info(path.clone()).await.map_err(|e| format!("读 {path} 失败：{e}"))?;
                        if info.st_ifmt == "S_IFDIR" { stack.push(path); } else { bytes += info.size as u64; files += 1; }
                    }
                    ALIVE.store(now_ms(), Ordering::Relaxed);   // 文件多：每列完一个目录算一次进展
                }
                println!("du {bytes} {files} {root}");
            }
        }
        "mkdir" => {   // 以 App 身份逐级建目录并核实末级可写（a48655：devicectl 代建的父目录在 iOS 26.x 上归 root，App / AFC 都写不进）。
            //   建不了某一级、或末级建不出探针子目录 → 打「S2A_DIR_UNWRITABLE <写不进的那一级>」、退 1（调用方据此把那一级改名挪开再建）
            //   12-06 可一次给多个目录（存档导回几百个目录，原先每个起一次本工具）：按给的次序逐个建，遇第一个建不了的就停
            for remote in a[4..].iter().map(|r| r.trim_start_matches('/').trim_end_matches('/').to_string()) {
                let mut cur = String::new();
                for p in remote.split('/') {
                    if p.is_empty() { continue; }
                    let parent = cur.clone();
                    cur = if cur.is_empty() { p.to_string() } else { format!("{cur}/{p}") };
                    if afc.get_file_info(cur.clone()).await.is_ok() { continue; }
                    if let Err(e) = afc.mk_dir(cur.clone()).await { println!("S2A_DIR_UNWRITABLE {parent}"); return Err(format!("建不了 {cur}：{e}")); }
                }
                let probe = format!("{remote}/.s2a_wprobe");
                match afc.mk_dir(probe.clone()).await {
                    Ok(_) => { let _ = afc.remove(probe).await; }
                    Err(e) => { println!("S2A_DIR_UNWRITABLE {remote}"); return Err(format!("{remote} 写不进：{e}")); }
                }
                println!("mkdir {remote}");
            }
        }
        "rm" => {   // 删一个文件或整目录（多款容器删一款）：已不在算成功
            let remote = a[4].trim_start_matches('/').to_string();
            if afc.get_file_info(remote.clone()).await.is_ok() { afc.remove_all(remote.clone()).await.map_err(|e| format!("删 {remote} 失败：{e}"))?; }
            println!("rm {remote}");
        }
        "mv" => {   // 容器内改名（通用壳程序包，11-16：catalogue.json 先写临时名、写完改名就位，手机上看不到写了一半的清单）；目标在就覆盖
            let (from, to) = (a[4].trim_start_matches('/').to_string(), a.get(5).map(|s| s.trim_start_matches('/').to_string()).ok_or("mv 要 <源> <目标> 两个远端路径")?);
            afc.rename(from.clone(), to.clone()).await.map_err(|e| format!("改名 {from} → {to} 失败：{e}"))?;
            println!("mv {from} → {to}");
        }
        "free" => {   // 手机可写字节（推包前核空间）；调用约定与其它操作同，第 5 个参数占位
            let i = afc.get_device_info().await.map_err(|e| e.to_string())?; println!("{}", i.free_bytes);
        }
        "ls-tree" => {   // 整棵列（存档导回 / 核对一次拿全）：ls-tree <目录>…，每个目录一行「D<TAB>路径」（含根）、每个文件「F<TAB>字节<TAB>路径」，根不在「M<TAB>根」
            for root in a[4..].iter().map(|r| r.trim_start_matches('/').trim_end_matches('/').to_string()) {
                match afc.get_file_info(root.clone()).await {
                    Err(_) => { println!("M\t{root}"); continue; }
                    Ok(i) if i.st_ifmt != "S_IFDIR" => { println!("F\t{}\t{root}", i.size); continue; }
                    Ok(_) => {}
                }
                let mut stack = vec![root.clone()];
                while let Some(dir) = stack.pop() {
                    println!("D\t{dir}");
                    let names = afc.list_dir(dir.clone()).await.map_err(|e| format!("列 {dir} 失败：{e}"))?;
                    for name in names.into_iter().filter(|x| x != "." && x != "..") {
                        let path = format!("{dir}/{name}");
                        let info = afc.get_file_info(path.clone()).await.map_err(|e| format!("读 {path} 失败：{e}"))?;
                        if info.st_ifmt == "S_IFDIR" { stack.push(path); } else { println!("F\t{}\t{path}", info.size); }
                    }
                    ALIVE.store(now_ms(), Ordering::Relaxed);
                }
            }
        }
        "put-list" => {   // 一次推一批文件（存档导回，12-06：原先每个文件起一次本工具）：put-list <清单>，清单每行「本地<TAB>远端」；
            //   缺的父目录逐级建；单个推不进打「FAIL<TAB>远端<TAB>原因」接着推下一个，有失败退 1；最后一行「put-list 成 N 败 M」
            let list = tokio::fs::read_to_string(&a[4]).await.map_err(|e| format!("读不了清单 {}：{e}", a[4]))?;
            let (mut ok, mut bad) = (0u64, 0u64);
            let mut made: std::collections::HashSet<String> = std::collections::HashSet::new();
            for line in list.lines().filter(|l| !l.is_empty()) {
                let Some((local, remote)) = line.split_once('\t') else { return Err(format!("清单行不是「本地<TAB>远端」：{line}")); };
                let remote = remote.trim_start_matches('/').to_string();
                let mut parts: Vec<&str> = remote.split('/').collect(); parts.pop();
                let mut cur = String::new();
                for p in parts { if p.is_empty() { continue; } cur = if cur.is_empty() { p.to_string() } else { format!("{cur}/{p}") }; if made.insert(cur.clone()) { let _ = afc.mk_dir(cur.clone()).await; } }
                let r: Result<u64, String> = async {
                    let mut src = tokio::fs::File::open(local).await.map_err(|e| format!("读不了 {local}：{e}"))?;
                    let f = afc.open(remote.clone(), AfcFopenMode::WrOnly).await.map_err(|e| format!("打不开：{e}"))?;
                    let mut f = Box::pin(f);
                    write_file(&mut src, &mut f, &mut progress()).await.map_err(|e| e.to_string())
                }.await;
                match r { Ok(_) => ok += 1, Err(e) => { bad += 1; println!("FAIL\t{remote}\t{e}"); } }
                ALIVE.store(now_ms(), Ordering::Relaxed);
            }
            println!("put-list 成 {ok} 败 {bad}");
            if bad > 0 { return Err(format!("put-list 有 {bad} 个推不进")); }
        }
        "ls" => {
            // 列不出时带 AFC 结构化错误码「S2A_AFC_ERR <码>」（8 = 目录不存在），调用方按码判「App 在、目录还没建」与「锁屏 / 断连」，
            //   不再匹配英文原文（玩家实机原文「afc error: Object not found」带空格，按 ObjectNotFound 匹配不上，首次装机被挡，v0.2.8 热修）
            match afc.list_dir(a[4].trim_start_matches('/').to_string()).await {
                Ok(names) => for n in names { println!("{n}"); },
                Err(idevice::IdeviceError::Afc(code)) => return Err(format!("S2A_AFC_ERR {} {code}", code.sub_code())),
                Err(e) => return Err(e.to_string()),
            }
        }
        _ => return Err(format!("不认识的操作 {op}")),
    }
    Ok(())
}

#[tokio::main(flavor = "multi_thread", worker_threads = 2)]   // idevice AFC 内部用 block_in_place，单线程运行时会直接 panic
async fn main() {
    let a: Vec<String> = std::env::args().collect();
    // launch 可以不带环境变量（多款容器推完拉起到游戏库，tools/push_pack.py Devpush.launch({})）：原先一律要 ≥ 5 个参数，这种调用只打用法、退 2，
    //   Windows 上「分开的文件」资源包推完永远拉不起 App（11-11 Windows 实机实测）
    if a.len() < 5 && !(a.len() == 4 && (a[3] == "launch" || a[3] == "devices" || a[3] == "apps" || a[3] == "pair")) { eprintln!("用法：s2a-devpush <udid> <包名> put <本地> <远端> | put-at <本地> <远端> <偏移> | head <远端> <字节数> <本地> | get <远端> <本地> | ls <目录> | ls-tree <目录>… | get-tree <远端目录> <本地目录> | put-list <清单> | du <目录>… | mv <远端> <远端> | mkdir <远端目录>… ；s2a-devpush <udid> - apps | devices | launch | pair [电脑名]"); std::process::exit(2); }
    if let Err(e) = run(&a).await { eprintln!("{e}"); std::process::exit(1); }
}
