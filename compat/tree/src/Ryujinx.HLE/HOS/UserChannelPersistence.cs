using Ryujinx.HLE.HOS.Services.Am.AppletOE.ApplicationProxyService.ApplicationProxy.Types;
using System;
using System.Collections.Generic;

namespace Ryujinx.HLE.HOS
{
    public class UserChannelPersistence
    {
        private readonly Stack<byte[]> _userChannelStorages;
        public int PreviousIndex { get; private set; }
        public int Index { get; private set; }
        public ProgramSpecifyKind Kind { get; private set; }
        public bool ShouldRestart { get; set; }

        public UserChannelPersistence()
        {
            _userChannelStorages = new Stack<byte[]>();
            Kind = ProgramSpecifyKind.ExecuteProgram;
            PreviousIndex = -1;
            Index = 0;
        }

        public void Clear()
        {
            _userChannelStorages.Clear();
        }

        public void Push(byte[] data)
        {
            _userChannelStorages.Push(data);
        }

        public byte[] Pop()
        {
            _userChannelStorages.TryPop(out byte[] result);

            return result;
        }

        public bool IsEmpty => _userChannelStorages.Count == 0;

        // S2Arm：换进程重新起局的壳（安卓）把用户通道带到新进程（services Host.cs 通道交接）。
        //   Storages 从栈底到栈顶；Restore 原样还原四项，栈顺序不变
        public byte[][] Storages()
        {
            byte[][] top = _userChannelStorages.ToArray();   // 栈顶在前
            Array.Reverse(top);
            return top;
        }

        public void Restore(int previousIndex, int index, ProgramSpecifyKind kind, bool shouldRestart, byte[][] bottomToTop)
        {
            PreviousIndex = previousIndex;
            Index = index;
            Kind = kind;
            ShouldRestart = shouldRestart;
            _userChannelStorages.Clear();
            foreach (byte[] data in bottomToTop) _userChannelStorages.Push(data);
        }

        public void ExecuteProgram(ProgramSpecifyKind kind, ulong value)
        {
            Kind = kind;
            PreviousIndex = Index;
            ShouldRestart = true;

            switch (kind)
            {
                case ProgramSpecifyKind.ExecuteProgram:
                    Index = (int)value;
                    break;
                case ProgramSpecifyKind.RestartProgram:
                    break;
                default:
                    throw new NotImplementedException($"{kind} not implemented");
            }
        }
    }
}
