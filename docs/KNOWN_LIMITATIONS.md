# Known limitations

## Validation scope

- Windows Server CI and offscreen SDL rendering cannot replace Windows 11 client, WLAN radio, Dell/AX201, visible display or Vulkan device-loss acceptance. The 0.4.2 hardware checks still marked `NOT_TESTED_ON_HARDWARE` are listed in [WINDOWS11_VALIDATION.md](WINDOWS11_VALIDATION.md#042-additions).
- The local developer build (`scripts/dev-mingw.ps1`, MinGW clang, SDL 3.4) is not the release toolchain. Release packages come from `build.bat` in CI (clang targeting MSVC, pinned SDL 3.2.30).

## Connection assistant

- Windows owns association, credentials, IP configuration and routes. CAMPUSLINK connects with an existing profile, or creates one for open and WPA2/WPA3-Personal networks from a password the user types (handed to `WlanSetProfile`; Windows stores it; CAMPUSLINK keeps no copy). It does not create enterprise (802.1X) profiles and never signs in to captive portals.
- Failure classes come from documented WLAN reason-code ranges reported by Windows. A driver may report a generic code; then the cause is shown as *Not reported* or *Association not confirmed*.
- Internet state combines CAMPUSLINK's own check (0.6) and the Network List Manager (NCSI) report. The check sends, bound to the Wi-Fi address, up to 3 gateway echoes, 2 DNS queries, 4 TCP handshakes and 1 HTTP GET to `www.msftconnecttest.com/connecttest.txt` — Windows' own probe address — per run; it runs after a connection, every 30 s only while the link watch or *Keep me connected* is on, and on demand. A conclusive check (exact probe body, or an intercepted probe) decides; otherwise Windows' report is used. Latency is the TCP handshake time to the probe host, not throughput. A filtered network that blocks this host but not others shows *unreachable*.
- Budgets: association 25 s, address 40 s, Internet report 12 s. On very slow DHCP the association is kept (*address pending*) unless a previously usable link was displaced, in which case that link is restored.
- The assisted start pre-selection uses reported RSSI and band (5/6 GHz preferred by 6 dB above −72 dBm). It is a heuristic, not a throughput or congestion measurement.
- When Windows does not confirm a fresh scan within 8 s, entries heard within the last two minutes are used (BSS host timestamps). A driver that does not fill the timestamp keeps its cached entries.
- IPv4 only; IPv6-only networks are not validated. Multiple Wi-Fi adapters are supported for alternatives only when Windows reports distinct, idle physical devices.

## Connection-first (0.5)

- Per-network memory keys on SSID + security, not location: two different networks that share a name and security are merged. It is stored locally, holds no credentials, and is user-clearable. A remembered best access point is used as the start only when still in range above −80 dBm and with more successes than failures.
- Channel density is an access-point count on the channel (a crude congestion proxy), used only as a deterministic tiebreak between equal signals — not airtime or measured load.
- The multi-access-point sweep is bounded (`wifi_sweep_cap`); it trades a longer operation for more chances and is opt-in per connection.
- The link watch samples every ~4 s on a separate thread and proposes a roam only when the current link is at or below −70 dBm and a same-network access point improves RSSI by at least 12 dB, and only when a scan is still fresh (< 2 min). It never scans or connects on its own; "Stay" suppresses proposals for 5 minutes. RSSI is a reported value, not a throughput or stability guarantee. The watch is session-only (not persisted) and off by default.

## Keep connected and new networks (0.6)

- *Keep me connected* is session-only and off by default. It reconnects only to the network it was enabled on, never to another one, and stops when the adapter joins a different network. Backoff 10 s, 20 s, 40 s, 80 s, 160 s, then every 5 min. A reconnection scans first, so a dense site may take up to ~15 s before the attempt.
- A wrong password, an incompatible profile or an attempt that never reaches a link removes the profile CAMPUSLINK created. Passphrases must be 8–63 printable ASCII characters (or 64 hex digits for WPA2).
- Profile creation, the Internet check and automatic reconnection are unit-tested on mocks. On the reference PC only the Internet check has been run on a live link (`--internet-check`, 2026-12-04: verdict internet, 4/4 handshakes); profile creation and reconnection on real networks are `NOT_TESTED_ON_HARDWARE`.
- One radio: the strategists rank access points; they do not associate, add throughput or obtain additional addresses. Higher throughput than the best single access point requires a second real path (ADR 0004, Track 2, deferred).

## Multi-path (0.7, ADR 0004 Track 2)

- An uplink is counted only when it is a distinct physical adapter that is up with a usable IPv4 address and gateway; adapters reporting the same gateway are collapsed to one. Classification (Wi-Fi / Ethernet / cellular-tether) uses the adapter type and description and can mislabel an unusual device; it never affects correctness, only the label and the metered default.
- `distribute_connections` is a pure, unit-tested planner. The local proxy that actually binds each outbound connection to the chosen interface is not yet shipped, so aggregation is not yet carried on live traffic in this build; uplink detection, measurement and the plan are. Enumeration/measurement were exercised on the reference PC (`--uplinks`, one Wi-Fi uplink, internet verified); the two-uplink path is `NOT_TESTED_ON_HARDWARE`.
- One radio is one path: several IP addresses obtained on a single network (by any means) share the same airtime and add no throughput, so multiplying addresses is out of scope; real added throughput requires a genuinely separate uplink. Single-stream splitting and transparent whole-system aggregation need MPTCP or a self-hosted gateway (Track 3), not built.

## Research lab

- Physical CLP1 trials are IPv4-only and manually authorized per exact BSSID/profile; up to four candidates can be queued; shared devices are serialized. CLP1 rate includes protocol RTT; no wide-area or long-duration stability claim.
- Dual-STA is read-only. No relay, gateway, multipath transport or system-wide aggregation is deployed; scheduler comparisons are offline models (see ADR 0002 and ADR 0003).
- WLAN role concurrency, several channel-width details and Wi-Fi Direct/secondary STA combinations are unknown. The PnP/IP Helper inventory does not list disabled devices without an interface.
- The capacity profiler samples process RSS; transient peaks can be missed. The configured client limit is not an observed maximum.

## Rendering and performance

- Measured: minimized idle CPU and offscreen UI build cost (see [PERF_0.4.2](reports/PERF_0.4.2.md)). Visible-window frame pacing on a GPU is not measured.
- The SDL software renderer fallback fills more pixels in 0.4.2 (cards, rounded corners): offscreen software frames are slower than 0.4.1 while UI logic cost is unchanged within 0.03 ms. Vulkan is unaffected.
- No bitwise build reproducibility or separate PDB ZIP is asserted.
