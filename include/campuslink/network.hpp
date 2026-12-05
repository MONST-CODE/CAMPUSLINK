#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <stop_token>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace campuslink::net {
using Clock = std::chrono::steady_clock;
// Coarse failure class. It decides what the assistant may try next:
// only radio/association problems justify another access point of the same network.
enum class WifiFailure {
    unspecified,
    request,                 // Windows refused the request (WlanConnect error)
    association_unconfirmed, // no confirmed association, cause not reported
    ip_unconfirmed,          // associated, IPv4/gateway not yet usable
    authentication,          // security/802.1X negotiation failed (wrong key, EAP, ...)
    profile,                 // saved profile unusable or incompatible with this network
    radio,                   // access point not reachable / association rejected or timed out
};
// True when another BSSID of the same network can reasonably change the outcome.
constexpr bool retry_elsewhere(WifiFailure f) {
    return f == WifiFailure::association_unconfirmed || f == WifiFailure::radio;
}
struct Error {
    std::string operation; unsigned code{}; std::string detail; bool request_unsettled{}; WifiFailure wifi_failure{};
    unsigned wlan_reason{};   // WLAN_REASON_CODE reported by Windows, 0 if none
    std::string os_message{}; // WlanReasonCodeToString text in the Windows display language
};
// Map a Windows WLAN_REASON_CODE (documented L2 reason ranges) to a failure class.
WifiFailure classify_wlan_reason(unsigned reason);
// Wi-Fi SSIDs are raw octets. The scanner stores them as printable ASCII with \xNN escapes
// so they round-trip into WlanConnect. For display, decode the escapes and keep valid UTF-8.
std::string display_ssid(std::string_view escaped);
struct SecondarySta { std::string id; unsigned state{}; };
struct Interface {
    std::string id, name, description, kind, hardware_id, manufacturer, driver, provider, driver_date;
    std::string address, gateway, dns;
    std::string ssid, bssid, profile, phy, radio;
    std::string device_instance, active_role, documented_radio, current_phy, wlan_interface_type;
    std::optional<unsigned> channel;
    std::optional<Error> secondary_sta_query;
    std::vector<SecondarySta> secondary_sta;
    std::optional<bool> secondary_synchronized;
    unsigned secondary_sta_bytes{};
    std::optional<unsigned> desired_bssids;
    std::optional<bool> mfp_capable, dot11d_capable, hosted_network_capable;
    bool hardware_interface{}, secondary_sta_reported{}, wlan_idle{};
    unsigned index{};
    bool wireless{}, up{}, associated{}, dhcp{};
    double rx_mbps{}, tx_mbps{};
    std::optional<int> rssi;
};
// Authentication Windows reports for a visible network (WLAN_AVAILABLE_NETWORK default algorithm).
// Only open and WPA2/WPA3-Personal networks can get a profile created by CAMPUSLINK; enterprise
// (802.1X, e.g. eduroam), OWE and legacy WEP/WPA1 stay with Windows' own connection flow.
enum class WifiAuth { unknown, open, wpa2_personal, wpa3_personal, enterprise, owe, legacy };
struct Bss {
    std::string interface_id, ssid, bssid, security, profile;
    int rssi{};
    unsigned mhz{}, channel{};
    bool infrastructure{true};
    WifiAuth auth{WifiAuth::unknown};
};
struct Snapshot { std::vector<Interface> interfaces; std::vector<Error> errors; };
// cached: Windows did not confirm a fresh scan for at least one adapter; its recent list was used.
// stale_dropped: entries ignored because Windows last heard them more than two minutes ago.
struct Discovery { std::vector<Bss> bss; std::vector<Error> errors; bool cached{}; unsigned stale_dropped{}; };
struct Distribution {
    unsigned count{};
    std::optional<double> mean, median, p95, minimum, maximum;
};
struct TransferSeries {
    unsigned bytes{}, attempts{};
    std::vector<double> up, down;
};
Distribution summarize(std::vector<double>);
struct Observation {
    std::optional<double> stability, repeatability, down_mbps, latency_ms, loss_percent, jitter_ms, up_mbps, dns_ms;
    unsigned attempts{}, replies{}, bytes{};
    bool gateway_replied{}, endpoint_verified{};
    std::vector<float> latency_history;
    std::optional<Error> error;
    std::vector<TransferSeries> transfers;
    std::vector<double> dns_history;
    Distribution rtt_distribution, dns_distribution;
    bool sample_complete{};
};
void summarize_observation(Observation&);
struct Score {
    std::array<std::optional<double>, 5> components;
    double points{}, coverage{};
    unsigned samples{};
    bool eligible{};
};
inline constexpr std::array base_weights{30., 25., 20., 15., 10.};
Score score(const Observation&, std::array<double, 5> weights = base_weights);
struct Candidate {
    Bss bss;
    Observation observation;
    Score rating;
    Clock::time_point observed;
    std::string method{};
    Clock::time_point measurement_start{};
    bool host_validated{};
};
Score candidate_score(const Candidate&, std::array<double, 5> weights = base_weights);
std::vector<Candidate> rank(std::vector<Candidate> candidates, Clock::time_point now);
bool should_switch(const Candidate&, const Candidate&, Clock::time_point now, Clock::time_point last_switch);
struct Scope {
    std::string profile, bssid, endpoint, dns_name;
    unsigned port{}, repetitions{}, bytes{}, timeout_ms{}, cooldown_s{};
    bool rollback{};
    std::vector<unsigned> sizes;
    unsigned transfer_repetitions{2}, settle_ms{400};
    bool require_gateway_reply{};
    std::string method() const;
    std::vector<unsigned> transfer_sizes() const;
    bool valid() const;
    bool allows(const Bss&) const;
};
Scope parse_scope(std::string_view);
std::vector<Scope> parse_scopes(std::string_view);
struct Experiment { Scope scope; Bss candidate; };
std::vector<std::vector<std::size_t>> experiment_waves(const std::vector<Experiment>&, const Snapshot&);
bool usable_ipv4(std::string_view);
struct Diagnostic { std::string step, status, detail; };
std::vector<Diagnostic> diagnose(const Interface*, bool detected, const Observation*);
// Windows-reported evidence for one adapter (Network List Manager / NCSI).
// It is not an active Internet test run by CAMPUSLINK.
enum class Reachability { unknown, local_only, internet, portal };
enum class WifiMode { normal, assisted };
struct WifiTiming {
    std::optional<std::chrono::milliseconds> association, usable, internet_reported;
};
// Engine-confirmed progress. The UI shows these stages; it never invents one.
enum class WifiStage { preparing, associating, obtaining_address, checking_internet, restoring };
struct WifiProgress {
    WifiStage stage{WifiStage::preparing};
    unsigned attempt{}, attempts{};  // 1-based attempt index within the plan
    std::string bssid;
};
using WifiProgressSink = std::function<void(const WifiProgress&)>;
// Bounded native waits. Association covers authentication; address covers DHCP and
// gateway stability once the association is confirmed.
struct WifiBudget {
    std::chrono::milliseconds association{std::chrono::seconds(25)};
    std::chrono::milliseconds address{std::chrono::seconds(40)};
    std::chrono::milliseconds internet{std::chrono::seconds(12)};
};
// Active, low-volume Internet check run by CAMPUSLINK on one adapter, bound to its address:
// gateway echo, one DNS A query to the adapter's resolver, a few TCP handshakes and one HTTP GET
// to Windows' own connectivity probe (www.msftconnecttest.com/connecttest.txt). It measures the
// current link; it is not a throughput test.
enum class InternetVerdict { not_run, no_address, dns_failed, unreachable, portal, internet };
struct InternetCheck {
    InternetVerdict verdict{InternetVerdict::not_run};
    std::optional<double> gateway_ms, dns_ms, rtt_ms, jitter_ms; // rtt: median TCP handshake to the probe host
    unsigned rtt_attempts{}, rtt_replies{};
    std::string portal_url;   // validated http(s) redirect target reported by the probe, if any
    Clock::time_point at{};
};
inline constexpr std::string_view probe_host = "www.msftconnecttest.com";
inline constexpr std::string_view probe_path = "/connecttest.txt";
inline constexpr std::string_view probe_body = "Microsoft Connect Test";
// Classify a raw HTTP/1.x response to the probe request. Pure; unit-tested.
struct ProbeResponse { InternetVerdict verdict{InternetVerdict::unreachable}; std::string portal_url; };
ProbeResponse classify_probe_response(std::string_view response);
// Accept only a bounded, printable http:// or https:// URL; anything else becomes empty.
std::string sanitize_portal_url(std::string_view url);
// Median and mean absolute successive difference of samples, for the link check summary.
std::optional<double> median_of(std::vector<double>);
std::optional<double> jitter_of(const std::vector<double>&);
struct Backend {
    virtual ~Backend() = default;
    // Create a Windows profile from profile XML (Windows stores and protects the key; CAMPUSLINK
    // keeps no copy) and remove one CAMPUSLINK created when it proved unusable.
    virtual std::optional<Error> add_profile(const std::string& /*interface_id*/, const std::string& /*xml*/) {
        return Error{"WlanSetProfile", 50, "Profile creation is not supported on this platform"};
    }
    virtual std::optional<Error> remove_profile(const std::string& /*interface_id*/, const std::string& /*profile*/) {
        return Error{"WlanDeleteProfile", 50, "Profile removal is not supported on this platform"};
    }
    virtual std::optional<Error> disconnect(const std::string& /*interface_id*/) {
        return Error{"WlanDisconnect", 50, "Disconnect is not supported on this platform"};
    }
    virtual InternetCheck check_internet(const Interface&, std::stop_token) { return {}; }
    virtual Snapshot inspect(std::stop_token) = 0;
    virtual Discovery scan(std::stop_token) = 0;
    virtual std::optional<Error> connect(const Bss&, std::stop_token) = 0;
    virtual std::optional<Error> connect_profile(const Bss&, std::stop_token) = 0;
    // Request one association. On ip_unconfirmed the association is left in place:
    // Windows keeps negotiating the address and the caller decides what to report.
    virtual std::optional<Error> request_wifi(const Bss& b, WifiMode mode, std::stop_token stop, WifiTiming&,
                                              const WifiBudget& = {}, const WifiProgressSink& = {}) {
        return mode == WifiMode::assisted ? connect(b, stop) : connect_profile(b, stop);
    }
    virtual Reachability reachability(const Interface&) { return Reachability::unknown; }
    virtual Observation measure(const Interface&, const Scope&, std::stop_token) = 0;
};
struct Handoff { std::string state; bool rolled_back{}; std::optional<Error> error; std::optional<Candidate> measured; };
Handoff select(Backend&, const Scope&, const Bss&, std::stop_token);
// Authorized active measurement of a current association. Never requests a link change.
Handoff observe_path(Backend&, const Scope&, std::string_view interface_id, std::stop_token);
// ip_pending: associated, Windows still negotiating IPv4; the association is kept.
// portal: Windows reports a captive portal (web sign-in) on the connected adapter.
enum class WifiStatus { invalid, cancelled, failed, recovery_failed, request_unsettled, local_link, internet_reported, ip_pending, portal };
inline constexpr unsigned wifi_max_attempts = 4;
inline constexpr unsigned wifi_default_attempts = 3;
inline constexpr unsigned wifi_sweep_cap = 6; // bound a full same-SSID sweep so total time stays bounded
inline constexpr auto wifi_scan_ttl = std::chrono::minutes(2);
struct WifiHistory {
    Bss candidate;
    Clock::time_point observed;
    bool success{};
};
// Per-network memory (ADR 0004): what worked for one network identity (SSID + security).
// Persisted locally, user-clearable. It is NOT a location: two networks that share a name and
// security are merged. It biases candidate selection toward known-good evidence, never fabricates.
struct NetworkRecord {
    std::string ssid, security, best_bssid;
    unsigned successes{}, failures{};
    bool portal_seen{};
    std::optional<unsigned> assoc_ms, dhcp_ms; // smoothed last observed timings, for display
    long long last_seen{};                     // epoch seconds, for display and pruning
};
inline bool record_trusts(const NetworkRecord& r, std::string_view bssid) {
    return !r.best_bssid.empty() && r.best_bssid == bssid && r.successes > r.failures;
}
struct WifiPolicy {
    unsigned max_attempts{wifi_default_attempts};
    Clock::time_point scanned_at{}; // When provided, the scan must be fresh when the operation starts.
    std::span<const WifiHistory> history{};
    WifiBudget budget{};
    WifiProgressSink progress{};
    std::optional<NetworkRecord> memory{}; // known-good evidence for the selected network, if any
    bool sweep{};                           // try every saved access point of the SSID, not just a few
};
// known_good: this exact access point reached a usable link before (persistent memory).
// less_congested: equal signal, fewer other access points share the channel (AP density, not load).
enum class WifiReason { selected, independent_idle, previous_success, avoid_recent_failure, signal, known_good, less_congested };
struct WifiAttempt {
    Bss candidate;
    std::optional<Error> error;
    WifiTiming timing;
    WifiReason reason{};
};
struct WifiResult {
    WifiStatus status{WifiStatus::invalid};
    std::optional<Interface> link;
    std::vector<WifiAttempt> attempts;
    Reachability evidence{Reachability::unknown};
    std::optional<InternetCheck> check;      // CAMPUSLINK's own active check of the resulting link
    bool restored{}, recovery_attempted{};
    bool profile_created{}, profile_removed{}; // new-network flow: profile added, then withdrawn on failure
    Clock::time_point finished{};
    std::chrono::milliseconds elapsed{};
};
// Explainable pre-selection of the assisted starting access point among saved, infrastructure
// candidates. 5/6 GHz gets a 6 dB preference when its reported signal is at least -72 dBm (less
// crowded spectrum, wider channels); otherwise the strongest reported signal wins. This is a
// heuristic on scan data, not a throughput measurement.
// known_good: the network's remembered best access point is in range with adequate signal.
enum class StartReason { strongest, wider_band, known_good };
struct StartChoice { std::size_t index{}; StartReason reason{}; };
std::optional<StartChoice> recommend_start(std::span<const Bss> candidates, const NetworkRecord* memory = nullptr);
// Number of other access points sharing each candidate's channel in the same scan. A coarse
// density proxy (not airtime or load), used only as a deterministic tiebreak between equal signals.
unsigned channel_density(const Discovery&, const Bss&);
std::vector<Bss> wifi_plan(const Bss& selected, const Discovery&, const Snapshot&, WifiMode, WifiPolicy = {}, Clock::time_point = Clock::now());
WifiResult connect_wifi(Backend&, const Bss& selected, const Discovery&, WifiMode, std::stop_token, WifiPolicy = {});

// ---- Networks without a Windows profile -------------------------------------------------------
constexpr bool can_create_profile(WifiAuth a) {
    return a == WifiAuth::open || a == WifiAuth::wpa2_personal || a == WifiAuth::wpa3_personal;
}
constexpr bool needs_key(WifiAuth a) { return a == WifiAuth::wpa2_personal || a == WifiAuth::wpa3_personal; }
enum class KeyProblem { none, empty, too_short, too_long, invalid_character };
// WPA2/WPA3-Personal passphrase: 8..63 printable ASCII; WPA2 also accepts a 64-digit hex key.
KeyProblem check_key(WifiAuth, std::string_view key);
// Profile name CAMPUSLINK gives a network: its readable SSID (UTF-8, controls replaced).
std::string profile_name_for(std::string_view escaped_ssid);
// WLANProfile v1 XML for an open or WPA2/WPA3-Personal network. The SSID is written as hex so
// any octets round-trip. Returns nothing for an unsupported auth or an invalid key.
std::optional<std::string> profile_xml(std::string_view escaped_ssid, WifiAuth, std::string_view key, bool auto_connect);
// Overwrite a secret in memory before releasing it.
void wipe(std::string&) noexcept;
struct NewNetwork { std::string key; bool auto_connect{true}; };
// Create the profile, connect with assistance, keep the profile on any usable link, and withdraw it
// when the network rejected it (wrong key, incompatible profile) or nothing was ever associated.
// `request.key` is wiped before returning.
WifiResult connect_new_network(Backend&, const Bss& selected, Discovery scan, std::stop_token, WifiPolicy, NewNetwork request);

// ---- Keep connected (automatic, bounded reconnection) -----------------------------------------
// The network the user asked CAMPUSLINK to keep. Nothing here runs without that explicit choice.
struct KeepTarget { std::string interface_id, ssid, profile, security; };
struct KeepState {
    unsigned failures{};              // consecutive unsuccessful reconnections (drives the backoff)
    unsigned internet_misses{};       // consecutive failed Internet checks while associated
    Clock::time_point lost_since{};   // first observation of the adapter without this network
    Clock::time_point next_try{};     // no reconnection before this instant
};
enum class KeepAction {
    none,
    wait_windows,   // link lost very recently: give Windows' own auto-connect a chance first
    reconnect,      // adapter idle: scan and reconnect to the kept network
    reassociate,    // associated but Internet repeatedly unreachable: move to another AP / rejoin
    portal,         // sign-in required: nothing to retry, the user must sign in
    other_network,  // the adapter is on another network (user's choice): stop keeping
    backoff,        // a reconnection is due but the backoff has not elapsed
};
inline constexpr auto keep_grace = std::chrono::seconds(8);
inline constexpr unsigned keep_internet_misses = 3;
// 10 s, 20 s, 40 s, 80 s, 160 s, then every 5 minutes.
Clock::duration keep_backoff(unsigned failures);
KeepAction keep_decide(const KeepTarget&, KeepState&, const Interface* adapter, std::optional<InternetVerdict> latest, Clock::time_point now);
void keep_record(KeepState&, bool success, Clock::time_point now);

// ---- Multi-path (ADR 0004 Track 2) ------------------------------------------------------------
// Aggregation combines SEVERAL REAL, INDEPENDENT uplinks. It never multiplies one radio: a single
// Wi-Fi card is one path. Real throughput above the best single path needs a genuine second uplink
// (phone USB tether, a second Wi-Fi/USB adapter, Ethernet). Every uplink here is a distinct physical
// adapter with its own usable IPv4 address and gateway; extra addresses claimed on one network
// share its airtime and add no throughput, so they are out of scope here. This is the
// application-level, no-privilege mode: connections are spread
// across uplinks (and failed over). Byte-level splitting of one stream and whole-system transparent
// aggregation need MPTCP or a self-hosted gateway and stay Track 3.
enum class UplinkKind { wifi, ethernet, cellular, other };
struct Uplink {
    std::string interface_id, name, address, gateway;
    unsigned index{};
    UplinkKind kind{UplinkKind::other};
    bool metered{};                       // cellular/tether: data may be capped; used as overflow unless allowed
    std::optional<InternetVerdict> verdict; // filled by a measurement pass, if any
    std::optional<double> rtt_ms, loss_percent;
    bool measured{};
    bool reaches_internet() const { return verdict == InternetVerdict::internet; }
};
UplinkKind classify_uplink(const Interface&);
// Every distinct physical adapter that is up with a usable IPv4 address and gateway. Two adapters
// that report the same gateway (e.g. the same uplink seen twice) are collapsed to one.
std::vector<Uplink> enumerate_uplinks(const Snapshot&);
// Aggregation is only meaningful with at least two independent uplinks (distinct gateways).
inline bool aggregation_possible(const std::vector<Uplink>& u) { return u.size() >= 2; }
// How the next connections should be spread across usable uplinks. Weight favours low RTT and low
// loss; a metered uplink gets a small share (overflow/backup) unless allow_metered. Weights sum to
// 1. An unmeasured uplink is treated as healthy until a measurement says otherwise. With one usable
// uplink the result is that single path at weight 1; with none it is empty.
struct UplinkShare { std::string interface_id; double weight{}; UplinkKind kind{}; };
std::vector<UplinkShare> distribute_connections(const std::vector<Uplink>&, bool allow_metered);
// Pick one uplink for the next single connection from a cumulative-weight draw in [0,1).
const UplinkShare* pick_uplink(const std::vector<UplinkShare>&, double unit_random);
// Propose (never perform) moving the current association to a clearly stronger access point of the
// same saved network. Returns a suggestion only when the active link is at or below weak_floor_dbm
// AND an eligible access point improves RSSI by at least min_gain_db (hysteresis). The caller proposes.
struct RoamSuggestion { Bss target; int from_rssi{}; int to_rssi{}; };
std::optional<RoamSuggestion> suggest_roam(const Interface& active, const Discovery&, const Snapshot&,
                                           int weak_floor_dbm, int min_gain_db);
Backend& platform();
std::optional<Error> loopback_protocol(unsigned port);
}
