using System.IO;
using System.Net.Http;
using System.Text;
using System.Text.Json;
using System.Windows;
using Win2110Control.Nmos;

namespace Win2110Control;

public partial class App : Application
{
    protected override async void OnStartup(StartupEventArgs e)
    {
        if (e.Args.Length >= 1 && e.Args[0] == "--nmos-smoke")
        {
            int port = e.Args.Length >= 2 && int.TryParse(e.Args[1], out var p) ? p : 18081;
            int exitCode = await RunNmosSmokeTestAsync(port);
            Shutdown(exitCode);
            return;
        }
        base.OnStartup(e);
    }

    private static async Task<int> RunNmosSmokeTestAsync(int port)
    {
        try
        {
            var ids = new NmosPersistentIds();
            await using var node = new NmosNodeService(ids);
            var snap = new NmosStreamSnapshot
            {
                HostIp = "127.0.0.1",
                HostIpB = "127.0.0.1",
                HttpPort = port,
                NodeLabel = "Win2110 Out",
                Width = 3840,
                Height = 2160,
                FpsNum = 60,
                FpsDen = 1,
                Depth = 10,
                TpMode = "2110TPN",
                St2022_7 = true,
                AncEnabled = true,
                AudioEnabled = true,
                AudioChannels = 64,
                AudioPtimeMs = 0.125,
                VideoDestIp = "239.20.0.10",
                VideoPort = 5004,
                VideoDestIpB = "239.20.1.10",
                VideoPortB = 5004,
                AudioDestIp = "239.30.0.10",
                AudioPort = 5006,
                AudioDestIpB = "239.30.1.10",
                AudioPortB = 5006,
                AncDestIp = "239.40.0.10",
                AncPort = 5008,
                AncDestIpB = "239.40.1.10",
                AncPortB = 5008,
                PtpLocked = true,
                PtpDomain = 127,
                PtpGmId = "00-11-22-FF-FE-33-44-55",
                IsRunning = true
            };

            NmosPatchEvent? gotPatch = null;
            node.OnSenderActivated += ev => gotPatch = ev;

            await node.StartAsync(port, snap, enableMdnsAdvertise: false);
            using var http = new HttpClient { BaseAddress = new Uri($"http://127.0.0.1:{port}") };

            string self = await http.GetStringAsync("/x-nmos/node/v1.3/self");
            string senders = await http.GetStringAsync("/x-nmos/node/v1.3/senders");
            string vsdp = await http.GetStringAsync($"/x-nmos/connection/v1.1/single/senders/{ids.VideoSenderId}/transportfile");
            string asdp = await http.GetStringAsync($"/x-nmos/connection/v1.1/single/senders/{ids.AudioSenderId}/transportfile");
            string ancsdp = await http.GetStringAsync($"/x-nmos/connection/v1.1/single/senders/{ids.AncSenderId}/transportfile");
            string active = await http.GetStringAsync($"/x-nmos/connection/v1.1/single/senders/{ids.VideoSenderId}/active");

            // Test dual-leg ST 2022-7 IS-05 PATCH
            string patchJson = JsonSerializer.Serialize(new
            {
                master_enable = true,
                activation = new { mode = "activate_immediate" },
                transport_params = new[]
                {
                    new { destination_ip = "239.20.0.99", destination_port = 5020, rtp_enabled = true },
                    new { destination_ip = "239.20.1.99", destination_port = 5022, rtp_enabled = true }
                }
            });
            var patchResp = await http.PatchAsync(
                $"/x-nmos/connection/v1.1/single/senders/{ids.VideoSenderId}/staged",
                new StringContent(patchJson, Encoding.UTF8, "application/json")
            );
            patchResp.EnsureSuccessStatusCode();

            var report =
                $"SELF_PTP={self.Contains("IEEE1588-2008")}\n" +
                $"BCP002_GROUPHINT={senders.Contains("urn:x-nmos:tag:grouphint/v1.0")}\n" +
                $"THREE_SENDERS={senders.Contains(ids.VideoSenderId) && senders.Contains(ids.AudioSenderId) && senders.Contains(ids.AncSenderId)}\n" +
                $"VSDP_UHD_TPN_DUP={vsdp.Contains("width=3840") && vsdp.Contains("TP=2110TPN") && vsdp.Contains("a=group:DUP VID_A VID_B") && vsdp.Contains("IEEE1588-2008")}\n" +
                $"ASDP_LEVELC_64CH={asdp.Contains("L24/48000/64") && asdp.Contains("ptime:0.125")}\n" +
                $"ANCSDP_ST2110_40={ancsdp.Contains("smpte291/90000") && ancsdp.Contains("DID_SDID={0x60,0x60}") && ancsdp.Contains("a=group:DUP ANC_A ANC_B")}\n" +
                $"ACTIVE_DUAL_LEG={active.Contains("239.20.0.10") && active.Contains("239.20.1.10")}\n" +
                $"PATCH_2022_7_OK={gotPatch != null && gotPatch.DestinationIp == "239.20.0.99" && gotPatch.DestinationIpB == "239.20.1.99" && gotPatch.DestinationPortB == 5022}";

            File.WriteAllText(Path.Combine(AppContext.BaseDirectory, "nmos_smoke.txt"), report);
            Console.WriteLine(report);
            return 0;
        }
        catch (Exception ex)
        {
            File.WriteAllText(Path.Combine(AppContext.BaseDirectory, "nmos_smoke.txt"), "FAIL: " + ex);
            Console.Error.WriteLine(ex);
            return 1;
        }
    }
}
