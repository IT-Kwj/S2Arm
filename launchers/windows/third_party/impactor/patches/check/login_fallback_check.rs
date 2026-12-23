// S2Arm：补丁里「默认 anisette v3 服务器服务不了这次登录就按顺序试下一个服务器」的控制流检查（tools/plumesign_build.py 编之前跑）。
// 两类换服务器：A 账号被默认服务器 SRP -23782 拒（试备用，仅当备用登成功才持久化进数据目录）；B 默认服务器本身连不上 /
// 5xx（AnisetteError::is_server_unreachable，临时故障，只换这一次、不记）。不预探备用（我方网络不代表玩家网络，试一次即
// 探测），每源短超时（在 omnisette make_reqwest 里设），全失败如实报错、日志列每源各自原因。核：
//   ① -23782 换备用重试成功  ② 成功后持久选择记进数据目录（V3_URL_FILE）  ③ 下次直接用备用只试一次  ④ 别的 SRP 错误不换
//   ⑤ 已在备用又被 -23782 不再重试（不死循环）
//   ⑥ 默认连不上 → 临时试备用成功、且不写 V3_URL_FILE（下次仍从默认开始）
//   ⑦ 默认连不上 + 备用也连不上 → 返回备用的错误、仍不写文件、数据目录保持默认
//   ⑧ 已持久在备用（V3_URL_FILE=备用）时默认分支不触发：连不上只试一次、不再换
//   ⑨ InvalidArgument（Apple 自己的错误页，omnisette 已对 Apple 重试）不算服务器挂、不换。
//   ⑩ 默认 -23782 拒、备用也登不上（如 sidestore 死源）→ 不持久化、下次仍从默认开始（修 sidestore 死源陷阱：一次 -23782
//      不再把账号永久钉死在一个无法完成登录的备用源上）。
use omnisette::*;
use plume_core::Error;
use plume_core::auth::account::login_with_anisette_fallback;
use std::sync::Mutex;

fn main() {
    tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap().block_on(run());
}

async fn run() {
    let base = std::env::temp_dir().join(format!("s2a-login-fallback-{}", std::process::id()));
    let unreachable = || Error::Anisette(AnisetteError::server_unreachable_for_test("502 Bad Gateway"));

    // ① 缺省被 -23782 拒 → 换备用重试成功；② 成功后持久选择记进数据目录；③ 下次直接用备用只试一次
    {
        let dir = base.with_extension("a");
        let _ = std::fs::remove_dir_all(&dir);
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let seen = Mutex::new(Vec::<String>::new());
        let attempt = |c: AnisetteConfiguration| {
            let url = c.effective_anisette_url_v3();
            seen.lock().unwrap().push(url.clone());
            async move {
                if url == DEFAULT_ANISETTE_URL_V3 {
                    Err(Error::AuthSrpWithMessage(-23782, "A Mac with macOS 10.13 or later is required".into()))
                } else {
                    Ok(url)
                }
            }
        };
        let r = login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &attempt).await;
        assert_eq!(r.unwrap(), FALLBACK_ANISETTE_URL_V3);
        assert_eq!(*seen.lock().unwrap(), vec![DEFAULT_ANISETTE_URL_V3.to_string(), FALLBACK_ANISETTE_URL_V3.to_string()]);
        assert_eq!(std::fs::read_to_string(dir.join(V3_URL_FILE)).unwrap().trim(), FALLBACK_ANISETTE_URL_V3);
        seen.lock().unwrap().clear();
        let r = login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &attempt).await;
        assert_eq!(r.unwrap(), FALLBACK_ANISETTE_URL_V3);
        assert_eq!(seen.lock().unwrap().len(), 1);
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ④ 别的 SRP 错误不重试、不换服务器
    {
        let dir = base.with_extension("b");
        let _ = std::fs::remove_dir_all(&dir);
        let c = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let n = Mutex::new(0);
        let other = |_c: AnisetteConfiguration| {
            *n.lock().unwrap() += 1;
            async { Err::<String, _>(Error::AuthSrpWithMessage(-22406, "wrong password".into())) }
        };
        assert!(login_with_anisette_fallback(c.clone(), || "a@b.c".into(), &other).await.is_err());
        assert_eq!((*n.lock().unwrap(), c.effective_anisette_url_v3()), (1, DEFAULT_ANISETTE_URL_V3.to_string()));
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ⑤ 已在备用服务器上又被 -23782：不再重试（只试一次，不死循环）
    {
        let dir = base.with_extension("c");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join(V3_URL_FILE), FALLBACK_ANISETTE_URL_V3).unwrap();
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let seen = Mutex::new(Vec::<String>::new());
        let always = |c: AnisetteConfiguration| {
            seen.lock().unwrap().push(c.effective_anisette_url_v3());
            async { Err::<String, _>(Error::AuthSrpWithMessage(-23782, "x".into())) }
        };
        assert!(login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &always).await.is_err());
        assert_eq!(seen.lock().unwrap().len(), 1);
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ⑥ 默认连不上 → 临时试备用成功；不写 V3_URL_FILE（下次仍从默认开始）
    {
        let dir = base.with_extension("d");
        let _ = std::fs::remove_dir_all(&dir);
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let seen = Mutex::new(Vec::<String>::new());
        let attempt = |c: AnisetteConfiguration| {
            let url = c.effective_anisette_url_v3();
            seen.lock().unwrap().push(url.clone());
            async move {
                if url == DEFAULT_ANISETTE_URL_V3 {
                    Err(Error::Anisette(AnisetteError::server_unreachable_for_test("502 Bad Gateway")))
                } else {
                    Ok(url)
                }
            }
        };
        let r = login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &attempt).await;
        assert_eq!(r.unwrap(), FALLBACK_ANISETTE_URL_V3);
        assert_eq!(*seen.lock().unwrap(), vec![DEFAULT_ANISETTE_URL_V3.to_string(), FALLBACK_ANISETTE_URL_V3.to_string()]);
        assert!(!dir.join(V3_URL_FILE).exists(), "临时切备用不该写 V3_URL_FILE");
        assert_eq!(config.effective_anisette_url_v3(), DEFAULT_ANISETTE_URL_V3);
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ⑦ 默认连不上 + 备用也连不上 → 返回备用的错误、不写文件、数据目录保持默认
    {
        let dir = base.with_extension("e");
        let _ = std::fs::remove_dir_all(&dir);
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let seen = Mutex::new(Vec::<String>::new());
        let down = |c: AnisetteConfiguration| {
            seen.lock().unwrap().push(c.effective_anisette_url_v3());
            async { Err::<String, _>(unreachable()) }
        };
        let r = login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &down).await;
        assert!(matches!(r, Err(Error::Anisette(_))));
        assert_eq!(*seen.lock().unwrap(), vec![DEFAULT_ANISETTE_URL_V3.to_string(), FALLBACK_ANISETTE_URL_V3.to_string()]);
        assert!(!dir.join(V3_URL_FILE).exists());
        assert_eq!(config.effective_anisette_url_v3(), DEFAULT_ANISETTE_URL_V3);
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ⑧ 已持久在备用（V3_URL_FILE=备用）时，连不上只试一次、不再换（默认分支守卫 from==默认 不成立）
    {
        let dir = base.with_extension("f");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join(V3_URL_FILE), FALLBACK_ANISETTE_URL_V3).unwrap();
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let n = Mutex::new(0);
        let down = |_c: AnisetteConfiguration| {
            *n.lock().unwrap() += 1;
            async { Err::<String, _>(unreachable()) }
        };
        assert!(login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &down).await.is_err());
        assert_eq!(*n.lock().unwrap(), 1);
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ⑨ InvalidArgument（Apple 错误页，omnisette 已对 Apple 重试）不算服务器挂、不换
    {
        let dir = base.with_extension("g");
        let _ = std::fs::remove_dir_all(&dir);
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let n = Mutex::new(0);
        let ia = |_c: AnisetteConfiguration| {
            *n.lock().unwrap() += 1;
            async { Err::<String, _>(Error::Anisette(AnisetteError::InvalidArgument("apple error page".into()))) }
        };
        assert!(login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &ia).await.is_err());
        assert_eq!((*n.lock().unwrap(), config.effective_anisette_url_v3()), (1, DEFAULT_ANISETTE_URL_V3.to_string()));
        let _ = std::fs::remove_dir_all(&dir);
    }

    // ⑩ 默认 -23782 拒、备用也登不上（如 sidestore 死源）→ 不持久化、下次仍从默认开始
    //    （修 sidestore 死源陷阱：一次 -23782 不再把账号永久钉死在一个无法完成登录的备用源上）
    {
        let dir = base.with_extension("h");
        let _ = std::fs::remove_dir_all(&dir);
        let config = AnisetteConfiguration::new().set_configuration_path(dir.clone());
        let seen = Mutex::new(Vec::<String>::new());
        let both_bad = |c: AnisetteConfiguration| {
            seen.lock().unwrap().push(c.effective_anisette_url_v3());
            async { Err::<String, _>(Error::AuthSrpWithMessage(-23782, "A Mac with macOS 10.13 or later is required".into())) }
        };
        let r = login_with_anisette_fallback(config.clone(), || "a@b.c".into(), &both_bad).await;
        assert!(r.is_err());
        assert_eq!(*seen.lock().unwrap(), vec![DEFAULT_ANISETTE_URL_V3.to_string(), FALLBACK_ANISETTE_URL_V3.to_string()], "默认→-23782→试备用一次");
        assert!(!dir.join(V3_URL_FILE).exists(), "备用也登不上则不持久化（不把账号钉死在死源上）");
        assert_eq!(config.effective_anisette_url_v3(), DEFAULT_ANISETTE_URL_V3, "下次仍从默认开始");
        let _ = std::fs::remove_dir_all(&dir);
    }

    println!("登录回退 10 项全过（含仅成功才持久化、修 sidestore 死源陷阱）");
}
