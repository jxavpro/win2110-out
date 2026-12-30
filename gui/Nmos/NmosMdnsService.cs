using System.Net;
using System.Net.Sockets;
using System.Text;

namespace Win2110Control.Nmos;

// Full pure-C# mDNS / DNS-SD (RFC 6762) service for AMWA NMOS IS-04:
//   1. Advertises _nmos-node._tcp.local. (PTR, SRV, TXT, A) on 224.0.0.251:5353
//      so peer-to-peer controllers (NMOS Explorer, Easy-NMOS, etc.) discover this node automatically.
//   2. Discovers _nmos-register._tcp.local. with proper multicast interface binding,
//      QU (unicast-response) bit, and TXT record parsing (api_ver, api_proto, pri).
public class NmosMdnsService : IDisposable
{
    private static readonly IPAddress MdnsAddr = IPAddress.Parse("224.0.0.251");
    private static readonly IPEndPoint MdnsEndpoint = new(MdnsAddr, 5353);

    private UdpClient? _udp;
    private CancellationTokenSource? _cts;
    private Task? _rxTask;
    private Task? _announceTask;

    private string _instanceName = "win2110-out";
    private string _hostIp = "127.0.0.1";
    private string _hostLabel = "win2110-out";
    private int _httpPort = 8081;
    private int _verCounter = 1;

    public event Action<string>? OnLog;

    public void StartAdvertising(string hostIp, int httpPort, string nodeLabel)
    {
        Stop();
        _hostIp = (string.IsNullOrEmpty(hostIp) || hostIp == "0.0.0.0") ? "127.0.0.1" : hostIp;
        _httpPort = httpPort;
        _hostLabel = SanitizeDnsLabel(Environment.MachineName);
        _instanceName = SanitizeDnsLabel($"{nodeLabel}-{Environment.MachineName}");

        try
        {
            _udp = new UdpClient(AddressFamily.InterNetwork);
            _udp.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
            _udp.Client.Bind(new IPEndPoint(IPAddress.Any, 5353));

            var ifaceIp = IPAddress.Parse(_hostIp);
            if (!IPAddress.IsLoopback(ifaceIp))
            {
                _udp.JoinMulticastGroup(MdnsAddr, ifaceIp);
                _udp.Client.SetSocketOption(SocketOptionLevel.IP, SocketOptionName.MulticastInterface, ifaceIp.GetAddressBytes());
            }
            else
            {
                _udp.JoinMulticastGroup(MdnsAddr);
            }
            _udp.MulticastLoopback = true;
            _udp.Ttl = 255;

            _cts = new CancellationTokenSource();
            var ct = _cts.Token;
            _rxTask = Task.Run(() => ReceiveLoopAsync(ct), ct);
            _announceTask = Task.Run(() => AnnounceLoopAsync(ct), ct);

            OnLog?.Invoke($"mDNS advertising _nmos-node._tcp.local. ({_instanceName}, {_hostIp}:{_httpPort})");
        }
        catch (Exception ex)
        {
            OnLog?.Invoke($"mDNS responder warning (port 5353): {ex.Message}");
            Stop();
        }
    }

    public void BumpVersionAndAnnounce()
    {
        Interlocked.Increment(ref _verCounter);
        _ = SendAnnouncementAsync(ttl: 120);
    }

    public void Stop()
    {
        if (_cts != null)
        {
            // Send RFC 6762 goodbye packets (TTL=0)
            try { SendAnnouncementAsync(ttl: 0).Wait(300); } catch { }
            _cts.Cancel();
            try { _udp?.Close(); } catch { }
            try { Task.WaitAll([_rxTask ?? Task.CompletedTask, _announceTask ?? Task.CompletedTask], 500); } catch { }
            _cts.Dispose();
            _cts = null;
        }
        _udp?.Dispose();
        _udp = null;
    }

    private async Task AnnounceLoopAsync(CancellationToken ct)
    {
        // RFC 6762 startup announcements: 0s, 1s, 2s, then every 15s
        int[] delays = [0, 1000, 2000];
        foreach (int d in delays)
        {
            if (ct.IsCancellationRequested) return;
            if (d > 0) await DelaySafe(d, ct);
            await SendAnnouncementAsync(ttl: 120);
        }
        while (!ct.IsCancellationRequested)
        {
            await DelaySafe(15000, ct);
            if (!ct.IsCancellationRequested)
                await SendAnnouncementAsync(ttl: 120);
        }
    }

    private async Task ReceiveLoopAsync(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested && _udp != null)
        {
            try
            {
                var res = await _udp.ReceiveAsync(ct);
                if (IsQueryForOurNode(res.Buffer))
                {
                    await SendAnnouncementAsync(ttl: 120, target: null);
                }
            }
            catch (OperationCanceledException) { break; }
            catch (ObjectDisposedException) { break; }
            catch { await DelaySafe(200, ct); }
        }
    }

    private async Task SendAnnouncementAsync(uint ttl, IPEndPoint? target = null)
    {
        if (_udp == null) return;
        try
        {
            byte[] pkt = BuildNodeAnnouncementPacket(ttl);
            await _udp.SendAsync(pkt, pkt.Length, target ?? MdnsEndpoint);
        }
        catch { /* ignore transient NIC errors */ }
    }

    private byte[] BuildNodeAnnouncementPacket(uint ttl)
    {
        string ptrName = "_nmos-node._tcp.local";
        string srvName = $"{_instanceName}._nmos-node._tcp.local";
        string hostFqdn = $"{_hostLabel}.local";
        int v = _verCounter;

        var buf = new List<byte>(512)
        {
            0x00, 0x00, // ID
            0x84, 0x00, // Flags: Response + Authoritative Answer
            0x00, 0x00, // QDCOUNT = 0
            0x00, 0x04, // ANCOUNT = 4 (PTR, SRV, TXT, A)
            0x00, 0x00, // NSCOUNT = 0
            0x00, 0x00, // ARCOUNT = 0
        };

        // 1. PTR: _nmos-node._tcp.local -> <instance>._nmos-node._tcp.local
        byte[] srvNameBytes = EncodeDnsName(srvName);
        WriteRecord(buf, ptrName, 12, 0x0001, ttl, srvNameBytes);

        // 2. SRV: <instance>._nmos-node._tcp.local -> <host>.local:<port>
        byte[] hostBytes = EncodeDnsName(hostFqdn);
        var srvData = new List<byte>(6 + hostBytes.Length)
        {
            0x00, 0x00, // priority
            0x00, 0x00, // weight
            (byte)((_httpPort >> 8) & 0xFF),
            (byte)(_httpPort & 0xFF),
        };
        srvData.AddRange(hostBytes);
        WriteRecord(buf, srvName, 33, 0x8001, ttl, [.. srvData]);

        // 3. TXT: IS-04 v1.3.2 metadata
        string[] txts =
        [
            "api_ver=v1.3,v1.2",
            "api_proto=http",
            $"ver_slf={v % 256}",
            $"ver_src={v % 256}",
            $"ver_flw={v % 256}",
            $"ver_dvc={v % 256}",
            $"ver_snd={v % 256}",
            "ver_rcv=0"
        ];
        var txtData = new List<byte>();
        foreach (string kv in txts)
        {
            byte[] b = Encoding.ASCII.GetBytes(kv);
            txtData.Add((byte)b.Length);
            txtData.AddRange(b);
        }
        WriteRecord(buf, srvName, 16, 0x8001, ttl, [.. txtData]);

        // 4. A: <host>.local -> IPv4
        if (IPAddress.TryParse(_hostIp, out var ip) && ip.AddressFamily == AddressFamily.InterNetwork)
        {
            WriteRecord(buf, hostFqdn, 1, 0x8001, ttl, ip.GetAddressBytes());
        }

        return [.. buf];
    }

    private static bool IsQueryForOurNode(byte[] buf)
    {
        if (buf.Length < 12) return false;
        int flags = (buf[2] << 8) | buf[3];
        if ((flags & 0x8000) != 0) return false; // ignore responses
        int qd = (buf[4] << 8) | buf[5];
        int pos = 12;
        for (int i = 0; i < qd && pos < buf.Length; i++)
        {
            string qname = ReadDnsName(buf, ref pos);
            pos += 4; // qtype + qclass
            if (qname.Contains("_nmos-node", StringComparison.OrdinalIgnoreCase) ||
                qname.Contains("_services._dns-sd", StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }
        return false;
    }

    // Properly discover _nmos-register._tcp.local. using selected NIC interface + QU (unicast response) bit + TXT parsing
    public static async Task<string?> DiscoverRegistryAsync(string localIp, CancellationToken ct)
    {
        var candidates = new List<(int Priority, string Url)>();
        try
        {
            using var udp = new UdpClient(AddressFamily.InterNetwork);
            udp.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
            // Try binding port 5353 so we receive multicast replies; fall back to ephemeral port with QU bit
            bool bound5353 = false;
            try
            {
                udp.Client.Bind(new IPEndPoint(IPAddress.Any, 5353));
                bound5353 = true;
            }
            catch
            {
                udp.Client.Bind(new IPEndPoint(IPAddress.Any, 0));
            }

            IPAddress? ifaceIp = (IPAddress.TryParse(localIp, out var lip) && !lip.Equals(IPAddress.Any) && !IPAddress.IsLoopback(lip))
                ? lip : null;

            if (bound5353)
            {
                if (ifaceIp != null)
                {
                    try { udp.JoinMulticastGroup(MdnsAddr, ifaceIp); } catch { udp.JoinMulticastGroup(MdnsAddr); }
                }
                else
                {
                    try { udp.JoinMulticastGroup(MdnsAddr); } catch { }
                }
            }
            if (ifaceIp != null)
            {
                try { udp.Client.SetSocketOption(SocketOptionLevel.IP, SocketOptionName.MulticastInterface, ifaceIp.GetAddressBytes()); } catch { }
            }
            udp.MulticastLoopback = true;

            // Send BOTH QU (unicast response, 0x8001) and QM (multicast, 0x0001) queries for maximum compatibility
            byte[] qUnicast = BuildPtrQuery("_nmos-register._tcp.local", unicastResponse: true);
            byte[] qMulticast = BuildPtrQuery("_nmos-register._tcp.local", unicastResponse: false);
            await udp.SendAsync(qUnicast, qUnicast.Length, MdnsEndpoint);
            if (bound5353)
                await udp.SendAsync(qMulticast, qMulticast.Length, MdnsEndpoint);

            using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            timeoutCts.CancelAfter(1500);

            while (!timeoutCts.IsCancellationRequested)
            {
                var res = await udp.ReceiveAsync(timeoutCts.Token);
                var found = ParseRegistryResponse(res.Buffer, res.RemoteEndPoint.Address);
                if (found != null) candidates.Add(found.Value);
            }
        }
        catch { /* timeout or blocked */ }

        if (candidates.Count == 0) return null;
        return candidates.OrderBy(c => c.Priority).First().Url;
    }

    private static byte[] BuildPtrQuery(string name, bool unicastResponse)
    {
        var bytes = new List<byte>
        {
            0x00, 0x00, 0x00, 0x00,
            0x00, 0x01, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00,
        };
        bytes.AddRange(EncodeDnsName(name));
        bytes.Add(0x00); bytes.Add(0x0C); // QTYPE = PTR
        bytes.Add(unicastResponse ? (byte)0x80 : (byte)0x00); // QU bit!
        bytes.Add(0x01); // QCLASS = IN
        return [.. bytes];
    }

    private static (int Priority, string Url)? ParseRegistryResponse(byte[] buf, IPAddress fallbackAddr)
    {
        if (buf.Length < 12) return null;
        int flags = (buf[2] << 8) | buf[3];
        if ((flags & 0x8000) == 0) return null; // only responses

        int qd = (buf[4] << 8) | buf[5];
        int an = (buf[6] << 8) | buf[7];
        int ns = (buf[8] << 8) | buf[9];
        int ar = (buf[10] << 8) | buf[11];
        int pos = 12;

        for (int i = 0; i < qd; i++) { ReadDnsName(buf, ref pos); pos += 4; }

        int totalRr = an + ns + ar;
        int? srvPort = null;
        string? srvTarget = null;
        var aRecords = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        string apiProto = "http";
        string apiVer = "v1.3";
        int priority = 100;

        for (int i = 0; i < totalRr && pos + 10 <= buf.Length; i++)
        {
            string rname = ReadDnsName(buf, ref pos);
            if (pos + 10 > buf.Length) break;
            int rtype = (buf[pos] << 8) | buf[pos + 1];
            int rdlen = (buf[pos + 8] << 8) | buf[pos + 9];
            pos += 10;
            if (pos + rdlen > buf.Length) break;
            int rdataEnd = pos + rdlen;

            if (rtype == 33 && rdlen >= 6 && rname.Contains("_nmos-register", StringComparison.OrdinalIgnoreCase)) // SRV
            {
                srvPort = (buf[pos + 4] << 8) | buf[pos + 5];
                int tpos = pos + 6;
                srvTarget = ReadDnsName(buf, ref tpos);
            }
            else if (rtype == 16 && rname.Contains("_nmos-register", StringComparison.OrdinalIgnoreCase)) // TXT
            {
                int tpos = pos;
                while (tpos < rdataEnd)
                {
                    int tlen = buf[tpos++];
                    if (tpos + tlen > rdataEnd) break;
                    string kv = Encoding.ASCII.GetString(buf, tpos, tlen);
                    tpos += tlen;
                    if (kv.StartsWith("api_proto=", StringComparison.OrdinalIgnoreCase))
                        apiProto = kv[10..].Trim();
                    else if (kv.StartsWith("api_ver=", StringComparison.OrdinalIgnoreCase))
                    {
                        var vers = kv[8..].Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
                        if (vers.Contains("v1.3", StringComparer.OrdinalIgnoreCase)) apiVer = "v1.3";
                        else if (vers.Contains("v1.2", StringComparer.OrdinalIgnoreCase)) apiVer = "v1.2";
                        else if (vers.Length > 0) apiVer = vers[^1];
                    }
                    else if (kv.StartsWith("pri=", StringComparison.OrdinalIgnoreCase) && int.TryParse(kv[4..], out var pVal))
                    {
                        priority = pVal;
                    }
                }
            }
            else if (rtype == 1 && rdlen == 4) // A
            {
                aRecords[rname] = $"{buf[pos]}.{buf[pos + 1]}.{buf[pos + 2]}.{buf[pos + 3]}";
            }

            pos = rdataEnd;
        }

        if (!srvPort.HasValue) return null;
        string host = fallbackAddr.ToString();
        if (!string.IsNullOrEmpty(srvTarget) && aRecords.TryGetValue(srvTarget, out var mappedIp))
            host = mappedIp;
        else if (aRecords.Count > 0)
            host = aRecords.Values.First();

        return (priority, $"{apiProto}://{host}:{srvPort.Value}/x-nmos/registration/{apiVer}");
    }

    private static void WriteRecord(List<byte> buf, string name, ushort type, ushort cls, uint ttl, byte[] rdata)
    {
        buf.AddRange(EncodeDnsName(name));
        buf.Add((byte)((type >> 8) & 0xFF)); buf.Add((byte)(type & 0xFF));
        buf.Add((byte)((cls >> 8) & 0xFF)); buf.Add((byte)(cls & 0xFF));
        buf.Add((byte)((ttl >> 24) & 0xFF)); buf.Add((byte)((ttl >> 16) & 0xFF));
        buf.Add((byte)((ttl >> 8) & 0xFF)); buf.Add((byte)(ttl & 0xFF));
        buf.Add((byte)((rdata.Length >> 8) & 0xFF)); buf.Add((byte)(rdata.Length & 0xFF));
        buf.AddRange(rdata);
    }

    private static byte[] EncodeDnsName(string name)
    {
        var outBytes = new List<byte>();
        foreach (string label in name.Split('.', StringSplitOptions.RemoveEmptyEntries))
        {
            byte[] b = Encoding.ASCII.GetBytes(label);
            outBytes.Add((byte)Math.Min(63, b.Length));
            outBytes.AddRange(b.Take(63));
        }
        outBytes.Add(0x00);
        return [.. outBytes];
    }

    private static string ReadDnsName(byte[] b, ref int p)
    {
        int jumps = 0;
        int origNext = -1;
        var parts = new List<string>();
        while (p < b.Length && jumps++ < 16)
        {
            byte len = b[p];
            if (len == 0) { p++; break; }
            if ((len & 0xC0) == 0xC0)
            {
                if (p + 1 >= b.Length) break;
                int ptr = ((len & 0x3F) << 8) | b[p + 1];
                if (origNext == -1) origNext = p + 2;
                p = ptr;
                continue;
            }
            p++;
            if (p + len > b.Length) break;
            parts.Add(Encoding.ASCII.GetString(b, p, len));
            p += len;
        }
        if (origNext != -1) p = origNext;
        return string.Join('.', parts);
    }

    private static string SanitizeDnsLabel(string s)
    {
        var sb = new StringBuilder();
        foreach (char c in s)
        {
            if (char.IsLetterOrDigit(c) || c == '-') sb.Append(char.ToLowerInvariant(c));
            else if (c == ' ' || c == '_') sb.Append('-');
        }
        string r = sb.ToString().Trim('-');
        if (r.Length == 0) r = "win2110-out";
        return r.Length > 48 ? r[..48] : r;
    }

    private static async Task DelaySafe(int ms, CancellationToken ct)
    {
        try { await Task.Delay(ms, ct); } catch (OperationCanceledException) { }
    }

    public void Dispose() => Stop();
}
