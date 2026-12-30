using System.Net;
using System.Net.Http;
using System.Net.Http.Json;

namespace Win2110Control.Nmos;

public class NmosRegistryClient : IAsyncDisposable
{
    private readonly NmosNodeService _node;
    private readonly HttpClient _http = new() { Timeout = TimeSpan.FromSeconds(4) };
    private CancellationTokenSource? _cts;
    private Task? _loopTask;
    private string _registryBaseUrl = "";
    private bool _dirty = true;

    public event Action<string, string>? OnStatusChanged;
    public event Action<string>? OnLog;

    public bool IsRegistered { get; private set; }
    public string ActiveRegistryUrl => _registryBaseUrl;

    public NmosRegistryClient(NmosNodeService node)
    {
        _node = node;
        _node.OnResourcesChanged += () => _dirty = true;
    }

    public void Start(string registryUrl, bool tryMdns)
    {
        Stop();
        _registryBaseUrl = NormalizeRegistryUrl(registryUrl);
        _dirty = true;
        _cts = new CancellationTokenSource();
        var token = _cts.Token;
        _loopTask = Task.Run(() => RunLoopAsync(tryMdns, token), token);
    }

    public void TriggerReregister() => _dirty = true;

    public void Stop()
    {
        if (_cts == null) return;
        string reg = _registryBaseUrl;
        bool wasReg = IsRegistered;
        _cts.Cancel();
        try { _loopTask?.Wait(1500); } catch { }
        _cts.Dispose();
        _cts = null;
        _loopTask = null;

        if (wasReg && !string.IsNullOrEmpty(reg))
        {
            try
            {
                using var req = new HttpRequestMessage(HttpMethod.Delete, $"{reg}/resource/nodes/{_node.Ids.NodeId}");
                _http.Send(req);
                OnLog?.Invoke($"Unregistered node from {reg}");
            }
            catch { }
        }
        IsRegistered = false;
        OnStatusChanged?.Invoke(_node.IsRunning ? "P2P READY" : "STOPPED", "No active registry");
    }

    private static string NormalizeRegistryUrl(string url)
    {
        string u = (url ?? "").Trim().TrimEnd('/');
        if (string.IsNullOrEmpty(u)) return "";
        if (!u.Contains("/x-nmos/registration/"))
            u += "/x-nmos/registration/v1.3";
        return u;
    }

    private async Task RunLoopAsync(bool tryMdns, CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            if (string.IsNullOrEmpty(_registryBaseUrl) && tryMdns)
            {
                string? discovered = await NmosMdnsService.DiscoverRegistryAsync(_node.ActiveHostIp, ct);
                if (!string.IsNullOrEmpty(discovered))
                {
                    _registryBaseUrl = discovered;
                    OnLog?.Invoke($"mDNS discovered NMOS registry: {discovered}");
                }
            }

            if (string.IsNullOrEmpty(_registryBaseUrl))
            {
                IsRegistered = false;
                OnStatusChanged?.Invoke("P2P READY", "Advertising _nmos-node._tcp.local (mDNS P2P)");
                await DelaySafe(5000, ct);
                continue;
            }

            try
            {
                if (!IsRegistered || _dirty)
                {
                    bool ok = await RegisterAllAsync(_registryBaseUrl, ct);
                    // Fallback to v1.2 if registry returns 404 on v1.3
                    if (!ok && _registryBaseUrl.EndsWith("/v1.3", StringComparison.OrdinalIgnoreCase))
                    {
                        string v12 = _registryBaseUrl[..^5] + "/v1.2";
                        OnLog?.Invoke($"Trying registration fallback: {v12}");
                        if (await RegisterAllAsync(v12, ct))
                        {
                            _registryBaseUrl = v12;
                            ok = true;
                        }
                    }

                    if (ok)
                    {
                        IsRegistered = true;
                        _dirty = false;
                        OnStatusChanged?.Invoke("REGISTERED", _registryBaseUrl);
                        OnLog?.Invoke($"Registered node & senders with {_registryBaseUrl}");
                    }
                    else
                    {
                        IsRegistered = false;
                        OnStatusChanged?.Invoke("REG ERROR", $"Registration failed at {_registryBaseUrl}");
                    }
                }
                else
                {
                    using var resp = await _http.PostAsync($"{_registryBaseUrl}/health/nodes/{_node.Ids.NodeId}", null, ct);
                    if (resp.IsSuccessStatusCode)
                    {
                        OnStatusChanged?.Invoke("REGISTERED", $"Heartbeat OK @ {DateTime.Now:HH:mm:ss}");
                    }
                    else if (resp.StatusCode == HttpStatusCode.NotFound)
                    {
                        OnLog?.Invoke("Registry returned 404 on heartbeat — re-registering...");
                        _dirty = true;
                        IsRegistered = false;
                    }
                    else
                    {
                        OnStatusChanged?.Invoke("REG ERROR", $"Heartbeat HTTP {(int)resp.StatusCode}");
                        IsRegistered = false;
                    }
                }
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested) { break; }
            catch (Exception ex)
            {
                IsRegistered = false;
                OnStatusChanged?.Invoke("REG ERROR", ex.Message);
            }

            await DelaySafe(5000, ct);
        }
    }

    private async Task<bool> RegisterAllAsync(string reg, CancellationToken ct)
    {
        var items = _node.GetAllRegistrationItems();
        foreach (var (type, data) in items)
        {
            var payload = new { type, data };
            using var resp = await _http.PostAsJsonAsync($"{reg}/resource", payload, ct);
            if (!resp.IsSuccessStatusCode)
            {
                string body = await resp.Content.ReadAsStringAsync(ct);
                OnLog?.Invoke($"Registry rejected {type} ({(int)resp.StatusCode}): {body}");
                return false;
            }
        }
        return true;
    }

    private static async Task DelaySafe(int ms, CancellationToken ct)
    {
        try { await Task.Delay(ms, ct); } catch (OperationCanceledException) { }
    }

    public ValueTask DisposeAsync()
    {
        Stop();
        _http.Dispose();
        return ValueTask.CompletedTask;
    }
}
