using Ryujinx.Common.Logging;
using System;
using System.Net;
using System.Net.Sockets;
using System.Threading;

namespace Ryujinx.HLE.HOS.Services.Ldn.UserServiceCreator.LdnMitm.Proxy
{
    internal class LdnProxyTcpClient : NetCoreServer.TcpClient, ILdnTcpSocket
    {
        private readonly LanProtocol _protocol;
        private byte[] _buffer;
        private int _bufferEnd;
        private int _localDisconnect;
        private int _remoteDisconnectNotified;
        private readonly IPAddress _localAddress;
        // 连接完成信号：OnConnected（成功，IsConnected 已置）/ OnDisconnected（失败或断开）各置一次。
        private readonly ManualResetEventSlim _connectDone = new(false);
        private int _connectResult;   // 0 = 还没回调，1 = 先到的是 OnConnected，-1 = 先到的是 OnDisconnected

        public LdnProxyTcpClient(LanProtocol protocol, IPAddress address, int port, IPAddress localAddress = null) : base(address, port)
        {
            _protocol = protocol;
            _localAddress = localAddress;
            _buffer = new byte[LanProtocol.BufferSize];
            OptionSendBufferSize = LanProtocol.TcpTxBufferSize;
            OptionReceiveBufferSize = LanProtocol.TcpRxBufferSize;
            OptionSendBufferLimit = LanProtocol.TxBufferSizeMax;
            OptionReceiveBufferLimit = LanProtocol.RxBufferSizeMax;
        }

        protected override Socket CreateSocket()
        {
            Socket socket = base.CreateSocket();
            if (_localAddress != null && !socket.IsBound)
            {
                socket.Bind(new IPEndPoint(_localAddress, 0));
            }

            return socket;
        }

        protected override void OnConnected()
        {
            Logger.Info?.PrintMsg(LogClass.ServiceLdn, $"LdnProxyTCPClient connected!");
            Interlocked.CompareExchange(ref _connectResult, 1, 0);
            _connectDone.Set();
        }

        protected override void OnReceived(byte[] buffer, long offset, long size)
        {
            _protocol.Read(ref _buffer, ref _bufferEnd, buffer, (int)offset, (int)size);
        }

        public void DisconnectAndStop()
        {
            Interlocked.Exchange(ref _localDisconnect, 1);
            DisconnectAsync();

            while (IsConnected)
            {
                Thread.Yield();
            }
        }

        public bool SendPacketAsync(EndPoint endPoint, byte[] data)
        {
            if (endPoint != null)
            {
                Logger.Warning?.PrintMsg(LogClass.ServiceLdn, "LdnProxyTcpClient is sending a packet but endpoint is not null.");
            }

            if (IsConnecting && !IsConnected)
            {
                Logger.Info?.PrintMsg(LogClass.ServiceLdn, "LdnProxyTCPClient needs to connect before sending packets. Waiting...");

                while (IsConnecting && !IsConnected)
                {
                    Thread.Yield();
                }
            }

            return SendAsync(data);
        }

        protected override void OnError(SocketError error)
        {
            Logger.Error?.PrintMsg(LogClass.ServiceLdn,
                $"LdnProxyTCPClient caught an error with code {error}; endpoint={Endpoint}, connected={IsConnected}");
        }

        protected override void OnDisconnected()
        {
            Interlocked.CompareExchange(ref _connectResult, -1, 0);
            _connectDone.Set();
            Logger.Info?.PrintMsg(LogClass.ServiceLdn,
                $"LdnProxyTCPClient disconnected; endpoint={Endpoint}, localClose={Volatile.Read(ref _localDisconnect) != 0}");

            if (Volatile.Read(ref _localDisconnect) == 0 &&
                Interlocked.Exchange(ref _remoteDisconnectNotified, 1) == 0)
            {
                _protocol.InvokeClientDisconnected(this);
            }
        }

        protected override void Dispose(bool disposingManagedResources)
        {
            DisconnectAndStop();
            base.Dispose(disposingManagedResources);
        }

        // 等连接完成回调，不轮询标志：NetCoreServer 的 ProcessConnect 先清 IsConnecting、再设套接字选项并按发送 / 接收缓冲大小
        //   预留缓冲、最后才置 IsConnected 并调 OnConnected。原先「IsConnecting 一清就返回 IsConnected」落在这段空档里，
        //   连接其实成功了却返回 false（机器忙时空档变长：门禁 main 上「加入方 TCP 可连接测试房主：未连接」时红时绿）。
        //   结果取先到的那个回调（不再读 IsConnected）；发起走虚调用 ConnectAsync（本类不改写它，出货行为同 base），单测替身据此注入回调时序。
        public override bool Connect()
        {
            _connectDone.Reset();
            Volatile.Write(ref _connectResult, 0);
            if (!ConnectAsync())
            {
                return IsConnected;   // 已连上或正在连：不重复发起
            }

            _connectDone.Wait();

            return Volatile.Read(ref _connectResult) == 1;
        }

        public bool Start()
        {
            throw new InvalidOperationException("Start was called.");
        }

        public bool Stop()
        {
            throw new InvalidOperationException("Stop was called.");
        }
    }
}
