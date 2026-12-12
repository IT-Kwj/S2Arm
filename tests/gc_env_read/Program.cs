// GC 上限读回探针：
//   --expect <bytes>  TotalAvailableMemoryBytes 必须等于期望（正对照）
//   --not    <bytes>  TotalAvailableMemoryBytes 必须不等于值（负对照：设了 0x 前缀的值被忽略）
// 门禁手动：需要 dotnet，由 tests/gc_env_read_test.sh 在装有 dotnet 的机器上执行。
long expect = -1;
bool negate = false;
for (int i = 0; i < args.Length - 1; i++)
{
    if (args[i] == "--expect") { expect = long.Parse(args[i + 1]); break; }
    if (args[i] == "--not")    { expect = long.Parse(args[i + 1]); negate = true; break; }
}
if (expect < 0) { Console.Error.WriteLine("用法：GcLimitRead --expect <bytes> | --not <bytes>"); return 1; }

var info = GC.GetGCMemoryInfo();
long actual = info.TotalAvailableMemoryBytes;

if (!negate)
{
    if (actual == expect)
    {
        Console.WriteLine($"期望 → 真结果：{expect} → {actual}  绿");
        return 0;
    }
    Console.Error.WriteLine($"期望 → 真结果：{expect} → {actual}  红（差 {actual - expect:+#;-#;0}）");
    return 1;
}
else
{
    if (actual != expect)
    {
        Console.WriteLine($"负对照（0x 前缀被忽略）：期望不等于 {expect} → 实际 {actual}  绿");
        return 0;
    }
    Console.Error.WriteLine($"负对照失败：0x 前缀本不应生效，但读回 {actual} 恰好等于 {expect}");
    return 1;
}
