// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
using Ryujinx.HLE.HOS;
using Ryujinx.HLE.HOS.Services.Am.AppletOE.ApplicationProxyService.ApplicationProxy.Types;
using System;
using System.IO;

namespace S2A.Services
{
    // 用户通道交接：换进程重新起局的壳（安卓：S2A_HOST_STOP_RELAUNCH 后从主进程按序号重新拉起游戏进程）把
    //   ExecuteProgram 的程序序号、上一序号与 UnpopToUserChannel 的数据带到下一个进程。苹果进程内重建，通道本来就活着，壳不给路径。
    //   路径由壳给（环境变量 S2A_CHANNEL_HANDOFF）；文件只在一次换程序 / 同程序重启期间存在：重启前写好下一局的通道，
    //   新进程起局读回后删掉；重启没被受理就删掉（游戏照跑当前程序，下次起局不会误读）。
    internal static class ChannelHandoff
    {
        internal const string Variable = "S2A_CHANNEL_HANDOFF";
        private const uint Magic = 0x31484341;   // "ACH1"
        private const int MaxStorages = 64, MaxBytes = 16 << 20;

        internal static string PathFromEnvironment() =>
            Environment.GetEnvironmentVariable(Variable) is { Length: > 0 } path ? path : null;

        // 写下一局的通道（不动内存里的这份）：next 序号、上一序号 = 当前序号，栈原样
        internal static void Save(string path, UserChannelPersistence channel, ProgramSpecifyKind kind, int nextIndex)
        {
            string temporary = path + ".tmp";
            using (var stream = new FileStream(temporary, FileMode.Create, FileAccess.Write, FileShare.None))
            using (var writer = new BinaryWriter(stream))
            {
                byte[][] storages = channel.Storages();
                writer.Write(Magic);
                writer.Write(channel.Index);   // 下一局的上一序号
                writer.Write(nextIndex);
                writer.Write((uint)kind);
                writer.Write(storages.Length);
                foreach (byte[] data in storages)
                {
                    writer.Write(data.Length);
                    writer.Write(data);
                }
                writer.Flush();
                stream.Flush(true);
            }
            File.Move(temporary, path, overwrite: true);
        }

        // 有交接文件就读回到 channel 并删掉文件；没有回 false。文件坏了抛异常（起局报红，不悄悄从序号 0 起）
        internal static bool Load(string path, UserChannelPersistence channel)
        {
            if (path == null || !File.Exists(path)) return false;
            byte[] raw = File.ReadAllBytes(path);
            File.Delete(path);
            try { Restore(raw, path, channel); }
            catch (EndOfStreamException) { throw new InvalidDataException($"用户通道交接文件被截断：{path}"); }
            return true;
        }

        private static void Restore(byte[] raw, string path, UserChannelPersistence channel)
        {
            using var reader = new BinaryReader(new MemoryStream(raw));
            if (reader.ReadUInt32() != Magic) throw new InvalidDataException($"用户通道交接文件格式不对：{path}");
            int previous = reader.ReadInt32(), index = reader.ReadInt32();
            uint kind = reader.ReadUInt32();
            int count = reader.ReadInt32();
            if (index < 0 || index >= Application.MaxPrograms || previous < -1 || previous >= Application.MaxPrograms ||
                !Enum.IsDefined((ProgramSpecifyKind)kind) || count < 0 || count > MaxStorages)
                throw new InvalidDataException($"用户通道交接文件内容越界：上一序号 {previous}、序号 {index}、方式 {kind}、数据 {count} 份");
            var storages = new byte[count][];
            for (int i = 0; i < count; i++)
            {
                int length = reader.ReadInt32();
                if (length < 0 || length > MaxBytes) throw new InvalidDataException($"用户通道交接文件第 {i} 份数据长度 {length} 越界");
                storages[i] = reader.ReadBytes(length);
                if (storages[i].Length != length) throw new InvalidDataException("用户通道交接文件被截断");
            }
            if (reader.BaseStream.Position != raw.Length) throw new InvalidDataException("用户通道交接文件尾部有多余字节");
            channel.Restore(previous, index, (ProgramSpecifyKind)kind, true, storages);
        }

        internal static void Discard(string path)
        {
            if (path != null) File.Delete(path);
        }
    }
}
