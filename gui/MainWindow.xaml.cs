using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using Microsoft.Win32;
using Win2110Control.Nmos;

namespace Win2110Control;

public record NicItem(string Name, string Description, string Ip, string Mac, long SpeedMbps)
{
    public override string ToString() =>
        string.IsNullOrEmpty(Ip) || Ip == "0.0.0.0"
            ? "Auto / Default Route (0.0.0.0)"
            : $"{Ip}  ·  {SpeedMbps} Mbps  ·  {Name}";
}

public record MonitorItem(int Index, string Output, string Adapter, int Width, int Height)
{
    public override string ToString() => $"[{Index}] {Output}  ({Width}×{Height}) — {Adapter}";
}

public record FormatPreset(
    string Category,
    string StandardName,
    string DisplayLabel,
    int Width,
    int Height,
    string Fps,
    int FpsNum,
    int FpsDen,
    bool Interlaced,
    bool Psf,
    string Colorimetry)
{
    public double FpsDouble => (double)FpsNum / FpsDen;
    public override string ToString() => DisplayLabel;
}

public partial class MainWindow : Window
{
    private readonly List<FormatPreset> _presets =
    [
        // SD Video Standards
        new("SD",  "525i59.94",    "SD   ·  525i59.94 NTSC  (720×486, BT.601)",       720,  486,  "29.97",  30000, 1001, true,  false, "BT601-5"),
        new("SD",  "625i50",       "SD   ·  625i50 PAL  (720×576, BT.601)",           720,  576,  "25",     25,    1,    true,  false, "BT601-5"),
        // HD 720p
        new("HD",  "720p50",       "HD   ·  720p50  (1280×720)",                      1280, 720,  "50",     50,    1,    false, false, "BT709"),
        new("HD",  "720p59.94",    "HD   ·  720p59.94  (1280×720)",                   1280, 720,  "59.94",  60000, 1001, false, false, "BT709"),
        new("HD",  "720p60",       "HD   ·  720p60  (1280×720)",                      1280, 720,  "60",     60,    1,    false, false, "BT709"),
        // HD 1080i
        new("HD",  "1080i50",      "HD   ·  1080i50  (1920×1080 interlaced)",         1920, 1080, "25",     25,    1,    true,  false, "BT709"),
        new("HD",  "1080i59.94",   "HD   ·  1080i59.94  (1920×1080 interlaced)",      1920, 1080, "29.97",  30000, 1001, true,  false, "BT709"),
        new("HD",  "1080i60",      "HD   ·  1080i60  (1920×1080 interlaced)",         1920, 1080, "30",     30,    1,    true,  false, "BT709"),
        // HD 1080p
        new("HD",  "1080p23.98",   "HD   ·  1080p23.98  (1920×1080)",                 1920, 1080, "23.98",  24000, 1001, false, false, "BT709"),
        new("HD",  "1080p24",      "HD   ·  1080p24  (1920×1080)",                    1920, 1080, "24",     24,    1,    false, false, "BT709"),
        new("HD",  "1080p25",      "HD   ·  1080p25  (1920×1080)",                    1920, 1080, "25",     25,    1,    false, false, "BT709"),
        new("HD",  "1080p29.97",   "HD   ·  1080p29.97  (1920×1080)",                 1920, 1080, "29.97",  30000, 1001, false, false, "BT709"),
        new("HD",  "1080p30",      "HD   ·  1080p30  (1920×1080)",                    1920, 1080, "30",     30,    1,    false, false, "BT709"),
        new("HD",  "1080p47.95",   "HD   ·  1080p47.95  (1920×1080)",                 1920, 1080, "47.95",  48000, 1001, false, false, "BT709"),
        new("HD",  "1080p48",      "HD   ·  1080p48  (1920×1080)",                    1920, 1080, "48",     48,    1,    false, false, "BT709"),
        new("HD",  "1080p50",      "HD   ·  1080p50  (1920×1080)",                    1920, 1080, "50",     50,    1,    false, false, "BT709"),
        new("HD",  "1080p59.94",   "HD   ·  1080p59.94  (1920×1080)",                 1920, 1080, "59.94",  60000, 1001, false, false, "BT709"),
        new("HD",  "1080p60",      "HD   ·  1080p60  (1920×1080)",                    1920, 1080, "60",     60,    1,    false, false, "BT709"),
        // HD 1080PsF
        new("HD",  "1080PsF25",    "HD   ·  1080PsF25  (1920×1080 PsF)",              1920, 1080, "25",     25,    1,    true,  true,  "BT709"),
        new("HD",  "1080PsF29.97", "HD   ·  1080PsF29.97  (1920×1080 PsF)",           1920, 1080, "29.97",  30000, 1001, true,  true,  "BT709"),
        new("HD",  "1080PsF30",    "HD   ·  1080PsF30  (1920×1080 PsF)",              1920, 1080, "30",     30,    1,    true,  true,  "BT709"),
        // Ultra HD (4K)
        new("UHD", "2160p23.98",   "UHD  ·  2160p23.98  (3840×2160)",                 3840, 2160, "23.98",  24000, 1001, false, false, "BT709"),
        new("UHD", "2160p24",      "UHD  ·  2160p24  (3840×2160)",                    3840, 2160, "24",     24,    1,    false, false, "BT709"),
        new("UHD", "2160p25",      "UHD  ·  2160p25  (3840×2160)",                    3840, 2160, "25",     25,    1,    false, false, "BT709"),
        new("UHD", "2160p29.97",   "UHD  ·  2160p29.97  (3840×2160)",                 3840, 2160, "29.97",  30000, 1001, false, false, "BT709"),
        new("UHD", "2160p30",      "UHD  ·  2160p30  (3840×2160)",                    3840, 2160, "30",     30,    1,    false, false, "BT709"),
        new("UHD", "2160p47.95",   "UHD  ·  2160p47.95  (3840×2160)",                 3840, 2160, "47.95",  48000, 1001, false, false, "BT709"),
        new("UHD", "2160p48",      "UHD  ·  2160p48  (3840×2160)",                    3840, 2160, "48",     48,    1,    false, false, "BT709"),
        new("UHD", "2160p50",      "UHD  ·  2160p50  (3840×2160)",                    3840, 2160, "50",     50,    1,    false, false, "BT709"),
        new("UHD", "2160p59.94",   "UHD  ·  2160p59.94  (3840×2160)",                 3840, 2160, "59.94",  60000, 1001, false, false, "BT709"),
        new("UHD", "2160p60",      "UHD  ·  2160p60  (3840×2160)",                    3840, 2160, "60",     60,    1,    false, false, "BT709"),
        // Lab / Low-bandwidth test
        new("LAB", "360p25",       "LAB  ·  360p25 Test  (640×360, low-bw)",          640,  360,  "25",     25,    1,    false, false, "BT709"),
    ];

    private string _enginePath = "";
    private Process? _engineProc;
    private bool _initializing = true;
    private bool _isOutputRunning = false;
    private bool _ptpLocked = false;
    private string _ptpGmId = "";
    private string _activeSdpPath = Path.Combine(AppContext.BaseDirectory, "win2110_out.sdp");

    private readonly NmosPersistentIds _nmosIds;
    private readonly NmosNodeService _nmosNode;
    private readonly NmosRegistryClient _nmosRegistry;

    public MainWindow()
    {
        InitializeComponent();
        _enginePath = LocateEngine();
        EnginePathText.Text = File.Exists(_enginePath)
            ? $"Engine: {_enginePath}"
            : "Engine not found — build engine/win2110_out.exe first";

        _nmosIds = NmosPersistentIds.LoadOrCreate(Path.Combine(AppContext.BaseDirectory, "nmos_ids.json"));
        _nmosNode = new NmosNodeService(_nmosIds);
        _nmosRegistry = new NmosRegistryClient(_nmosNode);

        _nmosNode.OnLog += msg => Dispatcher.BeginInvoke(() => AppendNmosLog(msg));
        _nmosRegistry.OnLog += msg => Dispatcher.BeginInvoke(() => AppendNmosLog(msg));
        _nmosRegistry.OnStatusChanged += (state, detail) => Dispatcher.BeginInvoke(() => UpdateNmosStatusBadge(state, detail));
        _nmosNode.OnSenderActivated += ev => Dispatcher.BeginInvoke(() => ApplyNmosPatch(ev));
        _nmosNode.OnChannelMapChanged += csv => Dispatcher.BeginInvoke(() => ApplyIs08MapFromNmos(csv));

        NmosIdsBox.Text =
            $"Node ID:      {_nmosIds.NodeId}\r\n" +
            $"Device ID:    {_nmosIds.DeviceId}\r\n" +
            $"Video Source: {_nmosIds.VideoSourceId}\r\n" +
            $"Video Flow:   {_nmosIds.VideoFlowId}\r\n" +
            $"Video Sender: {_nmosIds.VideoSenderId}\r\n" +
            $"Audio Source: {_nmosIds.AudioSourceId}\r\n" +
            $"Audio Flow:   {_nmosIds.AudioFlowId}\r\n" +
            $"Audio Sender: {_nmosIds.AudioSenderId}\r\n" +
            $"ANC Source:   {_nmosIds.AncSourceId}\r\n" +
            $"ANC Flow:     {_nmosIds.AncFlowId}\r\n" +
            $"ANC Sender:   {_nmosIds.AncSenderId}";

        FormatCombo.ItemsSource = _presets;
        FormatCombo.SelectedIndex = 16; // HD 1080p59.94 default

        DepthCombo.ItemsSource = new[] { "10-bit YCbCr 4:2:2", "8-bit YCbCr 4:2:2" };
        DepthCombo.SelectedIndex = 0; // 10-bit default

        TpModeCombo.ItemsSource = new[] { "Narrow (2110TPN)", "Narrow Linear (2110TPNL)", "Wide (2110TPW)" };
        TpModeCombo.SelectedIndex = 0;

        TcsCombo.ItemsSource = new[] { "SDR", "HLG", "PQ" };
        TcsCombo.SelectedIndex = 0;

        VideoSourceCombo.ItemsSource = new[]
        {
            "Test Pattern (Color Bars + TC)",
            "Screen / Monitor Capture (DXGI)",
            "Named Pipe (FFmpeg / App)"
        };
        VideoSourceCombo.SelectedIndex = 0;

        TxThreadsCombo.ItemsSource = new[] { "1 (Sequential)", "2 Threads", "4 Threads" };
        TxThreadsCombo.SelectedIndex = 0;

        CodecCombo.ItemsSource = new[]
        {
            new ComboBoxItem { Content = "Uncompressed (ST 2110-20)" },
            new ComboBoxItem
            {
                Content = "Blackmagic IP10 (10:8, ST 2110-22)",
                ToolTip = "Blackmagic IP10 v1.1 10:8 compression (ST 2110-22:2022, 20% lower bitrate, row-synchronized)."
            }
        };
        CodecCombo.SelectedIndex = 0;

        PipeFormatCombo.ItemsSource = new[] { "UYVY", "BGRA" };
        PipeFormatCombo.SelectedIndex = 0;

        AudioSourceCombo.ItemsSource = new[] { "Tone + Sync Blip", "WASAPI Loopback", "Named Pipe", "Silence" };
        AudioSourceCombo.SelectedIndex = 0;

        AudioChannelsCombo.ItemsSource = new[] { "1", "2", "4", "8", "16", "32", "64" };
        AudioChannelsCombo.SelectedIndex = 1; // 2 ch

        AudioPtimeCombo.ItemsSource = new[] { "1 ms (Level A)", "0.125 ms (Level B / C)" };
        AudioPtimeCombo.SelectedIndex = 0;

        AudioMapPresetCombo.ItemsSource = new[]
        {
            "1:1 Identity",
            "Swap L / R",
            "Mono (Ch 1 → All)",
            "Mono (Ch 2 → All)",
            "Mute Ch 1",
            "Mute Ch 2",
            "Custom"
        };
        AudioMapPresetCombo.SelectedIndex = 0;

        RefreshDevices();
        _initializing = false;
        UpdatePreviewAndBudget();

        Loaded += async (_, _) =>
        {
            if (NmosAutoStartCheck.IsChecked == true)
            {
                await StartNmosAsync();
            }
        };

        Closing += async (_, _) =>
        {
            StopEngine();
            _nmosRegistry.Stop();
            await _nmosNode.StopAsync();
        };
    }

    private static string LocateEngine()
    {
        string baseDir = AppContext.BaseDirectory;
        string[] candidates =
        [
            Path.Combine(baseDir, "win2110_out.exe"),
            Path.GetFullPath(Path.Combine(baseDir, @"..\..\..\..\engine\build\win2110_out.exe")),
            Path.GetFullPath(Path.Combine(baseDir, @"..\..\..\engine\build\win2110_out.exe")),
            Path.GetFullPath(Path.Combine(baseDir, @"..\engine\build\win2110_out.exe")),
        ];
        return candidates.FirstOrDefault(File.Exists) ?? candidates[1];
    }

    private void RefreshDevices_Click(object sender, RoutedEventArgs e) => RefreshDevices();

    private void RefreshDevices()
    {
        var nics = new List<NicItem> { new("Auto", "System Default", "0.0.0.0", "", 0) };
        var monitors = new List<MonitorItem>();

        if (File.Exists(_enginePath))
        {
            var nicJson = RunEngineQuery("--list-nics --json-status");
            if (!string.IsNullOrWhiteSpace(nicJson))
            {
                try
                {
                    using var doc = JsonDocument.Parse(nicJson);
                    foreach (var el in doc.RootElement.EnumerateArray())
                    {
                        nics.Add(new NicItem(
                            el.GetProperty("name").GetString() ?? "",
                            el.GetProperty("description").GetString() ?? "",
                            el.GetProperty("ip").GetString() ?? "",
                            el.GetProperty("mac").GetString() ?? "",
                            el.GetProperty("speedMbps").GetInt64()
                        ));
                    }
                }
                catch { }
            }

            var monJson = RunEngineQuery("--list-monitors --json-status");
            if (!string.IsNullOrWhiteSpace(monJson))
            {
                try
                {
                    using var doc = JsonDocument.Parse(monJson);
                    foreach (var el in doc.RootElement.EnumerateArray())
                    {
                        monitors.Add(new MonitorItem(
                            el.GetProperty("index").GetInt32(),
                            el.GetProperty("output").GetString() ?? "",
                            el.GetProperty("adapter").GetString() ?? "",
                            el.GetProperty("width").GetInt32(),
                            el.GetProperty("height").GetInt32()
                        ));
                    }
                }
                catch { }
            }
        }

        NicCombo.ItemsSource = nics;
        NicCombo.SelectedIndex = nics.Count > 1 ? 1 : 0;

        NicBCombo.ItemsSource = nics;
        NicBCombo.SelectedIndex = nics.Count > 2 ? 2 : (nics.Count > 1 ? 1 : 0);

        if (monitors.Count == 0)
            monitors.Add(new MonitorItem(0, "Primary Display", "DXGI", 1920, 1080));
        MonitorCombo.ItemsSource = monitors;
        MonitorCombo.SelectedIndex = 0;
    }

    private string RunEngineQuery(string args)
    {
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = _enginePath,
                Arguments = args,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            using var p = Process.Start(psi);
            if (p == null) return "";
            string output = p.StandardOutput.ReadToEnd();
            p.WaitForExit(3000);
            return output.Trim();
        }
        catch { return ""; }
    }

    private void Format_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_initializing) return;
        UpdatePreviewAndBudget();
    }

    private void AudioOnly_Changed(object sender, RoutedEventArgs e)
    {
        if (_initializing) return;
        bool ao = AudioOnlyCheck.IsChecked == true;
        VideoCardBorder.IsEnabled = !ao;
        if (ao) AudioEnabledCheck.IsChecked = true;
        UpdatePreviewAndBudget();
    }

    private string _lastScreenInfo = "";
    private string _lastGpuInfo = "";
    private string _lastTxInfo = "";

    private void SendEngineCommand(string cmd)
    {
        try
        {
            if (_engineProc != null && !_engineProc.HasExited)
            {
                _engineProc.StandardInput.WriteLine(cmd);
                _engineProc.StandardInput.Flush();
            }
        }
        catch { }
    }

    private string CurrentAudioMapZeroBasedCsv()
    {
        int nch = int.TryParse(AudioChannelsCombo.SelectedItem as string, out var cVal) ? cVal : 2;
        string raw = (AudioMapCustomBox.Text ?? "").Trim();
        if (string.IsNullOrEmpty(raw))
            return string.Join(",", Enumerable.Range(0, nch));
        var parts = raw.Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        var mapped = new List<string>(nch);
        for (int i = 0; i < nch; i++)
        {
            if (i < parts.Length && int.TryParse(parts[i], out int oneBased))
            {
                int z = oneBased <= 0 ? -1 : (oneBased - 1);
                mapped.Add(z >= nch ? "-1" : z.ToString());
            }
            else
            {
                mapped.Add(i.ToString());
            }
        }
        return string.Join(",", mapped);
    }

    private void AudioGain_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (_initializing || AudioGainLabel == null) return;
        double db = e.NewValue;
        AudioGainLabel.Text = db <= -59.5 ? "-inf dB" : $"{db:+0.0;-0.0;0.0} dB";
        SendEngineCommand($"audio_gain {db:F1}");
    }

    private void AudioMute_Changed(object sender, RoutedEventArgs e)
    {
        if (_initializing) return;
        SendEngineCommand($"audio_mute {(AudioMuteCheck.IsChecked == true ? 1 : 0)}");
    }

    private void AudioMapPreset_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_initializing) return;
        int nch = int.TryParse(AudioChannelsCombo.SelectedItem as string, out var cVal) ? cVal : 2;
        int idx = AudioMapPresetCombo.SelectedIndex;
        if (idx == 6) return; // Custom
        string[] list = idx switch
        {
            1 => Enumerable.Range(0, nch).Select(i => i == 0 ? (nch > 1 ? "2" : "1") : (i == 1 ? "1" : (i + 1).ToString())).ToArray(),
            2 => Enumerable.Repeat("1", nch).ToArray(),
            3 => Enumerable.Repeat(nch > 1 ? "2" : "1", nch).ToArray(),
            4 => Enumerable.Range(0, nch).Select(i => i == 0 ? "0" : (i + 1).ToString()).ToArray(),
            5 => Enumerable.Range(0, nch).Select(i => i == 1 ? "0" : (i + 1).ToString()).ToArray(),
            _ => Enumerable.Range(1, nch).Select(i => i.ToString()).ToArray(),
        };
        _initializing = true;
        AudioMapCustomBox.Text = string.Join(",", list);
        _initializing = false;
        SendEngineCommand($"audio_map {CurrentAudioMapZeroBasedCsv()}");
    }

    private void AudioMapCustom_Changed(object sender, TextChangedEventArgs e)
    {
        if (_initializing) return;
        _initializing = true;
        AudioMapPresetCombo.SelectedIndex = 6; // Custom
        _initializing = false;
        SendEngineCommand($"audio_map {CurrentAudioMapZeroBasedCsv()}");
    }

    private void ApplyIs08MapFromNmos(string zeroBasedCsv)
    {
        var parts = zeroBasedCsv.Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        var oneBased = parts.Select(p => int.TryParse(p, out int z) ? (z < 0 ? "0" : (z + 1).ToString()) : "0");
        _initializing = true;
        AudioMapPresetCombo.SelectedIndex = 6;
        AudioMapCustomBox.Text = string.Join(",", oneBased);
        _initializing = false;
        SendEngineCommand($"audio_map {zeroBasedCsv}");
        FooterLog.Text = $"IS-08 map applied live: {AudioMapCustomBox.Text}";
    }

    private void AudioConfig_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_initializing) return;
        // ST 2110-30 Level C: > 8 channels requires 0.125 ms packet time
        if (int.TryParse(AudioChannelsCombo.SelectedItem as string, out var ch) && ch > 8)
            AudioPtimeCombo.SelectedIndex = 1;
        UpdatePreviewAndBudget();
    }

    private void VideoSource_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_initializing) return;
        int idx = VideoSourceCombo.SelectedIndex;
        PatternPanel.Visibility = idx == 0 ? Visibility.Visible : Visibility.Collapsed;
        ScreenPanel.Visibility = idx == 1 ? Visibility.Visible : Visibility.Collapsed;
        PipePanel.Visibility = idx == 2 ? Visibility.Visible : Visibility.Collapsed;
        UpdatePreviewAndBudget();
    }

    private void Config_Changed(object sender, EventArgs e)
    {
        if (_initializing) return;
        bool isIp10 = CodecCombo.SelectedIndex == 1;
        if (isIp10 && DepthCombo.SelectedIndex != 0)
        {
            _initializing = true;
            DepthCombo.SelectedIndex = 0; // IP10 10:8 always compresses 10-bit input
            _initializing = false;
        }
        DepthCombo.IsEnabled = !isIp10;
        UpdatePreviewAndBudget();
    }

    private NmosStreamSnapshot BuildSnapshot()
    {
        var preset = FormatCombo.SelectedItem as FormatPreset ?? _presets[3];
        var nic = NicCombo.SelectedItem as NicItem;
        var nicB = NicBCombo.SelectedItem as NicItem;
        string hostIp = (nic != null && nic.Ip != "0.0.0.0") ? nic.Ip : "127.0.0.1";
        string hostIpB = (nicB != null && nicB.Ip != "0.0.0.0") ? nicB.Ip : hostIp;
        int nmosPort = int.TryParse(NmosPortBox.Text.Trim(), out var np) && np is > 0 and < 65536 ? np : 8081;
        int vPort = int.TryParse(VideoPortBox.Text.Trim(), out var vp) ? vp : 5004;
        int vPortB = int.TryParse(VideoPortBBox.Text.Trim(), out var vpb) ? vpb : 5004;
        int vPt = int.TryParse(VideoPtBox.Text.Trim(), out var vpt) ? vpt : 96;
        int aPort = int.TryParse(AudioPortBox.Text.Trim(), out var ap) ? ap : 5006;
        int aPortB = int.TryParse(AudioPortBBox.Text.Trim(), out var apb) ? apb : 5006;
        int aPt = int.TryParse(AudioPtBox.Text.Trim(), out var apt) ? apt : 97;
        int ancPort = int.TryParse(AncPortBox.Text.Trim(), out var anp) ? anp : 5008;
        int ancPortB = int.TryParse(AncPortBBox.Text.Trim(), out var anpb) ? anpb : 5008;
        int ancPt = int.TryParse(AncPtBox.Text.Trim(), out var anpt) ? anpt : 100;
        int ttl = int.TryParse(TtlBox.Text.Trim(), out var t) ? t : 64;
        int ptpDom = int.TryParse(PtpDomainBox.Text.Trim(), out var pd) ? Math.Clamp(pd, 0, 127) : 127;
        int ch = int.TryParse(AudioChannelsCombo.SelectedItem as string, out var cVal) ? cVal : 2;
        double ptime = AudioPtimeCombo.SelectedIndex == 1 ? 0.125 : 1.0;
        string tp = TpModeCombo.SelectedIndex switch { 1 => "2110TPNL", 2 => "2110TPW", _ => "2110TPN" };

        return new NmosStreamSnapshot
        {
            HostIp = hostIp,
            HostIpB = hostIpB,
            HttpPort = nmosPort,
            NodeLabel = string.IsNullOrWhiteSpace(NmosLabelBox.Text) ? "Win2110 Out" : NmosLabelBox.Text.Trim(),
            NicName = nic?.Name ?? "eth0",
            NicNameB = nicB?.Name ?? "eth1",
            NicMac = nic?.Mac ?? "",
            SessionName = SessionBox.Text.Trim(),
            Ttl = ttl,
            AudioOnly = AudioOnlyCheck.IsChecked == true,
            St2022_7 = St2022_7Check.IsChecked == true,
            IpmxEnabled = IpmxEnabledCheck.IsChecked == true,
            Width = preset.Width,
            Height = preset.Height,
            FpsNum = preset.FpsNum,
            FpsDen = preset.FpsDen,
            Interlaced = preset.Interlaced,
            Psf = preset.Psf,
            Colorimetry = preset.Colorimetry,
            Tcs = TcsCombo.SelectedItem as string ?? "SDR",
            TpMode = tp,
            Depth = (CodecCombo.SelectedIndex == 1 || DepthCombo.SelectedIndex == 0) ? 10 : 8,
            IsIp10 = CodecCombo.SelectedIndex == 1,
            VideoDestIp = VideoIpBox.Text.Trim(),
            VideoPort = vPort,
            VideoDestIpB = VideoIpBBox.Text.Trim(),
            VideoPortB = vPortB,
            VideoPt = vPt,
            AudioEnabled = AudioEnabledCheck.IsChecked == true || AudioOnlyCheck.IsChecked == true,
            AudioChannels = ch,
            AudioPtimeMs = ptime,
            AudioDestIp = AudioIpBox.Text.Trim(),
            AudioPort = aPort,
            AudioDestIpB = AudioIpBBox.Text.Trim(),
            AudioPortB = aPortB,
            AudioPt = aPt,
            AncEnabled = AncEnabledCheck.IsChecked == true,
            AncTimecode = AncTcCheck.IsChecked == true,
            AncCaptions = AncCcCheck.IsChecked == true,
            AncHdrMeta = AncHdrCheck.IsChecked == true,
            AncDestIp = AncIpBox.Text.Trim(),
            AncPort = ancPort,
            AncDestIpB = AncIpBBox.Text.Trim(),
            AncPortB = ancPortB,
            AncPt = ancPt,
            PtpLocked = _ptpLocked,
            PtpDomain = ptpDom,
            PtpGmId = _ptpGmId,
            IsRunning = _isOutputRunning
        };
    }

    private void UpdatePreviewAndBudget()
    {
        var snap = BuildSnapshot();
        var preset = FormatCombo.SelectedItem as FormatPreset ?? _presets[3];
        double vMbps = 0.0;
        if (!snap.AudioOnly)
        {
            int pgBytes = (!snap.IsIp10 && snap.Depth == 10) ? 5 : 4;
            double lineBytes = (preset.Width / 2.0) * pgBytes;
            double pktPayload = Math.Min(1280.0, lineBytes);
            double pktsPerLine = Math.Ceiling(lineBytes / pktPayload);
            vMbps = ((lineBytes * preset.Height + pktsPerLine * preset.Height * 66.0) * 8.0 * preset.FpsDouble) / 1e6;
        }

        double spp = 48000.0 * (snap.AudioPtimeMs / 1000.0);
        double ppsAudio = 48000.0 / spp;
        double aMbps = snap.AudioEnabled ? ((spp * snap.AudioChannels * 3.0 + 58.0) * 8.0 * ppsAudio) / 1e6 : 0.0;

        double totalMbps = vMbps + aMbps;
        var nic = NicCombo.SelectedItem as NicItem;
        long linkMbps = (nic != null && nic.SpeedMbps > 0) ? nic.SpeedMbps : 1000;
        double pct = Math.Min(100.0, (totalMbps / linkMbps) * 100.0);

        BandwidthBar.Value = pct;
        if (pct < 70) BandwidthBar.Foreground = new SolidColorBrush(Color.FromRgb(16, 185, 129));
        else if (pct < 92) BandwidthBar.Foreground = new SolidColorBrush(Color.FromRgb(245, 158, 11));
        else BandwidthBar.Foreground = new SolidColorBrush(Color.FromRgb(225, 29, 72));

        BandwidthLabel.Text = $"{totalMbps:F1} / {linkMbps} Mbps ({pct:F0}%)";
        SdpBox.Text = BuildCombinedSdp(snap);

        string baseUrl = $"http://{snap.HostIp}:{snap.HttpPort}";
        NmosNodeUrlBox.Text = $"{baseUrl}/x-nmos/node/v1.3/";
        NmosConnUrlBox.Text = $"{baseUrl}/x-nmos/connection/v1.1/";
        NmosVideoSdpUrlBox.Text = $"{baseUrl}/x-nmos/connection/v1.1/single/senders/{_nmosIds.VideoSenderId}/transportfile";
        NmosAudioSdpUrlBox.Text = $"{baseUrl}/x-nmos/connection/v1.1/single/senders/{_nmosIds.AudioSenderId}/transportfile";
        NmosAncSdpUrlBox.Text = $"{baseUrl}/x-nmos/connection/v1.1/single/senders/{_nmosIds.AncSenderId}/transportfile";

        if (_nmosNode.IsRunning)
            _nmosNode.UpdateSnapshot(snap, notifyRegistry: true);
    }

    private static string BuildCombinedSdp(NmosStreamSnapshot snap)
    {
        var sb = new StringBuilder();
        string srcA = string.IsNullOrEmpty(snap.HostIp) || snap.HostIp == "0.0.0.0" ? "127.0.0.1" : snap.HostIp;
        sb.Append("v=0\r\n");
        sb.Append($"o=- 21100001 21100001 IN IP4 {srcA}\r\n");
        sb.Append($"s={snap.SessionName}\r\n");
        sb.Append("t=0 0\r\n");
        if (snap.St2022_7)
        {
            if (!snap.AudioOnly) sb.Append("a=group:DUP VID_A VID_B\r\n");
            if (snap.AudioEnabled) sb.Append("a=group:DUP AUD_A AUD_B\r\n");
            if (snap.AncEnabled && !snap.AudioOnly) sb.Append("a=group:DUP ANC_A ANC_B\r\n");
        }
        static void AppendMediaOnly(StringBuilder target, string sdp, string marker)
        {
            int idx = sdp.IndexOf(marker, StringComparison.Ordinal);
            if (idx >= 0) target.Append(sdp[idx..]);
        }
        if (!snap.AudioOnly) AppendMediaOnly(sb, snap.BuildVideoSdp(), "m=video");
        if (snap.AudioEnabled) AppendMediaOnly(sb, snap.BuildAudioSdp(), "m=audio");
        if (snap.AncEnabled && !snap.AudioOnly) AppendMediaOnly(sb, snap.BuildAncSdp(), "m=video");
        return sb.ToString();
    }

    private string BuildEngineArguments()
    {
        var preset = FormatCombo.SelectedItem as FormatPreset ?? _presets[3];
        var snap = BuildSnapshot();
        var nic = NicCombo.SelectedItem as NicItem;
        var nicB = NicBCombo.SelectedItem as NicItem;
        string vSrc = VideoSourceCombo.SelectedIndex switch { 1 => "screen", 2 => "pipe", _ => "pattern" };
        string aSrc = AudioSourceCombo.SelectedIndex switch { 1 => "loopback", 2 => "pipe", 3 => "silence", _ => "tone" };
        string pipeFmt = (PipeFormatCombo.SelectedItem as string ?? "UYVY").ToLowerInvariant();
        int monIdx = (MonitorCombo.SelectedItem as MonitorItem)?.Index ?? 0;
        string tpFlag = TpModeCombo.SelectedIndex switch { 1 => "NL", 2 => "W", _ => "N" };
        int txThreads = TxThreadsCombo.SelectedIndex switch { 1 => 2, 2 => 4, _ => 1 };

        var args = new List<string>
        {
            $"--standard {preset.StandardName}",
            $"--depth {snap.Depth}",
            $"--codec {(snap.IsIp10 ? "ip10" : "raw")}",
            $"--tcs {snap.Tcs}",
            $"--tp-mode {tpFlag}",
            $"--tx-threads {txThreads}",
            $"--video-source {vSrc}",
            $"--label \"{PatternLabelBox.Text.Replace("\"", "")}\"",
            $"--monitor {monIdx}",
            $"--video-pipe \"{VideoPipeBox.Text.Trim()}\"",
            $"--pipe-format {pipeFmt}",
            $"--local-ip {(nic?.Ip ?? "0.0.0.0")}",
            $"--video-ip {snap.VideoDestIp}",
            $"--video-port {snap.VideoPort}",
            $"--video-pt {snap.VideoPt}",
            $"--audio-ip {snap.AudioDestIp}",
            $"--audio-port {snap.AudioPort}",
            $"--audio-pt {snap.AudioPt}",
            $"--ttl {snap.Ttl}",
            $"--session \"{snap.SessionName.Replace("\"", "")}\"",
            $"--sdp \"{_activeSdpPath}\"",
            "--json-status"
        };

        if (snap.AudioOnly) args.Add("--audio-only");
        if (snap.AudioEnabled)
        {
            args.Add($"--audio-source {aSrc}");
            args.Add($"--audio-channels {snap.AudioChannels}");
            args.Add($"--audio-ptime {snap.AudioPtimeMs}");
            args.Add($"--audio-gain-db {AudioGainSlider.Value:F1}");
            if (AudioMuteCheck.IsChecked == true) args.Add("--audio-mute");
            string mapCsv = CurrentAudioMapZeroBasedCsv();
            if (!string.IsNullOrEmpty(mapCsv)) args.Add($"--audio-map {mapCsv}");
        }
        else args.Add("--no-audio");

        if (snap.AncEnabled && !snap.AudioOnly)
        {
            args.Add("--anc");
            args.Add($"--anc-ip {snap.AncDestIp}");
            args.Add($"--anc-port {snap.AncPort}");
            args.Add($"--anc-pt {snap.AncPt}");
            if (!snap.AncTimecode) args.Add("--no-anc-tc");
            if (!snap.AncCaptions) args.Add("--no-anc-cc");
            if (!snap.AncHdrMeta) args.Add("--no-anc-hdr");
        }

        if (snap.St2022_7)
        {
            args.Add("--st2022-7");
            args.Add($"--local-ip-b {(nicB?.Ip ?? "0.0.0.0")}");
            args.Add($"--video-ip-b {snap.VideoDestIpB}");
            args.Add($"--video-port-b {snap.VideoPortB}");
            args.Add($"--audio-ip-b {snap.AudioDestIpB}");
            args.Add($"--audio-port-b {snap.AudioPortB}");
            args.Add($"--anc-ip-b {snap.AncDestIpB}");
            args.Add($"--anc-port-b {snap.AncPortB}");
        }

        if (PtpEnabledCheck.IsChecked == true) args.Add($"--ptp-domain {snap.PtpDomain}");
        else args.Add("--no-ptp");

        if (snap.IpmxEnabled) args.Add("--ipmx");

        if (LoopbackCheck.IsChecked != true) args.Add("--no-loop");
        if (DscpCheck.IsChecked != true) args.Add("--no-dscp");
        if (VblankCheck.IsChecked != true) args.Add("--no-vblank-gap");

        return string.Join(" ", args);
    }

    private void ToggleOutput_Click(object sender, RoutedEventArgs e)
    {
        if (_engineProc != null && !_engineProc.HasExited) StopEngine();
        else StartEngine();
    }

    private void StartEngine()
    {
        if (!File.Exists(_enginePath))
        {
            MessageBox.Show($"Could not find engine executable:\n{_enginePath}", "Win2110 Out", MessageBoxButton.OK, MessageBoxImage.Error);
            return;
        }

        var psi = new ProcessStartInfo
        {
            FileName = _enginePath,
            Arguments = BuildEngineArguments(),
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = true,
            CreateNoWindow = true,
        };

        _lastScreenInfo = "";
        _lastGpuInfo = "";
        _lastTxInfo = "";
        _engineProc = new Process { StartInfo = psi, EnableRaisingEvents = true };
        _engineProc.OutputDataReceived += (_, ev) => { if (!string.IsNullOrWhiteSpace(ev.Data)) Dispatcher.BeginInvoke(() => HandleEngineJson(ev.Data)); };
        _engineProc.ErrorDataReceived += (_, ev) =>
        {
            if (string.IsNullOrWhiteSpace(ev.Data)) return;
            Dispatcher.BeginInvoke(() =>
            {
                if (ev.Data.StartsWith("Screen capture ", StringComparison.Ordinal))
                    _lastScreenInfo = ev.Data;
                else if (ev.Data.StartsWith("GPU converter", StringComparison.Ordinal))
                    _lastGpuInfo = ev.Data;
                else if (ev.Data.StartsWith("TX backend:", StringComparison.Ordinal))
                    _lastTxInfo = ev.Data;
                else
                {
                    FooterLog.Text = ev.Data;
                    return;
                }
                FooterLog.Text = string.Join("  |  ", new[] { _lastTxInfo, _lastScreenInfo, _lastGpuInfo }.Where(s => !string.IsNullOrEmpty(s)));
            });
        };
        _engineProc.Exited += (_, _) => Dispatcher.BeginInvoke(() => SetRunningUi(false));

        try
        {
            _engineProc.Start();
            _engineProc.BeginOutputReadLine();
            _engineProc.BeginErrorReadLine();
            SetRunningUi(true);
            FooterLog.Text = $"Started ST 2110 output. SDP written to {_activeSdpPath}";
        }
        catch (Exception ex)
        {
            FooterLog.Text = $"Failed to start engine: {ex.Message}";
            SetRunningUi(false);
        }
    }

    private void StopEngine()
    {
        if (_engineProc == null) return;
        try
        {
            if (!_engineProc.HasExited)
            {
                _engineProc.StandardInput.WriteLine("stop");
                _engineProc.StandardInput.Flush();
                if (!_engineProc.WaitForExit(1500))
                    _engineProc.Kill(entireProcessTree: true);
            }
        }
        catch { }
        finally
        {
            _engineProc?.Dispose();
            _engineProc = null;
            SetRunningUi(false);
        }
    }

    private void SetRunningUi(bool running)
    {
        _isOutputRunning = running;
        if (running)
        {
            StatusPill.Background = new SolidColorBrush(Color.FromRgb(69, 10, 26));
            StatusPill.BorderBrush = new SolidColorBrush(Color.FromRgb(225, 29, 72));
            StatusDot.Fill = new SolidColorBrush(Color.FromRgb(251, 113, 133));
            StatusText.Text = "ON AIR";
            ToggleBtn.Content = "STOP OUTPUT";
            ToggleBtn.Background = new SolidColorBrush(Color.FromRgb(225, 29, 72));
        }
        else
        {
            StatusPill.Background = new SolidColorBrush(Color.FromRgb(35, 40, 51));
            StatusPill.BorderBrush = new SolidColorBrush(Color.FromRgb(55, 65, 81));
            StatusDot.Fill = new SolidColorBrush(Color.FromRgb(107, 114, 128));
            StatusText.Text = "STANDBY";
            ToggleBtn.Content = "START OUTPUT";
            ToggleBtn.Background = new SolidColorBrush(Color.FromRgb(16, 185, 129));
        }
        if (!_initializing && _nmosNode.IsRunning)
            _nmosNode.UpdateSnapshot(BuildSnapshot(), notifyRegistry: true);
    }

    private void HandleEngineJson(string line)
    {
        try
        {
            using var doc = JsonDocument.Parse(line);
            var root = doc.RootElement;
            string ev = root.GetProperty("event").GetString() ?? "";
            if (ev == "stats")
            {
                StatFps.Text = $"{root.GetProperty("fps").GetDouble():F2}";
                StatVideoMbps.Text = $"{root.GetProperty("videoMbps").GetDouble():F1} Mbps";
                StatAudioMbps.Text = $"{root.GetProperty("audioMbps").GetDouble():F2} Mbps";
                StatAncPkts.Text = $"{root.GetProperty("ancPkts").GetUInt64():N0}";
                StatJitter.Text = $"{root.GetProperty("maxJitterUs").GetUInt64()} µs";
                StatErrors.Text = $"{root.GetProperty("lateFrames").GetUInt64()} / {root.GetProperty("errors").GetUInt64()}";

                bool locked = root.GetProperty("ptpLocked").GetBoolean();
                string gm = root.GetProperty("ptpGmId").GetString() ?? "";
                long offUs = root.GetProperty("ptpOffsetUs").GetInt64();
                int dom = root.GetProperty("ptpDomain").GetInt32();
                if (locked != _ptpLocked || gm != _ptpGmId)
                {
                    _ptpLocked = locked;
                    _ptpGmId = gm;
                    UpdatePreviewAndBudget();
                }
                PtpHeaderText.Text = locked ? $"PTP LOCK ({dom})" : "PTP FREE";
                PtpHeaderPill.Background = new SolidColorBrush(locked ? Color.FromRgb(6, 78, 59) : Color.FromRgb(30, 41, 59));
                PtpHeaderPill.BorderBrush = new SolidColorBrush(locked ? Color.FromRgb(16, 185, 129) : Color.FromRgb(51, 65, 85));
                PtpHeaderDot.Fill = new SolidColorBrush(locked ? Color.FromRgb(52, 211, 153) : Color.FromRgb(107, 114, 128));
                PtpStatusDetail.Text = locked
                    ? $"LOCKED  GM={gm}  dom={dom}  offset={offUs} µs"
                    : $"Free-run (waiting for GM on 224.0.1.129:319/320, dom={dom})";

                if (root.TryGetProperty("audioPeakDb", out var pkArr) && pkArr.GetArrayLength() >= 3)
                {
                    double pkL = pkArr[0].GetDouble();
                    double pkR = pkArr[1].GetDouble();
                    double pkM = pkArr[2].GetDouble();
                    AudioMeterBar.Value = Math.Clamp(pkM, -60, 0);
                    AudioMeterBar.Foreground = new SolidColorBrush(
                        pkM > -3.0 ? Color.FromRgb(225, 29, 72) :
                        pkM > -12.0 ? Color.FromRgb(245, 158, 11) :
                        Color.FromRgb(16, 185, 129));
                    AudioPeakLabel.Text = pkM <= -79.0 ? "-inf dBFS" : $"L{pkL:F0} R{pkR:F0} dB";
                }

                if (root.TryGetProperty("rtcpPkts", out var rtcpProp))
                {
                    ulong rtcpPkts = rtcpProp.GetUInt64();
                    bool ipmxOn = root.TryGetProperty("ipmx", out var ipProp) && ipProp.GetBoolean();
                    IpmxStatusDetail.Text = ipmxOn
                        ? $"RTCP SR Active  ·  {rtcpPkts:N0} SR+SDES packets sent (port+1, 5 Hz)"
                        : "RTCP SR: Disabled (port + 1 when enabled)";
                }
            }
            else if (ev == "started")
            {
                FooterLog.Text = $"ON AIR — src {root.GetProperty("srcIp").GetString()} · SDP: {root.GetProperty("sdpPath").GetString()}";
            }
            else if (ev == "stopped")
            {
                FooterLog.Text = $"Stopped cleanly ({root.GetProperty("frames").GetUInt64()} frames, {root.GetProperty("audioPkts").GetUInt64()} audio, {root.GetProperty("ancPkts").GetUInt64()} anc).";
            }
        }
        catch { FooterLog.Text = line; }
    }

    private async Task StartNmosAsync()
    {
        int port = int.TryParse(NmosPortBox.Text.Trim(), out var p) && p is > 0 and < 65536 ? p : 8081;
        try
        {
            await _nmosNode.StartAsync(port, BuildSnapshot(), enableMdnsAdvertise: NmosMdnsCheck.IsChecked == true);
            _nmosRegistry.Start(NmosRegistryBox.Text.Trim(), NmosMdnsCheck.IsChecked == true);
            NmosToggleBtn.Content = "STOP NMOS";
            NmosToggleBtn.Background = new SolidColorBrush(Color.FromRgb(225, 29, 72));
            UpdateNmosStatusBadge("P2P READY", $"Advertising _nmos-node._tcp.local (port {port})");
        }
        catch (Exception ex)
        {
            AppendNmosLog($"Failed to start NMOS server: {ex.Message}");
            UpdateNmosStatusBadge("ERROR", ex.Message);
        }
    }

    private async void NmosToggle_Click(object sender, RoutedEventArgs e)
    {
        if (_nmosNode.IsRunning)
        {
            _nmosRegistry.Stop();
            await _nmosNode.StopAsync();
            NmosToggleBtn.Content = "START NMOS";
            NmosToggleBtn.Background = new SolidColorBrush(Color.FromRgb(37, 99, 235));
            UpdateNmosStatusBadge("STOPPED", "NMOS server stopped");
            return;
        }
        await StartNmosAsync();
    }

    private void NmosReregister_Click(object sender, RoutedEventArgs e)
    {
        if (!_nmosNode.IsRunning) { AppendNmosLog("Start the NMOS server first."); return; }
        _nmosNode.UpdateSnapshot(BuildSnapshot(), notifyRegistry: true);
        _nmosRegistry.Start(NmosRegistryBox.Text.Trim(), NmosMdnsCheck.IsChecked == true);
        AppendNmosLog("Triggered registry registration & mDNS re-announce.");
    }

    private void ApplyNmosPatch(NmosPatchEvent ev)
    {
        _initializing = true;
        if (ev.Role == "video")
        {
            VideoIpBox.Text = ev.DestinationIp;
            VideoPortBox.Text = ev.DestinationPort.ToString();
            if (ev.DestinationIpB != null) VideoIpBBox.Text = ev.DestinationIpB;
            if (ev.DestinationPortB.HasValue) VideoPortBBox.Text = ev.DestinationPortB.Value.ToString();
        }
        else if (ev.Role == "audio")
        {
            AudioIpBox.Text = ev.DestinationIp;
            AudioPortBox.Text = ev.DestinationPort.ToString();
            if (ev.DestinationIpB != null) AudioIpBBox.Text = ev.DestinationIpB;
            if (ev.DestinationPortB.HasValue) AudioPortBBox.Text = ev.DestinationPortB.Value.ToString();
            AudioEnabledCheck.IsChecked = ev.MasterEnable;
        }
        else
        {
            AncIpBox.Text = ev.DestinationIp;
            AncPortBox.Text = ev.DestinationPort.ToString();
            if (ev.DestinationIpB != null) AncIpBBox.Text = ev.DestinationIpB;
            if (ev.DestinationPortB.HasValue) AncPortBBox.Text = ev.DestinationPortB.Value.ToString();
            AncEnabledCheck.IsChecked = ev.MasterEnable;
        }
        _initializing = false;

        if (ev.Role == "video")
        {
            StopEngine();
            if (ev.MasterEnable) StartEngine();
        }
        else if (_isOutputRunning)
        {
            StopEngine();
            StartEngine();
        }
        UpdatePreviewAndBudget();
    }

    private void UpdateNmosStatusBadge(string state, string detail)
    {
        NmosRegDetail.Text = detail;
        NmosHeaderText.Text = state == "STOPPED" ? "NMOS OFF" : $"NMOS {state}";
        if (state == "REGISTERED")
        {
            NmosHeaderPill.Background = new SolidColorBrush(Color.FromRgb(6, 78, 59));
            NmosHeaderPill.BorderBrush = new SolidColorBrush(Color.FromRgb(16, 185, 129));
            NmosHeaderDot.Fill = new SolidColorBrush(Color.FromRgb(52, 211, 153));
        }
        else if (state == "P2P READY")
        {
            NmosHeaderPill.Background = new SolidColorBrush(Color.FromRgb(30, 58, 138));
            NmosHeaderPill.BorderBrush = new SolidColorBrush(Color.FromRgb(59, 130, 246));
            NmosHeaderDot.Fill = new SolidColorBrush(Color.FromRgb(96, 165, 250));
        }
        else if (state.Contains("ERR"))
        {
            NmosHeaderPill.Background = new SolidColorBrush(Color.FromRgb(120, 53, 15));
            NmosHeaderPill.BorderBrush = new SolidColorBrush(Color.FromRgb(245, 158, 11));
            NmosHeaderDot.Fill = new SolidColorBrush(Color.FromRgb(251, 191, 36));
        }
        else
        {
            NmosHeaderPill.Background = new SolidColorBrush(Color.FromRgb(30, 41, 59));
            NmosHeaderPill.BorderBrush = new SolidColorBrush(Color.FromRgb(51, 65, 85));
            NmosHeaderDot.Fill = new SolidColorBrush(Color.FromRgb(107, 114, 128));
        }
    }

    private void AppendNmosLog(string msg)
    {
        NmosLogBox.AppendText($"[{DateTime.Now:HH:mm:ss}] {msg}\r\n");
        NmosLogBox.ScrollToEnd();
    }

    private void CopySdp_Click(object sender, RoutedEventArgs e) { Clipboard.SetText(SdpBox.Text); FooterLog.Text = "Copied SDP."; }
    private void CopyNmosNodeUrl_Click(object sender, RoutedEventArgs e) { Clipboard.SetText(NmosNodeUrlBox.Text); FooterLog.Text = "Copied IS-04 Node URL."; }
    private void CopyNmosConnUrl_Click(object sender, RoutedEventArgs e) { Clipboard.SetText(NmosConnUrlBox.Text); FooterLog.Text = "Copied IS-05 Connection URL."; }
    private void CopyNmosVideoSdpUrl_Click(object sender, RoutedEventArgs e) { Clipboard.SetText(NmosVideoSdpUrlBox.Text); FooterLog.Text = "Copied Video transportfile URL."; }
    private void CopyNmosAudioSdpUrl_Click(object sender, RoutedEventArgs e) { Clipboard.SetText(NmosAudioSdpUrlBox.Text); FooterLog.Text = "Copied Audio transportfile URL."; }
    private void CopyNmosAncSdpUrl_Click(object sender, RoutedEventArgs e) { Clipboard.SetText(NmosAncSdpUrlBox.Text); FooterLog.Text = "Copied ANC transportfile URL."; }

    private void SaveSdp_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new SaveFileDialog { Filter = "SDP files (*.sdp)|*.sdp|All files (*.*)|*.*", FileName = "win2110_out.sdp" };
        if (dlg.ShowDialog() == true)
        {
            File.WriteAllText(dlg.FileName, SdpBox.Text, Encoding.ASCII);
            _activeSdpPath = dlg.FileName;
            FooterLog.Text = $"Saved SDP to {dlg.FileName}";
        }
    }

    private void CopyFfplay_Click(object sender, RoutedEventArgs e)
    {
        string cmd = $"ffplay -probesize 32M -buffer_size 67108864 -reorder_queue_size 4096 -max_delay 200000 -protocol_whitelist file,rtp,udp -i \"{_activeSdpPath}\"";
        Clipboard.SetText(cmd);
        FooterLog.Text = $"Copied: {cmd}";
    }

    private void CopyFfmpegFeed_Click(object sender, RoutedEventArgs e)
    {
        var preset = FormatCombo.SelectedItem as FormatPreset ?? _presets[3];
        string fmt = (PipeFormatCombo.SelectedItem as string ?? "UYVY") == "BGRA" ? "bgra" : "uyvy422";
        string pipe = VideoPipeBox.Text.Trim();
        string cmd = $"ffmpeg -re -i input.mp4 -vf scale={preset.Width}:{preset.Height} -r {preset.Fps} -pix_fmt {fmt} -f rawvideo \"{pipe}\"";
        Clipboard.SetText(cmd);
        FooterLog.Text = "Copied FFmpeg pipe command.";
    }
}
