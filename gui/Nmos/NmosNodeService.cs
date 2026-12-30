using System.Net;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.Logging;

namespace Win2110Control.Nmos;

public record NmosPatchEvent(
    string Role, // "video", "audio", "anc"
    bool MasterEnable,
    string DestinationIp,
    int DestinationPort,
    bool RtpEnabled,
    string? DestinationIpB = null,
    int? DestinationPortB = null
);

// Embedded AMWA NMOS IS-04 v1.3.2 Node API + IS-05 v1.1.2 Connection API
// Includes:
//   - BCP-002-01 Natural Grouping (urn:x-nmos:tag:grouphint/v1.0)
//   - BCP-004-01 compliant capabilities metadata
//   - ST 2022-7 dual-leg transport_params[0..1]
//   - Video (ST 2110-20), Audio (ST 2110-30), Ancillary (ST 2110-40)
//   - Audio-only mode support
public class NmosNodeService : IAsyncDisposable
{
    public NmosPersistentIds Ids { get; }
    private readonly object _lock = new();
    private WebApplication? _app;
    private readonly NmosMdnsService _mdns = new();

    private NmosStreamSnapshot _snapshot = new();
    private NmosConnectionState _videoStaged = new();
    private NmosConnectionState _videoActive = new();
    private NmosConnectionState _audioStaged = new();
    private NmosConnectionState _audioActive = new();
    private NmosConnectionState _ancStaged = new();
    private NmosConnectionState _ancActive = new();
    private Dictionary<string, (string? Input, int ChannelIndex)> _is08Map = new();

    private string _verNode = TaiClock.NowVersion();
    private string _verDevice = TaiClock.NowVersion();
    private string _verVSource = TaiClock.NowVersion();
    private string _verVFlow = TaiClock.NowVersion();
    private string _verVSender = TaiClock.NowVersion();
    private string _verASource = TaiClock.NowVersion();
    private string _verAFlow = TaiClock.NowVersion();
    private string _verASender = TaiClock.NowVersion();
    private string _verAncSource = TaiClock.NowVersion();
    private string _verAncFlow = TaiClock.NowVersion();
    private string _verAncSender = TaiClock.NowVersion();

    public event Action<NmosPatchEvent>? OnSenderActivated;
    public event Action<string>? OnChannelMapChanged;
    public event Action<string>? OnLog;
    public event Action? OnResourcesChanged;

    public bool IsRunning => _app != null;
    public int ListeningPort { get; private set; }
    public string ActiveHostIp { get { lock (_lock) return BaseHost(); } }

    public NmosNodeService(NmosPersistentIds ids)
    {
        Ids = ids;
        _mdns.OnLog += msg => OnLog?.Invoke(msg);
    }

    public void UpdateSnapshot(NmosStreamSnapshot snap, bool notifyRegistry = true)
    {
        lock (_lock)
        {
            _snapshot = snap;
            string srcA = (string.IsNullOrEmpty(snap.HostIp) || snap.HostIp == "0.0.0.0") ? "127.0.0.1" : snap.HostIp;
            string srcB = (string.IsNullOrEmpty(snap.HostIpB) || snap.HostIpB == "0.0.0.0") ? srcA : snap.HostIpB;

            List<NmosTransportParams> MakeLegs(string dstA, int portA, string dstB, int portB, bool rtpOn)
            {
                var legs = new List<NmosTransportParams>
                {
                    new() { SourceIp = srcA, DestinationIp = dstA, SourcePort = 0, DestinationPort = portA, RtpEnabled = rtpOn }
                };
                if (snap.St2022_7)
                {
                    legs.Add(new() { SourceIp = srcB, DestinationIp = dstB, SourcePort = 0, DestinationPort = portB, RtpEnabled = rtpOn });
                }
                return legs;
            }

            bool vidOn = snap.IsRunning && !snap.AudioOnly;
            _videoActive.MasterEnable = vidOn;
            _videoActive.TransportParams = MakeLegs(snap.VideoDestIp, snap.VideoPort, snap.VideoDestIpB, snap.VideoPortB, vidOn);
            _videoStaged.MasterEnable = vidOn;
            _videoStaged.TransportParams = [.. _videoActive.TransportParams.Select(p => p.Clone())];

            bool audOn = snap.IsRunning && snap.AudioEnabled;
            _audioActive.MasterEnable = audOn;
            _audioActive.TransportParams = MakeLegs(snap.AudioDestIp, snap.AudioPort, snap.AudioDestIpB, snap.AudioPortB, audOn);
            _audioStaged.MasterEnable = audOn;
            _audioStaged.TransportParams = [.. _audioActive.TransportParams.Select(p => p.Clone())];

            bool ancOn = snap.IsRunning && !snap.AudioOnly && snap.AncEnabled;
            _ancActive.MasterEnable = ancOn;
            _ancActive.TransportParams = MakeLegs(snap.AncDestIp, snap.AncPort, snap.AncDestIpB, snap.AncPortB, ancOn);
            _ancStaged.MasterEnable = ancOn;
            _ancStaged.TransportParams = [.. _ancActive.TransportParams.Select(p => p.Clone())];

            // Keep IS-08 audio channel map aligned with AudioChannels
            var newMap = new Dictionary<string, (string? Input, int ChannelIndex)>();
            for (int ch = 0; ch < snap.AudioChannels; ch++)
            {
                string key = ch.ToString();
                newMap[key] = _is08Map.TryGetValue(key, out var existing) && existing.ChannelIndex < snap.AudioChannels
                    ? existing
                    : ("in0", ch);
            }
            _is08Map = newMap;

            BumpAllVersions();
        }

        if (notifyRegistry && IsRunning)
        {
            _mdns.BumpVersionAndAnnounce();
            OnResourcesChanged?.Invoke();
        }
    }

    private void BumpAllVersions()
    {
        _verNode = TaiClock.NowVersion();
        _verDevice = TaiClock.NowVersion();
        _verVSource = TaiClock.NowVersion();
        _verVFlow = TaiClock.NowVersion();
        _verVSender = TaiClock.NowVersion();
        _verASource = TaiClock.NowVersion();
        _verAFlow = TaiClock.NowVersion();
        _verASender = TaiClock.NowVersion();
        _verAncSource = TaiClock.NowVersion();
        _verAncFlow = TaiClock.NowVersion();
        _verAncSender = TaiClock.NowVersion();
    }

    public async Task StartAsync(int port, NmosStreamSnapshot initialSnapshot, bool enableMdnsAdvertise = true)
    {
        await StopAsync();
        UpdateSnapshot(initialSnapshot, notifyRegistry: false);

        var builder = WebApplication.CreateBuilder();
        builder.Logging.ClearProviders();
        builder.WebHost.UseKestrel(options => options.Listen(IPAddress.Any, port));

        var app = builder.Build();

        app.Use(async (ctx, next) =>
        {
            ctx.Response.Headers["Access-Control-Allow-Origin"] = "*";
            ctx.Response.Headers["Access-Control-Allow-Methods"] = "GET, PATCH, POST, DELETE, OPTIONS";
            ctx.Response.Headers["Access-Control-Allow-Headers"] = "Content-Type";
            if (HttpMethods.IsOptions(ctx.Request.Method))
            {
                ctx.Response.StatusCode = 204;
                return;
            }
            try { await next(); }
            catch (Exception ex)
            {
                OnLog?.Invoke($"HTTP 500 on {ctx.Request.Path}: {ex.Message}");
                if (!ctx.Response.HasStarted)
                {
                    ctx.Response.StatusCode = 500;
                    ctx.Response.ContentType = "text/plain";
                    await ctx.Response.WriteAsync(ex.Message);
                }
            }
        });

        // Root & Version Discovery (IS-04 v1.3.2 & v1.2, IS-05 v1.1.2, IS-08 v1.0)
        app.MapGet("/x-nmos", () => Results.Json(new[] { "node/", "connection/", "channelmapping/" }));
        app.MapGet("/x-nmos/node", () => Results.Json(new[] { "v1.2/", "v1.3/" }));
        app.MapGet("/x-nmos/connection", () => Results.Json(new[] { "v1.0/", "v1.1/" }));
        app.MapGet("/x-nmos/channelmapping", () => Results.Json(new[] { "v1.0/" }));

        void MapNodeVersion(string verPrefix)
        {
            app.MapGet(verPrefix, () => Results.Json(new[] { "self/", "devices/", "sources/", "flows/", "senders/", "receivers/" }));
            app.MapGet($"{verPrefix}/self", () => Results.Json(BuildNodeObject()));
            app.MapGet($"{verPrefix}/devices", () => Results.Json(new[] { BuildDeviceObject() }));
            app.MapGet($"{verPrefix}/devices/{{id}}", (string id) =>
                string.Equals(id, Ids.DeviceId, StringComparison.OrdinalIgnoreCase)
                    ? Results.Json(BuildDeviceObject())
                    : Results.NotFound(new { code = 404, error = "Device not found" }));
            app.MapGet($"{verPrefix}/sources", () => Results.Json(BuildSourcesArray()));
            app.MapGet($"{verPrefix}/sources/{{id}}", (string id) =>
            {
                var obj = FindSource(id);
                return obj != null ? Results.Json(obj) : Results.NotFound(new { code = 404, error = "Source not found" });
            });
            app.MapGet($"{verPrefix}/flows", () => Results.Json(BuildFlowsArray()));
            app.MapGet($"{verPrefix}/flows/{{id}}", (string id) =>
            {
                var obj = FindFlow(id);
                return obj != null ? Results.Json(obj) : Results.NotFound(new { code = 404, error = "Flow not found" });
            });
            app.MapGet($"{verPrefix}/senders", () => Results.Json(BuildSendersArray()));
            app.MapGet($"{verPrefix}/senders/{{id}}", (string id) =>
            {
                var obj = FindSender(id);
                return obj != null ? Results.Json(obj) : Results.NotFound(new { code = 404, error = "Sender not found" });
            });
            app.MapGet($"{verPrefix}/receivers", () => Results.Json(Array.Empty<object>()));
        }

        MapNodeVersion("/x-nmos/node/v1.3");
        MapNodeVersion("/x-nmos/node/v1.2");

        void MapConnVersion(string verPrefix)
        {
            app.MapGet(verPrefix, () => Results.Json(new[] { "single/" }));
            app.MapGet($"{verPrefix}/single", () => Results.Json(new[] { "senders/", "receivers/" }));
            app.MapGet($"{verPrefix}/single/senders", () => Results.Json(ActiveSenderIds().Select(i => $"{i}/").ToArray()));
            app.MapGet($"{verPrefix}/single/receivers", () => Results.Json(Array.Empty<string>()));

            app.MapGet($"{verPrefix}/single/senders/{{id}}", (string id) =>
                SenderRole(id) != null
                    ? Results.Json(new[] { "constraints/", "staged/", "active/", "transportfile/", "transporttype/" })
                    : Results.NotFound(new { code = 404, error = "Sender not found" }));

            app.MapGet($"{verPrefix}/single/senders/{{id}}/transporttype", (string id) =>
            {
                string? role = SenderRole(id);
                if (role == null) return Results.NotFound(new { code = 404, error = "Sender not found" });
                lock (_lock)
                {
                    string ip = role == "video" ? _snapshot.VideoDestIp : (role == "anc" ? _snapshot.AncDestIp : _snapshot.AudioDestIp);
                    return Results.Json(NmosStreamSnapshot.IsMulticast(ip) ? "urn:x-nmos:transport:rtp.mcast" : "urn:x-nmos:transport:rtp.ucast");
                }
            });

            app.MapGet($"{verPrefix}/single/senders/{{id}}/transportfile", (string id) =>
            {
                string? role = SenderRole(id);
                if (role == null) return Results.NotFound(new { code = 404, error = "Sender not found" });
                string sdp;
                lock (_lock)
                {
                    sdp = role == "video" ? _snapshot.BuildVideoSdp()
                        : (role == "anc" ? _snapshot.BuildAncSdp() : _snapshot.BuildAudioSdp());
                }
                return Results.Text(sdp, "application/sdp");
            });

            app.MapGet($"{verPrefix}/single/senders/{{id}}/constraints", (string id) =>
            {
                if (SenderRole(id) == null) return Results.NotFound(new { code = 404, error = "Sender not found" });
                int legs;
                lock (_lock) { legs = _snapshot.St2022_7 ? 2 : 1; }
                var arr = Enumerable.Range(0, legs).Select(_ => new Dictionary<string, object>
                {
                    ["source_ip"] = new { },
                    ["destination_ip"] = new { },
                    ["source_port"] = new { minimum = 0, maximum = 65535 },
                    ["destination_port"] = new { minimum = 1, maximum = 65535 },
                    ["rtp_enabled"] = new { }
                }).ToArray();
                return Results.Json(arr);
            });

            app.MapGet($"{verPrefix}/single/senders/{{id}}/staged", (string id) =>
            {
                string? role = SenderRole(id);
                if (role == null) return Results.NotFound(new { code = 404, error = "Sender not found" });
                lock (_lock) { return Results.Json(GetState(role, staged: true).Clone()); }
            });

            app.MapGet($"{verPrefix}/single/senders/{{id}}/active", (string id) =>
            {
                string? role = SenderRole(id);
                if (role == null) return Results.NotFound(new { code = 404, error = "Sender not found" });
                lock (_lock) { return Results.Json(GetState(role, staged: false).Clone()); }
            });

            app.MapPatch($"{verPrefix}/single/senders/{{id}}/staged", async (string id, HttpContext ctx) =>
            {
                string? role = SenderRole(id);
                if (role == null) return Results.NotFound(new { code = 404, error = "Sender not found" });

                JsonObject? patch;
                try { patch = await JsonSerializer.DeserializeAsync<JsonObject>(ctx.Request.Body); }
                catch { return Results.BadRequest(new { code = 400, error = "Invalid JSON payload" }); }
                if (patch == null) return Results.BadRequest(new { code = 400, error = "Empty JSON payload" });

                NmosConnectionState responseState;
                NmosPatchEvent? activateEvent = null;

                lock (_lock)
                {
                    var staged = GetState(role, staged: true);
                    var active = GetState(role, staged: false);

                    if (patch.TryGetPropertyValue("master_enable", out var meNode) && meNode != null)
                        staged.MasterEnable = meNode.GetValue<bool>();

                    if (patch.TryGetPropertyValue("transport_params", out var tpNode) && tpNode is JsonArray arr)
                    {
                        for (int i = 0; i < Math.Min(arr.Count, staged.TransportParams.Count); i++)
                        {
                            if (arr[i] is not JsonObject tp) continue;
                            var p = staged.TransportParams[i];
                            if (tp.TryGetPropertyValue("destination_ip", out var dip) && dip != null)
                            {
                                var val = dip.GetValue<string>();
                                if (!IPAddress.TryParse(val, out _))
                                    return Results.BadRequest(new { code = 400, error = $"Invalid destination_ip: {val}" });
                                p.DestinationIp = val;
                            }
                            if (tp.TryGetPropertyValue("destination_port", out var dport) && dport != null)
                            {
                                int val = dport.GetValue<int>();
                                if (val < 1 || val > 65535)
                                    return Results.BadRequest(new { code = 400, error = $"Invalid destination_port: {val}" });
                                p.DestinationPort = val;
                            }
                            if (tp.TryGetPropertyValue("rtp_enabled", out var re) && re != null)
                                p.RtpEnabled = re.GetValue<bool>();
                        }
                    }

                    string? mode = null;
                    if (patch.TryGetPropertyValue("activation", out var actNode) && actNode is JsonObject actObj &&
                        actObj.TryGetPropertyValue("mode", out var mNode) && mNode != null)
                    {
                        mode = mNode.GetValue<string>();
                    }

                    if (mode == "activate_immediate")
                    {
                        string nowTai = TaiClock.NowVersion();
                        staged.Activation = new NmosActivation { Mode = "activate_immediate", ActivationTime = nowTai };
                        active.MasterEnable = staged.MasterEnable;
                        active.Activation = staged.Activation.Clone();
                        active.TransportParams = [.. staged.TransportParams.Select(x => x.Clone())];

                        responseState = staged.Clone();
                        staged.Activation = new NmosActivation();

                        var p0 = active.TransportParams[0];
                        var p1 = active.TransportParams.Count > 1 ? active.TransportParams[1] : null;
                        if (role == "video")
                        {
                            _snapshot.VideoDestIp = p0.DestinationIp;
                            _snapshot.VideoPort = p0.DestinationPort;
                            if (p1 != null) { _snapshot.VideoDestIpB = p1.DestinationIp; _snapshot.VideoPortB = p1.DestinationPort; }
                            _verVSender = TaiClock.NowVersion();
                        }
                        else if (role == "audio")
                        {
                            _snapshot.AudioDestIp = p0.DestinationIp;
                            _snapshot.AudioPort = p0.DestinationPort;
                            if (p1 != null) { _snapshot.AudioDestIpB = p1.DestinationIp; _snapshot.AudioPortB = p1.DestinationPort; }
                            _snapshot.AudioEnabled = active.MasterEnable;
                            _verASender = TaiClock.NowVersion();
                        }
                        else
                        {
                            _snapshot.AncDestIp = p0.DestinationIp;
                            _snapshot.AncPort = p0.DestinationPort;
                            if (p1 != null) { _snapshot.AncDestIpB = p1.DestinationIp; _snapshot.AncPortB = p1.DestinationPort; }
                            _snapshot.AncEnabled = active.MasterEnable;
                            _verAncSender = TaiClock.NowVersion();
                        }

                        activateEvent = new NmosPatchEvent(role, active.MasterEnable, p0.DestinationIp, p0.DestinationPort, p0.RtpEnabled,
                            p1?.DestinationIp, p1?.DestinationPort);
                    }
                    else
                    {
                        responseState = staged.Clone();
                    }
                }

                if (activateEvent != null)
                {
                    OnLog?.Invoke($"IS-05 activate ({role}): enable={activateEvent.MasterEnable}, dst={activateEvent.DestinationIp}:{activateEvent.DestinationPort}");
                    OnSenderActivated?.Invoke(activateEvent);
                    _mdns.BumpVersionAndAnnounce();
                    OnResourcesChanged?.Invoke();
                }

                return Results.Json(responseState);
            });
        }

        MapConnVersion("/x-nmos/connection/v1.1");
        MapConnVersion("/x-nmos/connection/v1.0");

        // IS-08 v1.0 Audio Channel Mapping API (IPMX / VSF TR-10-8 compatible)
        app.MapGet("/x-nmos/channelmapping/v1.0", () => Results.Json(new[] { "io/", "inputs/", "outputs/", "map/" }));

        object BuildIs08Input()
        {
            lock (_lock)
            {
                var channels = Enumerable.Range(0, _snapshot.AudioChannels)
                    .Select(i => new { label = $"Ch{i + 1}" }).ToArray();
                return new
                {
                    properties = new { name = "in0", description = "Win2110 Audio Input Bus" },
                    parent = new { type = "source", id = Ids.AudioSourceId },
                    channels,
                    caps = new { reordering = true, block_size = 1 }
                };
            }
        }

        object BuildIs08Output()
        {
            lock (_lock)
            {
                var channels = Enumerable.Range(0, _snapshot.AudioChannels)
                    .Select(i => new { label = $"Ch{i + 1}" }).ToArray();
                return new
                {
                    properties = new { name = "out0", description = "ST 2110-30 Audio Output" },
                    sourceid = Ids.AudioSourceId,
                    channels,
                    caps = new { routable_inputs = new[] { "in0" } }
                };
            }
        }

        object BuildIs08ActiveMap()
        {
            lock (_lock)
            {
                var outMap = new Dictionary<string, object>();
                for (int i = 0; i < _snapshot.AudioChannels; i++)
                {
                    string key = i.ToString();
                    var entry = _is08Map.TryGetValue(key, out var e) ? e : (Input: (string?)"in0", ChannelIndex: i);
                    outMap[key] = new { input = entry.Input, channel_index = entry.ChannelIndex };
                }
                return new
                {
                    activation = new { mode = (string?)null, requested_time = (string?)null, activation_time = TaiClock.NowVersion() },
                    map = new Dictionary<string, object> { ["out0"] = outMap }
                };
            }
        }

        app.MapGet("/x-nmos/channelmapping/v1.0/io", () => Results.Json(new
        {
            inputs = new Dictionary<string, object> { ["in0"] = BuildIs08Input() },
            outputs = new Dictionary<string, object> { ["out0"] = BuildIs08Output() }
        }));
        app.MapGet("/x-nmos/channelmapping/v1.0/inputs", () => Results.Json(new[] { "in0/" }));
        app.MapGet("/x-nmos/channelmapping/v1.0/inputs/{id}", (string id) =>
            string.Equals(id, "in0", StringComparison.OrdinalIgnoreCase)
                ? Results.Json(BuildIs08Input())
                : Results.NotFound(new { code = 404, error = "Input not found" }));
        app.MapGet("/x-nmos/channelmapping/v1.0/outputs", () => Results.Json(new[] { "out0/" }));
        app.MapGet("/x-nmos/channelmapping/v1.0/outputs/{id}", (string id) =>
            string.Equals(id, "out0", StringComparison.OrdinalIgnoreCase)
                ? Results.Json(BuildIs08Output())
                : Results.NotFound(new { code = 404, error = "Output not found" }));
        app.MapGet("/x-nmos/channelmapping/v1.0/map", () => Results.Json(new[] { "active/", "activations/" }));
        app.MapGet("/x-nmos/channelmapping/v1.0/map/active", () => Results.Json(BuildIs08ActiveMap()));
        app.MapGet("/x-nmos/channelmapping/v1.0/map/activations", () => Results.Json(new { }));
        app.MapPost("/x-nmos/channelmapping/v1.0/map/activations", async (HttpContext ctx) =>
        {
            JsonObject? req;
            try { req = await JsonSerializer.DeserializeAsync<JsonObject>(ctx.Request.Body); }
            catch { return Results.BadRequest(new { code = 400, error = "Invalid JSON payload" }); }
            if (req == null) return Results.BadRequest(new { code = 400, error = "Empty JSON payload" });

            string mapCsv;
            lock (_lock)
            {
                if (req.TryGetPropertyValue("action", out var actionNode) && actionNode is JsonObject actionObj &&
                    actionObj.TryGetPropertyValue("out0", out var outNode) && outNode is JsonObject outMap)
                {
                    foreach (var kv in outMap)
                    {
                        if (!int.TryParse(kv.Key, out int dstCh) || dstCh < 0 || dstCh >= _snapshot.AudioChannels) continue;
                        if (kv.Value is not JsonObject entry) continue;
                        string? inp = entry.TryGetPropertyValue("input", out var inNode) && inNode != null
                            ? inNode.GetValue<string>()
                            : null;
                        int srcCh = entry.TryGetPropertyValue("channel_index", out var ciNode) && ciNode != null
                            ? ciNode.GetValue<int>()
                            : dstCh;
                        _is08Map[kv.Key] = (inp, Math.Clamp(srcCh, 0, _snapshot.AudioChannels - 1));
                    }
                }
                var csvList = new List<string>(_snapshot.AudioChannels);
                for (int i = 0; i < _snapshot.AudioChannels; i++)
                {
                    string key = i.ToString();
                    if (_is08Map.TryGetValue(key, out var e) && e.Input != null) csvList.Add(e.ChannelIndex.ToString());
                    else csvList.Add("-1");
                }
                mapCsv = string.Join(",", csvList);
            }
            string actId = Guid.NewGuid().ToString();
            OnLog?.Invoke($"IS-08 channel map updated ({mapCsv}, activation {actId})");
            OnChannelMapChanged?.Invoke(mapCsv);
            return Results.Json(new
            {
                activation_id = actId,
                activation = new { mode = "activate_immediate", activation_time = TaiClock.NowVersion() },
                action = req["action"]
            });
        });

        await app.StartAsync();
        _app = app;
        ListeningPort = port;

        OnLog?.Invoke($"NMOS Node (IS-04 v1.3.2 / IS-05 v1.1.2 / BCP-002-01) listening on http://{ActiveHostIp}:{port}/x-nmos/node/v1.3/");
        if (enableMdnsAdvertise)
        {
            _mdns.StartAdvertising(ActiveHostIp, port, initialSnapshot.NodeLabel);
        }
    }

    public async Task StopAsync()
    {
        _mdns.Stop();
        if (_app != null)
        {
            try
            {
                await _app.StopAsync();
                await _app.DisposeAsync();
            }
            catch { }
            _app = null;
            OnLog?.Invoke("NMOS Node server stopped.");
        }
    }

    private string BaseHost() =>
        string.IsNullOrEmpty(_snapshot.HostIp) || _snapshot.HostIp == "0.0.0.0" ? "127.0.0.1" : _snapshot.HostIp;

    private string? SenderRole(string id)
    {
        if (string.Equals(id, Ids.VideoSenderId, StringComparison.OrdinalIgnoreCase)) return "video";
        if (string.Equals(id, Ids.AudioSenderId, StringComparison.OrdinalIgnoreCase)) return "audio";
        if (string.Equals(id, Ids.AncSenderId, StringComparison.OrdinalIgnoreCase)) return "anc";
        return null;
    }

    private NmosConnectionState GetState(string role, bool staged) => role switch
    {
        "video" => staged ? _videoStaged : _videoActive,
        "anc"   => staged ? _ancStaged   : _ancActive,
        _       => staged ? _audioStaged : _audioActive
    };

    private List<string> ActiveSenderIds()
    {
        lock (_lock)
        {
            var list = new List<string>();
            if (!_snapshot.AudioOnly) list.Add(Ids.VideoSenderId);
            if (_snapshot.AudioEnabled) list.Add(Ids.AudioSenderId);
            if (!_snapshot.AudioOnly && _snapshot.AncEnabled) list.Add(Ids.AncSenderId);
            return list;
        }
    }

    private object? FindSource(string id)
    {
        if (string.Equals(id, Ids.VideoSourceId, StringComparison.OrdinalIgnoreCase)) return BuildVideoSourceObject();
        if (string.Equals(id, Ids.AudioSourceId, StringComparison.OrdinalIgnoreCase)) return BuildAudioSourceObject();
        if (string.Equals(id, Ids.AncSourceId, StringComparison.OrdinalIgnoreCase)) return BuildAncSourceObject();
        return null;
    }

    private object? FindFlow(string id)
    {
        if (string.Equals(id, Ids.VideoFlowId, StringComparison.OrdinalIgnoreCase)) return BuildVideoFlowObject();
        if (string.Equals(id, Ids.AudioFlowId, StringComparison.OrdinalIgnoreCase)) return BuildAudioFlowObject();
        if (string.Equals(id, Ids.AncFlowId, StringComparison.OrdinalIgnoreCase)) return BuildAncFlowObject();
        return null;
    }

    private object? FindSender(string id)
    {
        if (string.Equals(id, Ids.VideoSenderId, StringComparison.OrdinalIgnoreCase)) return BuildVideoSenderObject();
        if (string.Equals(id, Ids.AudioSenderId, StringComparison.OrdinalIgnoreCase)) return BuildAudioSenderObject();
        if (string.Equals(id, Ids.AncSenderId, StringComparison.OrdinalIgnoreCase)) return BuildAncSenderObject();
        return null;
    }

    public object BuildNodeObject()
    {
        lock (_lock)
        {
            string host = BaseHost();
            int port = ListeningPort > 0 ? ListeningPort : _snapshot.HttpPort;

            object[] clocks = (_snapshot.PtpLocked && !string.IsNullOrEmpty(_snapshot.PtpGmId))
                ? [new { name = "clk0", @ref_type = "ptp", version = "IEEE1588-2008", gmid = _snapshot.PtpGmId.ToLowerInvariant(), traceable = true, locked = true }]
                : [new { name = "clk0", @ref_type = "internal" }];

            var interfaces = new List<object>
            {
                new
                {
                    name = string.IsNullOrEmpty(_snapshot.NicName) ? "eth0" : _snapshot.NicName,
                    chassis_id = string.IsNullOrEmpty(_snapshot.NicMac) ? "00-00-00-00-00-00" : _snapshot.NicMac,
                    port_id = string.IsNullOrEmpty(_snapshot.NicMac) ? "00-00-00-00-00-00" : _snapshot.NicMac
                }
            };
            if (_snapshot.St2022_7 && !string.IsNullOrEmpty(_snapshot.NicNameB) && _snapshot.NicNameB != _snapshot.NicName)
            {
                interfaces.Add(new
                {
                    name = _snapshot.NicNameB,
                    chassis_id = string.IsNullOrEmpty(_snapshot.NicMac) ? "00-00-00-00-00-01" : _snapshot.NicMac,
                    port_id = "00-00-00-00-00-01"
                });
            }

            return new
            {
                id = Ids.NodeId,
                version = _verNode,
                label = _snapshot.NodeLabel,
                description = _snapshot.IpmxEnabled
                    ? "Win2110 Out — SMPTE ST 2110 / IPMX (VSF TR-10) Software Output"
                    : "Win2110 Out — Software SMPTE ST 2110 Output Device",
                tags = new { },
                href = $"http://{host}:{port}/",
                hostname = Environment.MachineName,
                api = new
                {
                    versions = new[] { "v1.2", "v1.3" },
                    endpoints = new[] { new { host, port, protocol = "http" } }
                },
                caps = new { },
                services = Array.Empty<object>(),
                clocks,
                interfaces
            };
        }
    }

    public object BuildDeviceObject()
    {
        lock (_lock)
        {
            string host = BaseHost();
            int port = ListeningPort > 0 ? ListeningPort : _snapshot.HttpPort;
            var senders = ActiveSenderIds();
            return new
            {
                id = Ids.DeviceId,
                version = _verDevice,
                label = $"{_snapshot.NodeLabel} Device",
                description = _snapshot.AudioOnly ? "Virtual ST 2110-30 Audio-Only Output" : "Virtual ST 2110 Output Card",
                tags = new { },
                type = "urn:x-nmos:device:generic",
                node_id = Ids.NodeId,
                senders,
                receivers = Array.Empty<string>(),
                controls = new[]
                {
                    new { href = $"http://{host}:{port}/x-nmos/connection/v1.1/", type = "urn:x-nmos:control:sr-ctrl/v1.1" },
                    new { href = $"http://{host}:{port}/x-nmos/channelmapping/v1.0/", type = "urn:x-nmos:control:cm-ctrl/v1.0" }
                }
            };
        }
    }

    public object BuildVideoSourceObject()
    {
        lock (_lock)
        {
            return new
            {
                id = Ids.VideoSourceId,
                version = _verVSource,
                label = $"{_snapshot.NodeLabel} Video Source",
                description = _snapshot.IsIp10
                    ? "ST 2110-22 Blackmagic IP10 10:8 Video Source"
                    : "ST 2110-20 Uncompressed Video Source",
                tags = new Dictionary<string, string[]> { ["urn:x-nmos:tag:grouphint/v1.0"] = [$"{_snapshot.NodeLabel}:video"] },
                format = "urn:x-nmos:format:video",
                caps = new { },
                device_id = Ids.DeviceId,
                parents = Array.Empty<string>(),
                clock_name = "clk0",
                grain_rate = new { numerator = _snapshot.FpsNum, denominator = _snapshot.FpsDen }
            };
        }
    }

    public object BuildAudioSourceObject()
    {
        lock (_lock)
        {
            var channels = Enumerable.Range(1, _snapshot.AudioChannels).Select(i => new { label = $"Ch{i}" }).ToArray();
            return new
            {
                id = Ids.AudioSourceId,
                version = _verASource,
                label = $"{_snapshot.NodeLabel} Audio Source",
                description = "ST 2110-30 L24 PCM Audio Source",
                tags = new Dictionary<string, string[]> { ["urn:x-nmos:tag:grouphint/v1.0"] = [$"{_snapshot.NodeLabel}:audio"] },
                format = "urn:x-nmos:format:audio",
                caps = new { },
                device_id = Ids.DeviceId,
                parents = Array.Empty<string>(),
                clock_name = "clk0",
                grain_rate = new { numerator = 48000, denominator = 1 },
                channels
            };
        }
    }

    public object BuildAncSourceObject()
    {
        lock (_lock)
        {
            return new
            {
                id = Ids.AncSourceId,
                version = _verAncSource,
                label = $"{_snapshot.NodeLabel} Ancillary Source",
                description = "ST 2110-40 Ancillary Data (RP 188 / CC / HDR)",
                tags = new Dictionary<string, string[]> { ["urn:x-nmos:tag:grouphint/v1.0"] = [$"{_snapshot.NodeLabel}:anc"] },
                format = "urn:x-nmos:format:data",
                caps = new { },
                device_id = Ids.DeviceId,
                parents = Array.Empty<string>(),
                clock_name = "clk0",
                grain_rate = new { numerator = _snapshot.FpsNum, denominator = _snapshot.FpsDen }
            };
        }
    }

    public object BuildVideoFlowObject()
    {
        lock (_lock)
        {
            string cs = _snapshot.Colorimetry == "BT601-5" ? "BT601-5" : (_snapshot.Colorimetry == "BT2020" ? "BT2020" : "BT709");
            return new
            {
                id = Ids.VideoFlowId,
                version = _verVFlow,
                label = $"{_snapshot.NodeLabel} Video Flow",
                description = _snapshot.IsIp10
                    ? $"{_snapshot.Width}x{_snapshot.Height} YCbCr-4:2:2 10-bit (Blackmagic IP10 10:8)"
                    : $"{_snapshot.Width}x{_snapshot.Height} YCbCr-4:2:2 {_snapshot.Depth}-bit",
                tags = new { },
                format = "urn:x-nmos:format:video",
                media_type = _snapshot.IsIp10 ? "video/vnd.blackmagic-design.ip10" : "video/raw",
                source_id = Ids.VideoSourceId,
                device_id = Ids.DeviceId,
                parents = Array.Empty<string>(),
                grain_rate = new { numerator = _snapshot.FpsNum, denominator = _snapshot.FpsDen },
                frame_width = _snapshot.Width,
                frame_height = _snapshot.Height,
                interlace_mode = _snapshot.Interlaced ? (_snapshot.Psf ? "interlaced_psf" : "interlaced_bff") : "progressive",
                colorspace = cs,
                transfer_characteristic = _snapshot.Tcs,
                components = new[]
                {
                    new { name = "Y", width = _snapshot.Width, height = _snapshot.Height, bit_depth = _snapshot.Depth },
                    new { name = "Cb", width = _snapshot.Width / 2, height = _snapshot.Height, bit_depth = _snapshot.Depth },
                    new { name = "Cr", width = _snapshot.Width / 2, height = _snapshot.Height, bit_depth = _snapshot.Depth },
                }
            };
        }
    }

    public object BuildAudioFlowObject()
    {
        lock (_lock)
        {
            return new
            {
                id = Ids.AudioFlowId,
                version = _verAFlow,
                label = $"{_snapshot.NodeLabel} Audio Flow",
                description = $"L24 / 48kHz / {_snapshot.AudioChannels}ch ({(_snapshot.AudioPtimeMs < 0.5 ? "0.125ms" : "1ms")})",
                tags = new { },
                format = "urn:x-nmos:format:audio",
                media_type = "audio/L24",
                source_id = Ids.AudioSourceId,
                device_id = Ids.DeviceId,
                parents = Array.Empty<string>(),
                sample_rate = new { numerator = 48000, denominator = 1 },
                bit_depth = 24
            };
        }
    }

    public object BuildAncFlowObject()
    {
        lock (_lock)
        {
            return new
            {
                id = Ids.AncFlowId,
                version = _verAncFlow,
                label = $"{_snapshot.NodeLabel} Ancillary Flow",
                description = "ST 2110-40 SMPTE ST 291",
                tags = new { },
                format = "urn:x-nmos:format:data",
                media_type = "video/smpte291",
                source_id = Ids.AncSourceId,
                device_id = Ids.DeviceId,
                parents = Array.Empty<string>(),
                DID_SDID = new[]
                {
                    new { DID = "0x60", SDID = "0x60" },
                    new { DID = "0x61", SDID = "0x01" },
                    new { DID = "0x41", SDID = "0x01" },
                    new { DID = "0x51", SDID = "0x01" }
                }
            };
        }
    }

    private string[] BindingsArray()
    {
        string a = string.IsNullOrEmpty(_snapshot.NicName) ? "eth0" : _snapshot.NicName;
        if (!_snapshot.St2022_7) return [a];
        string b = string.IsNullOrEmpty(_snapshot.NicNameB) ? a : _snapshot.NicNameB;
        return [a, b];
    }

    public object BuildVideoSenderObject()
    {
        lock (_lock)
        {
            string host = BaseHost();
            int port = ListeningPort > 0 ? ListeningPort : _snapshot.HttpPort;
            string transport = NmosStreamSnapshot.IsMulticast(_snapshot.VideoDestIp)
                ? "urn:x-nmos:transport:rtp.mcast"
                : "urn:x-nmos:transport:rtp.ucast";
            return new
            {
                id = Ids.VideoSenderId,
                version = _verVSender,
                label = $"{_snapshot.NodeLabel} Video",
                description = _snapshot.IsIp10
                    ? "ST 2110-22 Blackmagic IP10 10:8 RTP Sender"
                    : "ST 2110-20 Video RTP Sender",
                tags = new Dictionary<string, string[]> { ["urn:x-nmos:tag:grouphint/v1.0"] = [$"{_snapshot.NodeLabel}:video"] },
                flow_id = Ids.VideoFlowId,
                device_id = Ids.DeviceId,
                transport,
                caps = new { },
                manifest_href = $"http://{host}:{port}/x-nmos/connection/v1.1/single/senders/{Ids.VideoSenderId}/transportfile",
                interface_bindings = BindingsArray(),
                subscription = new { receiver_id = (string?)null, active = _videoActive.MasterEnable }
            };
        }
    }

    public object BuildAudioSenderObject()
    {
        lock (_lock)
        {
            string host = BaseHost();
            int port = ListeningPort > 0 ? ListeningPort : _snapshot.HttpPort;
            string transport = NmosStreamSnapshot.IsMulticast(_snapshot.AudioDestIp)
                ? "urn:x-nmos:transport:rtp.mcast"
                : "urn:x-nmos:transport:rtp.ucast";
            return new
            {
                id = Ids.AudioSenderId,
                version = _verASender,
                label = $"{_snapshot.NodeLabel} Audio",
                description = "ST 2110-30 Audio RTP Sender",
                tags = new Dictionary<string, string[]> { ["urn:x-nmos:tag:grouphint/v1.0"] = [$"{_snapshot.NodeLabel}:audio"] },
                flow_id = Ids.AudioFlowId,
                device_id = Ids.DeviceId,
                transport,
                caps = new { },
                manifest_href = $"http://{host}:{port}/x-nmos/connection/v1.1/single/senders/{Ids.AudioSenderId}/transportfile",
                interface_bindings = BindingsArray(),
                subscription = new { receiver_id = (string?)null, active = _audioActive.MasterEnable }
            };
        }
    }

    public object BuildAncSenderObject()
    {
        lock (_lock)
        {
            string host = BaseHost();
            int port = ListeningPort > 0 ? ListeningPort : _snapshot.HttpPort;
            string transport = NmosStreamSnapshot.IsMulticast(_snapshot.AncDestIp)
                ? "urn:x-nmos:transport:rtp.mcast"
                : "urn:x-nmos:transport:rtp.ucast";
            return new
            {
                id = Ids.AncSenderId,
                version = _verAncSender,
                label = $"{_snapshot.NodeLabel} Ancillary",
                description = "ST 2110-40 Ancillary RTP Sender",
                tags = new Dictionary<string, string[]> { ["urn:x-nmos:tag:grouphint/v1.0"] = [$"{_snapshot.NodeLabel}:anc"] },
                flow_id = Ids.AncFlowId,
                device_id = Ids.DeviceId,
                transport,
                caps = new { },
                manifest_href = $"http://{host}:{port}/x-nmos/connection/v1.1/single/senders/{Ids.AncSenderId}/transportfile",
                interface_bindings = BindingsArray(),
                subscription = new { receiver_id = (string?)null, active = _ancActive.MasterEnable }
            };
        }
    }

    public object[] BuildSourcesArray()
    {
        lock (_lock)
        {
            var list = new List<object>();
            if (!_snapshot.AudioOnly) list.Add(BuildVideoSourceObject());
            if (_snapshot.AudioEnabled) list.Add(BuildAudioSourceObject());
            if (!_snapshot.AudioOnly && _snapshot.AncEnabled) list.Add(BuildAncSourceObject());
            return [.. list];
        }
    }

    public object[] BuildFlowsArray()
    {
        lock (_lock)
        {
            var list = new List<object>();
            if (!_snapshot.AudioOnly) list.Add(BuildVideoFlowObject());
            if (_snapshot.AudioEnabled) list.Add(BuildAudioFlowObject());
            if (!_snapshot.AudioOnly && _snapshot.AncEnabled) list.Add(BuildAncFlowObject());
            return [.. list];
        }
    }

    public object[] BuildSendersArray()
    {
        lock (_lock)
        {
            var list = new List<object>();
            if (!_snapshot.AudioOnly) list.Add(BuildVideoSenderObject());
            if (_snapshot.AudioEnabled) list.Add(BuildAudioSenderObject());
            if (!_snapshot.AudioOnly && _snapshot.AncEnabled) list.Add(BuildAncSenderObject());
            return [.. list];
        }
    }

    public List<(string Type, object Data)> GetAllRegistrationItems()
    {
        lock (_lock)
        {
            var items = new List<(string Type, object Data)>
            {
                ("node", BuildNodeObject()),
                ("device", BuildDeviceObject()),
            };
            if (!_snapshot.AudioOnly)
            {
                items.Add(("source", BuildVideoSourceObject()));
                items.Add(("flow", BuildVideoFlowObject()));
                items.Add(("sender", BuildVideoSenderObject()));
            }
            if (_snapshot.AudioEnabled)
            {
                items.Add(("source", BuildAudioSourceObject()));
                items.Add(("flow", BuildAudioFlowObject()));
                items.Add(("sender", BuildAudioSenderObject()));
            }
            if (!_snapshot.AudioOnly && _snapshot.AncEnabled)
            {
                items.Add(("source", BuildAncSourceObject()));
                items.Add(("flow", BuildAncFlowObject()));
                items.Add(("sender", BuildAncSenderObject()));
            }
            return items;
        }
    }

    public async ValueTask DisposeAsync() => await StopAsync();
}
