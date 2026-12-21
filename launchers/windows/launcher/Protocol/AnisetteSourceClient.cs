// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
namespace S2Arm.Launcher.Protocol;

/// <summary>#3374：打开 Impactor 登录 / 装机之前，用随包 Python（pack/jobs/main.py prepareAnisette，与 Mac 登录同一套探测 apple_login._switch_source）
/// 把报 macOS; 的 anisette 源换掉，写进 %APPDATA%\PlumeImpactor\anisette-v3-url（Impactor 补丁 0001 effective_anisette_url_v3 读它）。探测逻辑只在 Python 里一份，
/// 这里不另写；只负责在开 Impactor 前把它跑完（源没换好就开，Impactor 读到的还是毒源）。换了源返回 Python 打印的 S2A_ANISETTE_SRC 一行；
/// 没换 / 跑不起来 / 超时返回 null，都不挡打开 Impactor（最坏照旧用默认源，和改前一样）。</summary>
public static class AnisetteSourceClient
{
    public static async Task<string?> RunAsync(LauncherPaths paths, string privateRoot, CancellationToken cancellationToken)
    {
        if (EnvironmentProbe.BundleIncomplete(paths)) return null;
        var info = EnvironmentProbe.StartInfo(paths, Path.Combine(privateRoot, "anisette"));
        info.Arguments = EnvironmentProbe.Arguments("python -X utf8 pack/jobs/main.py prepareAnisette", "python3 -X utf8 pack/jobs/main.py prepareAnisette");
        try
        {
            var output = await EnvironmentProbe.RunProcessAsync(info, cancellationToken, 64 * 1024);
            var text = output.StandardOutput.Trim();
            return text.Contains("S2A_ANISETTE_SRC", StringComparison.Ordinal) ? text : null;
        }
        catch (Exception error) when (error is IOException or OperationCanceledException or System.ComponentModel.Win32Exception or InvalidOperationException or BundleIncompleteException) { return null; }
    }
}
