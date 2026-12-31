# Win2110 Out — Virtual SMPTE ST 2110 Output Device for Windows

A software-based **SMPTE ST 2110 output device** for Windows targeting regular NICs, with a dark broadcast WPF control panel.

## Launch

Double-click **`Launch_Win2110Out.bat`** (runs `gui\bin\Release\net10.0-windows-v8\Win2110Control.exe` with the bundled `win2110_out.exe`). Default format is **`10-bit 1080p59.94`**.

## Standards & Features

- **Winsock Registered I/O (`RIO`) + Async Staging Readback**: Uses pre-registered pinned ring buffers with batched `RIO_MSG_DEFER` + `RIO_MSG_COMMIT_ONLY` sends (direct packet writes into the registered slot, zero-copy host RAM → NIC; automatic fallback to standard non-blocking `send()`, opt out via `--no-rio`) and double-buffered `D3D11_MAP_FLAG_DO_NOT_WAIT` GPU staging readback.
- **GPU Compute Shader (D3D11 / HLSL)**: Bilinear scaling + BT.709 / BT.601 narrow-range RGB → YCbCr 4:2:2 conversion + direct 8-bit `UYVY` / 10-bit RFC 4175 / **Blackmagic IP10 10:8** packing on the GPU (supports BGRA, `R10G10B10A2`, and HDR `R16G16B16A16_FLOAT` desktops; cuts staging readback by 38–50%). Automatically falls back to GDI `BitBlt` / CPU conversion when DXGI is unavailable (e.g., hybrid GPU, RDP, or VM).
- **Blackmagic IP10 10:8 (ST 2110-22)**: Software CPU + GPU HLSL (`CSIP10`) implementation of the official **Blackmagic IP10 v1.1 (June 2024)** specification (ACBR 10:8 compression, 129 context tables, row-synchronized reset at `0x200`, 4 bytes/pgroup matching 8-bit ST 2110-20 `UYVY`, **20% lower bitrate**: e.g. `1080p59.94` drops from `~2.62 Gbps` to `~2.09 Gbps`). Emits `a=rtpmap:<pt> vnd.blackmagic-design.ip10/90000` and `SSN=ST2110-22:2022; scheme=10:8;` in SDP and `video/vnd.blackmagic-design.ip10` in NMOS flows.
- **Multi-Threaded Video TX (`--tx-threads <1..8>`)**: Splits each frame's rows into contiguous slices across parallel non-blocking UDP sockets with deterministic pre-assigned RTP sequence numbers (`~3.7×` higher `1080p59.94 10-bit` throughput on USB 5GbE). Use `1 (Sequential)` for strict sequential receivers like FFmpeg.
- **Tear-Free Triple Buffering & High-Res Audio Timer**: Mutex-guarded triple buffering prevents producer/TX overwrite tearing; Windows `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` keeps `0.125 ms` audio pacing cool.

- **Video Formats (32 presets)**:
  - **SD**: `525i59.94 NTSC` (`720x486`, `BT601-5`), `625i50 PAL` (`720x576`, `BT601-5`)
  - **HD**: `720p50`, `720p59.94`, `720p60`, `1080i50`, `1080i59.94`, `1080i60`, `1080p23.98`, `1080p24`, `1080p25`, `1080p29.97`, `1080p30`, `1080p47.95`, `1080p48`, `1080p50`, `1080p59.94`, `1080p60`, `1080PsF25`, `1080PsF29.97`, `1080PsF30`
  - **Ultra HD (4K)**: `2160p23.98`, `2160p24`, `2160p25`, `2160p29.97`, `2160p30`, `2160p47.95`, `2160p48`, `2160p50`, `2160p59.94`, `2160p60`
  - **Lab**: `360p25`
- **ST 2110-20 (Uncompressed Video)**: RFC 4175 YCbCr-4:2:2 8-bit/10-bit, progressive + interlaced (`F=0/1`) + PsF, `BT601-5` / `BT709`, `SDR` / `HLG` / `PQ`, `a=source-filter:` SSM signaling for IGMPv3 receivers.
- **ST 2110-21 (Traffic Shaping)**: Selectable `2110TPN` (Narrow), `2110TPNL` (Narrow Linear), or `2110TPW` (Wide) software QPC pacing.
- **ST 2110-30 (PCM Audio)**: Levels A / B / **C** (1–64 channels, 48 kHz `L24`, `1 ms` or `0.125 ms` packet time) + **Audio-Only Mode** (`--audio-only`) + **Live Audio Control & Channel Mapping** (`-60..+12 dB` gain slider, mute toggle, live dBFS peak meter, presets/custom `0`-based map wired to **NMOS IS-08 v1.0** `POST /map/activations`, zero-restart stdin control).
- **ST 2110-40 (Ancillary Data / RFC 8331)**: RP 188 / ST 12M-2 Timecode (`0x60/0x60`), EIA-708 CDP Closed Captions (`0x61/0x01`), ST 352 VPID (`0x41/0x01`, using `0x89` 3G-SDI Level A direct mapping for `1080p50/59.94/60`), and HDR Static Metadata (`0x51/0x01`).
- **ST 2022-7 (Seamless Redundancy)**: Dual-leg Red (A) / Blue (B) output on Video, Audio, and Ancillary with identical RTP sequence numbers, timestamps, and SSRCs, `a=group:DUP` in SDP, and dual `transport_params[0..1]` in IS-05.
- **IEEE 1588-2008 PTP v2 (ST 2059-1 / ST 2059-2)**: Software PTP v2 follower listening on UDP `319`/`320` (`224.0.1.129`, default domain `127`). Updates SDP (`a=ts-refclk:ptp=IEEE1588-2008:...`) and NMOS `clocks` when locked.
- **NMOS**:
  - **IS-04 v1.3.2** (+ `v1.2` fallback) Node API & Registration Client with heartbeats and clean DELETE
  - **mDNS / DNS-SD**: Advertises `_nmos-node._tcp.local.` (for peer-to-peer auto-discovery) and discovers `_nmos-register._tcp.local.` with proper NIC multicast binding, QU unicast-response bit, and TXT `api_ver`/`api_proto`/`pri` parsing
  - **IS-05 v1.1.2** Connection API with single-essence SDPs & dual-leg ST 2022-7 `PATCH /staged`
  - **IS-08 v1.0** Audio Channel Mapping API (`/x-nmos/channelmapping/v1.0/`, `urn:x-nmos:control:cm-ctrl/v1.0`)
  - **BCP-002-01** Natural Grouping (`urn:x-nmos:tag:grouphint/v1.0`)
  - Auto-start enabled on launch (configurable in the NMOS tab)
- **IPMX Mode (`--ipmx`, VSF TR-10)**:
  - **RTCP Sender Reports + SDES CNAME (RFC 3550)** at 5 Hz on `RTP port + 1` (Leg A & ST 2022-7 Leg B) for non-PTP asynchronous receiver clock recovery
  - Emits `a=rtcp:<port+1>` in SDP for video, audio, and ancillary streams
  - Note: JPEG XS (`VSF TR-10-11` / `BCP-006-01`), HDCP (`PEP/HKEP`), HDMI InfoFrames, `IS-09`/`IS-10`/`IS-11`, and `BCP-005-01` EDID mapping are **not** included — use Uncompressed ST 2110-20 with IPMX Mode enabled.

## Hardware / Proprietary Caveats on a Regular Windows NIC

- **Blackmagic IP10 interoperability**: Implemented directly from the **Blackmagic IP10 v1.1 (June 2024)** reference C spec (verified bit-exact on the Fibonacci test vector and exhaustive `129×1024` table/sample sweep). Note the spec PDF prose mentions `vnd.blackmagicdesign.ip10` while its ATEM 1 SDP example uses `vnd.blackmagic-design.ip10` (currently emitted); hardware interop against a physical Blackmagic 2110 IP Converter / ATEM receiver has not yet been tested.
- **Timing & PTP accuracy**: Software QPC pacing & software PTP timestamping on a regular Windows NIC provide ~tens-to-hundreds of microseconds jitter / sub-ms offset — not hardware nanosecond PTP lock or strict hardware `VRX`/`Cinst` shaping.
- **NIC bandwidth**: `2160p59.94/60` 10-bit uncompressed requires **~10–12 Gbps** (25 GbE NIC); `1080p59.94` 10-bit needs **~2.6 Gbps** (5/10 GbE); `1080p25` / `720p50` 8-bit fits on **1 GbE**.
- **NMOS mDNS firewall**: Allow `Win2110Control.exe` on **UDP 5353** (mDNS), **TCP 8081** (NMOS HTTP), and **UDP 319/320** (PTP) in Windows Firewall on Private networks.

## Rebuilding

- Engine (MSVC C++20, static `/MT`): `engine\build_engine.bat`
- Control Panel (.NET 10 WPF + ASP.NET Core): `dotnet build gui\Win2110Control.csproj -c Release`
