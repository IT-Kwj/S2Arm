// S2Arm：补丁「远端 anisette 源的登录身份一致性」检查（(b)，2026-12-23 重写；tools/plumesign_build.py 编之前跑）。
// -29004 真因（2026-12-23 实测坐实）：macOS 包不带本地 ADI 库，登录都走远端 anisette 源；源的 ADI 机器数据是给它
// 自报机型生成的。若发给苹果的 X-Mme-Client-Info 机型 ≠ 源自报机型，苹果判 environment mismatch（SRP -29004）；
// 且 OS 名 token 必须是 "Mac OS X"——源可能报 "macOS"，那样会被 GsService2 回 HTTP 503。旧版把身份钉死成固定机型
// （provisioning_identity 返回 apple_client_info()）正是 -29004 之源（源换机型后对不上）。
// 修法 (b)：provisioning_identity 取源自报机型、把 OS token 规整成 "Mac OS X"、配现代 UA；login 侧沿用这份身份
// （anisette_data.generate_headers 原样保留 provider 的 X-Mme-Client-Info，不再钉死覆盖）。provisioning 与 login 仍
// 用同一份身份——保留补丁 0005 的「两边一致、避免验证码后 -22410」。核（都是闭式、不跑网络）：
//   ① 源报 X → provisioning 身份的机型/系统版本/build 等于 X，只把 OS 名 token 规整成 "Mac OS X"
//   ② 不同的源报不同机型 → provisioning 身份跟着变（动态跟随源，不是钉死常量）
//   ③ 规整后系统名恒为 "Mac OS X"、绝无 "macOS"（否则 GsService2 503）
//   ④ UA = 现代 akd 值（provisioning 与 login 同源），不用源自报的上古 UA
//   ⑤ login 侧 generate_headers 原样保留 provider 的 X-Mme-Client-Info（= 规整后的源身份），不再覆盖
//   ⑥ provisioning 状态文件按源 URL 分开、同一源名字固定（不每次重开通）
use omnisette::identity::{apple_user_agent, normalize_client_info};
use omnisette::remote_anisette_v3::provisioning_identity;
use omnisette::*;
use std::collections::HashMap;

fn main() {
    let mut bad = Vec::new();
    let mut ok = |cond: bool, what: &str| { println!("{} {what}", if cond { "✓" } else { "✗" }); if !cond { bad.push(what.to_string()); } };

    // 源 A：报 "macOS" token（如 mac-ani 现在：Mac15,7 / macOS 27.0 / 26A5378j，上古 UA）
    let a_ci = "<Mac15,7> <macOS;27.0;26A5378j> <com.apple.AuthKit/1 (com.apple.akd/1.0)>";
    let a_ua = "akd/1.0 CFNetwork/808.1.4";
    let (info, agent) = provisioning_identity(a_ci, a_ua);
    // ① 机型/版本/build 来自源，只有 OS token 规整成 Mac OS X
    ok(info == "<Mac15,7> <Mac OS X;27.0;26A5378j> <com.apple.AuthKit/1 (com.apple.akd/1.0)>",
       "① provisioning 身份=源机型(Mac15,7/27.0/26A5378j)，仅把 macOS 规整为 Mac OS X");
    // ③ 绝无 macOS，有 Mac OS X
    ok(info.contains("<Mac OS X;") && !info.contains("<macOS;"), "③ 系统名 Mac OS X（macOS 会被 GsService2 回 503）");
    // ④ UA = 现代 akd（带 Darwin 段），不是源的上古 UA
    ok(agent == apple_user_agent() && agent.contains("Darwin/"), "④ UA=现代 akd 值（provisioning 与 login 同源）");
    ok(agent != a_ua, "④ 不用源自报的上古 UA（CFNetwork/808 会 503）");

    // ② 换个源报不同机型 → 身份跟着变（动态跟随源、非钉死）
    let b_ci = "<MacBookAir10,1> <macOS;26.2;25C101> <com.apple.AuthKit/1 (com.apple.akd/1.0)>";
    let (info2, _) = provisioning_identity(b_ci, a_ua);
    ok(info2 == "<MacBookAir10,1> <Mac OS X;26.2;25C101> <com.apple.AuthKit/1 (com.apple.akd/1.0)>",
       "② 换源报 MacBookAir10,1 → 身份跟着变（动态跟随源、非钉死常量）");
    ok(info2 != info, "② 两个不同源得到不同身份");

    // ① 源本就报 Mac OS X token → 原样保留
    let c_ci = "<Mac16,11> <Mac OS X;27.0.1;26A434> <com.apple.AuthKit/1 (com.apple.akd/1.0)>";
    ok(normalize_client_info(c_ci) == c_ci, "① 源已是 Mac OS X token 则原样保留");

    // ⑤ login 侧：generate_headers 原样保留 provider 的 X-Mme-Client-Info（= 规整后的源身份）
    let mut base = HashMap::new();
    base.insert("X-Mme-Client-Info".to_string(), info.clone());
    base.insert("X-Apple-I-MD".to_string(), "otp".to_string());
    base.insert("X-Apple-I-MD-M".to_string(), "mid".to_string());
    let data = plume_core::auth::anisette_data::AnisetteData {
        base_headers: base, generated_at: std::time::SystemTime::now(), config: AnisetteConfiguration::new() };
    let h = data.generate_headers(false, true, true);
    ok(h.get("X-Mme-Client-Info").map(String::as_str) == Some(info.as_str()),
       "⑤ 发给苹果的 X-Mme-Client-Info 原样=源身份（不再钉死覆盖）");

    // ⑥ provisioning 状态文件按源 URL 分开、同一源名字固定
    let d = state_file_name(DEFAULT_ANISETTE_URL_V3);
    let f = state_file_name(FALLBACK_ANISETTE_URL_V3);
    ok(!d.is_empty() && d != f, "⑥ provisioning 状态文件按源 URL 分开");
    ok(state_file_name(DEFAULT_ANISETTE_URL_V3) == d, "⑥ 同一源名字固定（不每次重开通）");

    if !bad.is_empty() { eprintln!("✗ 远端身份一致性检查：{} 项不通", bad.len()); std::process::exit(1); }
    println!("✓ 远端身份一致性检查全部通过（9 项）");
}
