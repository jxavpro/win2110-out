using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Win2110Control.Nmos;

public class NmosPersistentIds
{
    public string NodeId { get; set; } = Guid.NewGuid().ToString();
    public string DeviceId { get; set; } = Guid.NewGuid().ToString();
    public string VideoSourceId { get; set; } = Guid.NewGuid().ToString();
    public string VideoFlowId { get; set; } = Guid.NewGuid().ToString();
    public string VideoSenderId { get; set; } = Guid.NewGuid().ToString();
    public string AudioSourceId { get; set; } = Guid.NewGuid().ToString();
    public string AudioFlowId { get; set; } = Guid.NewGuid().ToString();
    public string AudioSenderId { get; set; } = Guid.NewGuid().ToString();
    public string AncSourceId { get; set; } = Guid.NewGuid().ToString();
    public string AncFlowId { get; set; } = Guid.NewGuid().ToString();
    public string AncSenderId { get; set; } = Guid.NewGuid().ToString();

    public static NmosPersistentIds LoadOrCreate(string path)
    {
        try
        {
            if (File.Exists(path))
            {
                var loaded = JsonSerializer.Deserialize<NmosPersistentIds>(File.ReadAllText(path));
                if (loaded != null && Guid.TryParse(loaded.NodeId, out _))
                {
                    // Ensure newly added Anc IDs exist when upgrading old nmos_ids.json
                    if (!Guid.TryParse(loaded.AncSourceId, out _)) loaded.AncSourceId = Guid.NewGuid().ToString();
                    if (!Guid.TryParse(loaded.AncFlowId, out _)) loaded.AncFlowId = Guid.NewGuid().ToString();
                    if (!Guid.TryParse(loaded.AncSenderId, out _)) loaded.AncSenderId = Guid.NewGuid().ToString();
                    return loaded;
                }
            }
        }
        catch { /* recreate below */ }

        var ids = new NmosPersistentIds();
        try
        {
            File.WriteAllText(path, JsonSerializer.Serialize(ids, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { /* non-fatal */ }
        return ids;
    }
}

public class NmosTransportParams
{
    [JsonPropertyName("source_ip")]
    public string SourceIp { get; set; } = "0.0.0.0";

    [JsonPropertyName("destination_ip")]
    public string DestinationIp { get; set; } = "239.20.0.10";

    [JsonPropertyName("source_port")]
    public int SourcePort { get; set; } = 0;

    [JsonPropertyName("destination_port")]
    public int DestinationPort { get; set; } = 5004;

    [JsonPropertyName("rtp_enabled")]
    public bool RtpEnabled { get; set; } = true;

    public NmosTransportParams Clone() => new()
    {
        SourceIp = SourceIp,
        DestinationIp = DestinationIp,
        SourcePort = SourcePort,
        DestinationPort = DestinationPort,
        RtpEnabled = RtpEnabled
    };
}

public class NmosActivation
{
    [JsonPropertyName("mode")]
    public string? Mode { get; set; } = null;

    [JsonPropertyName("requested_time")]
    public string? RequestedTime { get; set; } = null;

    [JsonPropertyName("activation_time")]
    public string? ActivationTime { get; set; } = null;

    public NmosActivation Clone() => new()
    {
        Mode = Mode,
        RequestedTime = RequestedTime,
        ActivationTime = ActivationTime
    };
}

public class NmosConnectionState
{
    [JsonPropertyName("master_enable")]
    public bool MasterEnable { get; set; } = false;

    [JsonPropertyName("activation")]
    public NmosActivation Activation { get; set; } = new();

    [JsonPropertyName("transport_params")]
    public List<NmosTransportParams> TransportParams { get; set; } = [new()];

    public NmosConnectionState Clone() => new()
    {
        MasterEnable = MasterEnable,
        Activation = Activation.Clone(),
        TransportParams = TransportParams.Select(p => p.Clone()).ToList()
    };
}

public class NmosStreamSnapshot
{
    public string HostIp { get; set; } = "127.0.0.1";
    public string HostIpB { get; set; } = "127.0.0.1";
    public int HttpPort { get; set; } = 8081;
    public string NodeLabel { get; set; } = "Win2110 Out";
    public string NicName { get; set; } = "Ethernet";
    public string NicNameB { get; set; } = "Ethernet 2";
    public string NicMac { get; set; } = "";
    public string SessionName { get; set; } = "Win2110 Output";
    public int Ttl { get; set; } = 64;

    public bool AudioOnly { get; set; } = false;
    public bool St2022_7 { get; set; } = false;
    public bool IpmxEnabled { get; set; } = false;

    // Video (ST 2110-20 / 2110-21)
    public int Width { get; set; } = 1280;
    public int Height { get; set; } = 720;
    public int FpsNum { get; set; } = 60000;
    public int FpsDen { get; set; } = 1001;
    public bool Interlaced { get; set; } = false;
    public bool Psf { get; set; } = false;
    public string Colorimetry { get; set; } = "BT709";
    public string Tcs { get; set; } = "SDR";
    public string TpMode { get; set; } = "2110TPN"; // 2110TPN, 2110TPNL, 2110TPW
    public int Depth { get; set; } = 8;
    public bool IsIp10 { get; set; } = false;
    public string VideoDestIp { get; set; } = "239.20.0.10";
    public int VideoPort { get; set; } = 5004;
    public string VideoDestIpB { get; set; } = "239.20.1.10";
    public int VideoPortB { get; set; } = 5004;
    public int VideoPt { get; set; } = 96;

    // Audio (ST 2110-30 Levels A / B / C)
    public bool AudioEnabled { get; set; } = true;
    public int AudioChannels { get; set; } = 2;
    public double AudioPtimeMs { get; set; } = 1.0;
    public string AudioDestIp { get; set; } = "239.30.0.10";
    public int AudioPort { get; set; } = 5006;
    public string AudioDestIpB { get; set; } = "239.30.1.10";
    public int AudioPortB { get; set; } = 5006;
    public int AudioPt { get; set; } = 97;

    // Ancillary (ST 2110-40 / RFC 8331)
    public bool AncEnabled { get; set; } = false;
    public bool AncTimecode { get; set; } = true;
    public bool AncCaptions { get; set; } = true;
    public bool AncHdrMeta { get; set; } = true;
    public string AncDestIp { get; set; } = "239.40.0.10";
    public int AncPort { get; set; } = 5008;
    public string AncDestIpB { get; set; } = "239.40.1.10";
    public int AncPortB { get; set; } = 5008;
    public int AncPt { get; set; } = 100;

    // PTP v2 / ST 2059
    public bool PtpLocked { get; set; } = false;
    public int PtpDomain { get; set; } = 127;
    public string PtpGmId { get; set; } = "";

    // Live TX state
    public bool IsRunning { get; set; } = false;

    public string ExactFramerateSdp() => FpsDen == 1 ? $"{FpsNum}" : $"{FpsNum}/{FpsDen}";

    public string RefClkLine()
    {
        if (PtpLocked && !string.IsNullOrEmpty(PtpGmId))
            return $"a=ts-refclk:ptp=IEEE1588-2008:{PtpGmId}:{PtpDomain}";
        if (!string.IsNullOrEmpty(NicMac))
            return $"a=ts-refclk:localmac={NicMac}";
        return "a=ts-refclk:local";
    }

    public static bool IsMulticast(string ip)
    {
        if (!System.Net.IPAddress.TryParse(ip, out var addr)) return false;
        byte[] b = addr.GetAddressBytes();
        return b.Length == 4 && b[0] >= 224 && b[0] <= 239;
    }

    private void AppendConn(StringBuilder sb, string dstIp, string srcIp)
    {
        if (IsMulticast(dstIp))
        {
            sb.Append($"c=IN IP4 {dstIp}/{Ttl}\r\n");
            if (srcIp != "127.0.0.1" && srcIp != "0.0.0.0")
                sb.Append($"a=source-filter: incl IN IP4 {dstIp} {srcIp}\r\n");
        }
        else
        {
            sb.Append($"c=IN IP4 {dstIp}\r\n");
        }
    }

    public string BuildVideoSdp()
    {
        string srcA = string.IsNullOrEmpty(HostIp) || HostIp == "0.0.0.0" ? "127.0.0.1" : HostIp;
        string srcB = string.IsNullOrEmpty(HostIpB) || HostIpB == "0.0.0.0" ? srcA : HostIpB;
        var sb = new StringBuilder();
        sb.Append("v=0\r\n");
        sb.Append($"o=- 21100001 21100001 IN IP4 {srcA}\r\n");
        sb.Append($"s={SessionName} Video\r\n");
        sb.Append("t=0 0\r\n");
        if (St2022_7) sb.Append("a=group:DUP VID_A VID_B\r\n");

        void WriteM(string dst, int port, string src, string mid)
        {
            sb.Append($"m=video {port} RTP/AVP {VideoPt}\r\n");
            AppendConn(sb, dst, src);
            string scanFlags = (Interlaced ? "; interlace" : "") + (Psf ? "; segmented" : "");
            if (IsIp10)
            {
                sb.Append($"a=rtpmap:{VideoPt} vnd.blackmagic-design.ip10/90000\r\n");
                sb.Append($"a=fmtp:{VideoPt} sampling=YCbCr-4:2:2; depth=10; width={Width}; height={Height}; exactframerate={ExactFramerateSdp()}{scanFlags}; colorimetry={Colorimetry}; SSN=ST2110-22:2022; TP={TpMode}; scheme=10:8;\r\n");
            }
            else
            {
                sb.Append($"a=rtpmap:{VideoPt} raw/90000\r\n");
                sb.Append($"a=fmtp:{VideoPt} sampling=YCbCr-4:2:2; width={Width}; height={Height}; exactframerate={ExactFramerateSdp()}; depth={Depth}{scanFlags}; TCS={Tcs}; colorimetry={Colorimetry}; PM=2110GPM; SSN=ST2110-20:2017; TP={TpMode};\r\n");
            }
            sb.Append($"{RefClkLine()}\r\n");
            sb.Append("a=mediaclk:direct=0\r\n");
            if (IpmxEnabled) sb.Append($"a=rtcp:{port + 1}\r\n");
            sb.Append($"a=mid:{mid}\r\n");
        }

        WriteM(VideoDestIp, VideoPort, srcA, St2022_7 ? "VID_A" : "VID");
        if (St2022_7) WriteM(VideoDestIpB, VideoPortB, srcB, "VID_B");
        return sb.ToString();
    }

    public string BuildAudioSdp()
    {
        string srcA = string.IsNullOrEmpty(HostIp) || HostIp == "0.0.0.0" ? "127.0.0.1" : HostIp;
        string srcB = string.IsNullOrEmpty(HostIpB) || HostIpB == "0.0.0.0" ? srcA : HostIpB;
        var sb = new StringBuilder();
        sb.Append("v=0\r\n");
        sb.Append($"o=- 21100002 21100002 IN IP4 {srcA}\r\n");
        sb.Append($"s={SessionName} Audio\r\n");
        sb.Append("t=0 0\r\n");
        if (St2022_7) sb.Append("a=group:DUP AUD_A AUD_B\r\n");

        void WriteM(string dst, int port, string src, string mid)
        {
            sb.Append($"m=audio {port} RTP/AVP {AudioPt}\r\n");
            AppendConn(sb, dst, src);
            sb.Append($"a=rtpmap:{AudioPt} L24/48000/{AudioChannels}\r\n");
            if (AudioPtimeMs < 0.5)
            {
                sb.Append("a=ptime:0.125\r\n");
                sb.Append("a=maxptime:0.125\r\n");
            }
            else
            {
                sb.Append("a=ptime:1\r\n");
                sb.Append("a=maxptime:1\r\n");
            }
            sb.Append($"{RefClkLine()}\r\n");
            sb.Append("a=mediaclk:direct=0\r\n");
            if (IpmxEnabled) sb.Append($"a=rtcp:{port + 1}\r\n");
            sb.Append($"a=mid:{mid}\r\n");
        }

        WriteM(AudioDestIp, AudioPort, srcA, St2022_7 ? "AUD_A" : "AUD");
        if (St2022_7) WriteM(AudioDestIpB, AudioPortB, srcB, "AUD_B");
        return sb.ToString();
    }

    public string BuildAncSdp()
    {
        string srcA = string.IsNullOrEmpty(HostIp) || HostIp == "0.0.0.0" ? "127.0.0.1" : HostIp;
        string srcB = string.IsNullOrEmpty(HostIpB) || HostIpB == "0.0.0.0" ? srcA : HostIpB;
        var sb = new StringBuilder();
        sb.Append("v=0\r\n");
        sb.Append($"o=- 21100003 21100003 IN IP4 {srcA}\r\n");
        sb.Append($"s={SessionName} Ancillary\r\n");
        sb.Append("t=0 0\r\n");
        if (St2022_7) sb.Append("a=group:DUP ANC_A ANC_B\r\n");

        string dids = "";
        if (AncTimecode) dids += "DID_SDID={0x60,0x60}; ";
        if (AncCaptions) dids += "DID_SDID={0x61,0x01}; ";
        if (AncHdrMeta) dids += "DID_SDID={0x41,0x01}; DID_SDID={0x51,0x01}; ";

        void WriteM(string dst, int port, string src, string mid)
        {
            sb.Append($"m=video {port} RTP/AVP {AncPt}\r\n");
            AppendConn(sb, dst, src);
            sb.Append($"a=rtpmap:{AncPt} smpte291/90000\r\n");
            sb.Append($"a=fmtp:{AncPt} {dids}SSN=ST2110-40:2018\r\n");
            sb.Append($"{RefClkLine()}\r\n");
            sb.Append("a=mediaclk:direct=0\r\n");
            if (IpmxEnabled) sb.Append($"a=rtcp:{port + 1}\r\n");
            sb.Append($"a=mid:{mid}\r\n");
        }

        WriteM(AncDestIp, AncPort, srcA, St2022_7 ? "ANC_A" : "ANC");
        if (St2022_7) WriteM(AncDestIpB, AncPortB, srcB, "ANC_B");
        return sb.ToString();
    }
}

public static class TaiClock
{
    private static long _lastNs = 0;
    private static readonly object _lock = new();

    public static string NowVersion()
    {
        var utc = DateTimeOffset.UtcNow;
        long totalNs = (utc.ToUnixTimeSeconds() + 37L) * 1_000_000_000L + (utc.Ticks % TimeSpan.TicksPerSecond) * 100L;
        lock (_lock)
        {
            if (totalNs <= _lastNs) totalNs = _lastNs + 1;
            _lastNs = totalNs;
        }
        long sec = totalNs / 1_000_000_000L;
        long ns = totalNs % 1_000_000_000L;
        return $"{sec}:{ns}";
    }
}
