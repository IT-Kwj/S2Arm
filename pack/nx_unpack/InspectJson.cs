// --inspect 输出的 JSON 形状（源码生成序列化）：读取器随 App 发布为 NativeAOT 单文件，反射序列化在 AOT 下被关掉（匿名类型 + JsonSerializer.Serialize
//   运行时抛 InvalidOperationException，导入任何游戏都失败；开反射开关也只会因裁剪静默输出 {}）。字段名、顺序、取值与原匿名类型逐字一致：
//   属性按声明顺序写，名字由 CamelCase 命名策略从属性名得出（builds 是字典，键不受命名策略影响）。
using System.Collections.Generic;
using System.Text.Json.Serialization;

sealed record InspectPackage(string TitleId, string BaseId, uint Version, string Type, string Name, string EnglishName, string Display,
    Dictionary<string, string> Builds, string GuestIsa, string Icon, int Controls, long ContentBytes, string[] ContentIds,
    Dictionary<string, string> Names,   // 各语言标题（lproj 代码 → 名字，同 pack/display_name.py title_names）：游戏库按界面语言选名
    int GuestAddressSpace);   // NPDM 地址空间类型 0–7（Inspect.cs NpdmAddressSpace；-1 = 读不出），取法同 guestIsa、更新优先：类型不是 1 / 3 的也算 32 位游戏，出包前拦

sealed record InspectResult(int Schema, List<InspectPackage> Packages);

[JsonSourceGenerationOptions(PropertyNamingPolicy = JsonKnownNamingPolicy.CamelCase)]
[JsonSerializable(typeof(InspectResult))]
sealed partial class InspectJsonContext : JsonSerializerContext { }
