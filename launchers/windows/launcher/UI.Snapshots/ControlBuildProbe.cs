// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 控制口 /build 与自动更新退避（#3081：s2armctl build 回 {"ok":true} 却没建作业；phoneKeptPull 连败照每 2 分钟发，一夜 182 次）。期望手写：
//   ① 游戏库连着、这款能出，但出包作业起不来（探针环境没有引擎，编排作业一条事件都发不出就结束）→ /build 回 409、ok=false、error 非空，作业登记清空；
//   ② 连败第 1–6 次后的间隔：2、4、8、16、30、30 分钟（按每 2 分钟一轮、跳过轮数 + 1 算）。
//   ③ 这台电脑缺离线着色器（Linux）：target=android → 不问着色器、出包作业照起（这里没引擎，回 409 的原因是作业没起来，不是着色器）；
//      target=ios → 409、原因写缺着色器和 withoutShaders，作业没起；带 withoutShaders 再发 → 不再拦；三条都不许回 pending、不许弹确认窗。
//      先 android 后 ios：第二条的计划是 iPhone 包，不沿用上一条的安卓；
// 负对照：把 ControlExport 换回「StartPack 后直接 Ok()」，① 回 200 不通。调用方核退出码 0 和末行「✓」。
using System.Collections;
using System.Reflection;
using System.Text;
using System.Text.Json;
using Avalonia.Controls;
using Avalonia.Threading;
using S2Arm.Launcher;
using S2Arm.Launcher.Protocol;

static class ControlBuildProbe
{
    const BindingFlags F = BindingFlags.NonPublic | BindingFlags.Instance;

    public static int Run(string outDir)
    {
        Directory.CreateDirectory(outDir);
        var fails = new List<string>();
        try
        {
            var lib = Path.Combine(outDir, "library"); Directory.CreateDirectory(lib);
            var folder = Path.Combine(lib, "games", "probe"); Directory.CreateDirectory(folder);
            var game = new LibraryGame("0100F00D00000000", "probe", "v1.0.0", "", false, [], Location: new GameLocation("ok", folder, folder, "C:", true));
            var w = new EnvironmentWindow { Width = 1180, Height = 900 };
            w.Show(); Settle(w);
            Set(w, "catalog", new LibraryCatalog([game], true, "密钥已就绪"));
            Set(w, "connectedFolder", lib); Set(w, "libraryId", "probe-lib"); Set(w, "librarySummary", "library.completed");
            Set(w, "updateHintsFor", "probe-lib");
            var body = JsonDocument.Parse("{\"gameId\":\"0100F00D00000000\"}").RootElement.Clone();
            var request = new ControlRequest("POST", "/build", new Dictionary<string, string>(), body);
            var task = (Task<ControlReply>)w.GetType().GetMethod("HandleControl", F)!.Invoke(w, [request])!;
            var until = DateTime.UtcNow.AddSeconds(60);
            while (!task.IsCompleted && DateTime.UtcNow < until) { Dispatcher.UIThread.RunJobs(); Thread.Sleep(20); }
            Settle(w);
            Check(fails, "/build 在 60 秒内回了", task.IsCompletedSuccessfully);
            if (task.IsCompletedSuccessfully)
            {
                var reply = task.Result;
                var text = Encoding.UTF8.GetString(reply.Body);
                var json = JsonDocument.Parse(text).RootElement;
                Check(fails, $"作业没起来 → 409（{reply.Code}：{text}）", reply.Code == 409);
                Check(fails, "回包 ok=false", json.TryGetProperty("ok", out var ok) && ok.ValueKind == JsonValueKind.False);
                Check(fails, "回包带原因", json.TryGetProperty("error", out var err) && err.ValueKind == JsonValueKind.String && err.GetString()!.Length > 0);
            }
            var jobs = (IList)Get(w, "jobs")!;
            Check(fails, $"收尾后作业登记清空（剩 {jobs.Count} 条）", jobs.Count == 0);
            Set(w, "offlineShadersLocal", true); Set(w, "androidProbed", true); Set(w, "androidEnabled", true);
            Set(w, "report", new EnvironmentReport(false, new([new EnvironmentCheck("metal", "Metal", "missing", "", null, null, null)]), null));
            string Send(string json, int code)
            {
                var sent = (Task<ControlReply>)w.GetType().GetMethod("HandleControl", F)!.Invoke(w, [new ControlRequest("POST", "/build", new Dictionary<string, string>(), JsonDocument.Parse(json).RootElement.Clone())])!;
                var limit = DateTime.UtcNow.AddSeconds(25);   // 短于 ControlExport 的 30 秒「pending」：作业没起就会在这里露出来
                while (!sent.IsCompleted && DateTime.UtcNow < limit) { Dispatcher.UIThread.RunJobs(); Thread.Sleep(20); }
                Settle(w);
                var got = sent.IsCompletedSuccessfully ? Encoding.UTF8.GetString(sent.Result.Body) : "没回";
                Check(fails, $"缺着色器 {json} → {code}、不回 pending、不弹窗（{got}）",
                    sent.IsCompletedSuccessfully && sent.Result.Code == code && !got.Contains("pending") && w.OwnedWindows.Count == 0);
                return sent.IsCompletedSuccessfully ? JsonDocument.Parse(got).RootElement.GetProperty("error").GetString()! : "";
            }
            bool PlanHas(string platform) => JsonSerializer.Serialize(w.GetType().GetMethod("PackPlan", F)!.Invoke(w, [game, false])).Contains(platform);
            var android = Send("{\"gameId\":\"0100F00D00000000\",\"target\":\"android\"}", 409);
            Check(fails, $"只出安卓：原因不是着色器（{android}）", android.Length > 0 && !android.Contains("着色器"));
            Check(fails, "只出安卓：计划是安卓、没有 iPhone", PlanHas("android") && !PlanHas("iphone"));
            var ios = Send("{\"gameId\":\"0100F00D00000000\",\"target\":\"ios\"}", 409);
            Check(fails, "出 iPhone 包：原因写缺着色器、怎么继续", ios.Contains("着色器") && ios.Contains("withoutShaders"));
            Check(fails, "先安卓后 iPhone：计划是 iPhone、没有安卓", PlanHas("iphone") && !PlanHas("android"));
            var anyway = Send("{\"gameId\":\"0100F00D00000000\",\"target\":\"ios\",\"withoutShaders\":true}", 409);
            Check(fails, $"带 withoutShaders：不再拦着色器（{anyway}）", anyway.Length > 0 && !anyway.Contains("着色器"));
            Check(fails, "带 withoutShaders：计划带这一项", PlanHas("withoutShaders"));
            Check(fails, "收尾后作业登记还是空的", ((IList)Get(w, "jobs")!).Count == 0);
            w.Close(); Settle(w);

            var ticks = typeof(EnvironmentWindow).GetMethod("PhoneAutoBackoffTicks", BindingFlags.NonPublic | BindingFlags.Static)!;
            var minutes = Enumerable.Range(1, 6).Select(n => ((int)ticks.Invoke(null, [n])! + 1) * 2).ToArray();
            Check(fails, $"连败 1–6 次后间隔 {string.Join("/", minutes)} 分钟（期望 2/4/8/16/30/30）", minutes.SequenceEqual(new[] { 2, 4, 8, 16, 30, 30 }));
        }
        catch (Exception e) { fails.Add($"探针自身出错：{e.GetType().Name}: {e.Message}\n{e.StackTrace}"); }
        foreach (var f in fails) Console.WriteLine("不通 " + f);
        Console.WriteLine($"{(fails.Count == 0 ? "✓" : "✗")} 控制口出包回执与自动更新退避：不通 {fails.Count}");
        return fails.Count == 0 ? 0 : 1;
    }

    static void Check(List<string> fails, string what, bool ok) { Console.WriteLine((ok ? "通 " : "不通 ") + what); if (!ok) fails.Add(what); }
    static void Settle(Window w) { Dispatcher.UIThread.RunJobs(); w.UpdateLayout(); Dispatcher.UIThread.RunJobs(); }
    static object? Get(object obj, string field) => obj.GetType().GetField(field, F)?.GetValue(obj) ?? obj.GetType().GetProperty(field, F)?.GetValue(obj);
    static void Set(object obj, string field, object? value)
    {
        var fi = obj.GetType().GetField(field, F);
        if (fi is not null) { fi.SetValue(obj, value); return; }
        (obj.GetType().GetProperty(field, F | BindingFlags.Public) ?? throw new MissingMemberException(field)).SetValue(obj, value);
    }
}
