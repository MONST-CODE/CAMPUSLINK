// Connection features that make CAMPUSLINK usable day to day (0.6): joining networks that have no
// Windows profile yet, CAMPUSLINK's own Internet check, and bounded automatic reconnection.
// Pure policy only: no Win32 here, so everything below is unit-tested with mock backends.
#include "campuslink/network.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace campuslink::net {
namespace {
std::string xml_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += c;
        }
    }
    return out;
}
// Raw SSID octets as uppercase hex, reversing the scanner's \xNN escapes. Empty on malformed input.
std::optional<std::string> ssid_hex(std::string_view escaped) {
    std::string hex;
    std::size_t octets{};
    for (std::size_t i = 0; i < escaped.size();) {
        unsigned value = static_cast<unsigned char>(escaped[i++]);
        if (value == '\\') {
            if (i + 3 > escaped.size() || escaped[i] != 'x') return std::nullopt;
            const auto parsed = std::from_chars(escaped.data() + i + 1, escaped.data() + i + 3, value, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != escaped.data() + i + 3) return std::nullopt;
            i += 3;
        }
        if (++octets > 32) return std::nullopt;
        char pair[3]{};
        std::snprintf(pair, sizeof pair, "%02X", value & 0xffu);
        hex += pair;
    }
    if (!octets) return std::nullopt;
    return hex;
}
bool is_hex64(std::string_view key) {
    return key.size() == 64 && std::all_of(key.begin(), key.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}
std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}
} // namespace

// ---- Profiles ------------------------------------------------------------------------------------
KeyProblem check_key(WifiAuth auth, std::string_view key) {
    if (!needs_key(auth)) return KeyProblem::none;
    if (key.empty()) return KeyProblem::empty;
    if (auth == WifiAuth::wpa2_personal && is_hex64(key)) return KeyProblem::none;
    if (key.size() < 8) return KeyProblem::too_short;
    if (key.size() > 63) return KeyProblem::too_long;
    for (const char c : key) if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126) return KeyProblem::invalid_character;
    return KeyProblem::none;
}
std::string profile_name_for(std::string_view escaped_ssid) { return display_ssid(escaped_ssid); }
std::optional<std::string> profile_xml(std::string_view escaped_ssid, WifiAuth auth, std::string_view key, bool auto_connect) {
    if (!can_create_profile(auth) || check_key(auth, key) != KeyProblem::none) return std::nullopt;
    const auto hex = ssid_hex(escaped_ssid);
    const auto name = profile_name_for(escaped_ssid);
    if (!hex || name.empty() || name.size() > 255) return std::nullopt;
    const char* authentication = auth == WifiAuth::open ? "open" : auth == WifiAuth::wpa2_personal ? "WPA2PSK" : "WPA3SAE";
    std::string xml = "<?xml version=\"1.0\"?>\n<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">\n";
    xml += "<name>" + xml_escape(name) + "</name>\n";
    xml += "<SSIDConfig><SSID><hex>" + *hex + "</hex></SSID></SSIDConfig>\n";
    xml += "<connectionType>ESS</connectionType>\n";
    xml += std::string("<connectionMode>") + (auto_connect ? "auto" : "manual") + "</connectionMode>\n";
    xml += "<MSM><security><authEncryption><authentication>";
    xml += authentication;
    xml += std::string("</authentication><encryption>") + (auth == WifiAuth::open ? "none" : "AES") + "</encryption><useOneX>false</useOneX></authEncryption>";
    if (needs_key(auth)) {
        xml += std::string("<sharedKey><keyType>") + (is_hex64(key) && auth == WifiAuth::wpa2_personal ? "networkKey" : "passPhrase") +
            "</keyType><protected>false</protected><keyMaterial>";
        auto escaped = xml_escape(key);
        xml += escaped;
        wipe(escaped);
        xml += "</keyMaterial></sharedKey>";
    }
    xml += "</security></MSM>\n</WLANProfile>\n";
    return xml;
}
void wipe(std::string& secret) noexcept {
    volatile char* p = secret.data();
    for (std::size_t i = 0; i < secret.size(); ++i) p[i] = 0;
    secret.clear();
}
WifiResult connect_new_network(Backend& backend, const Bss& selected, Discovery scan, std::stop_token stop, WifiPolicy policy, NewNetwork request) {
    struct Wipe { std::string& s; ~Wipe() { wipe(s); } } guard{request.key};
    WifiResult invalid;
    invalid.status = WifiStatus::invalid;
    invalid.finished = Clock::now();
    if (!selected.profile.empty() || !can_create_profile(selected.auth) || selected.ssid.empty()) return invalid;
    auto xml = profile_xml(selected.ssid, selected.auth, request.key, request.auto_connect);
    if (!xml) return invalid;
    struct WipeXml { std::string& s; ~WipeXml() { wipe(s); } } xml_guard{*xml};
    if (stop.stop_requested()) { invalid.status = WifiStatus::cancelled; return invalid; }
    const auto name = profile_name_for(selected.ssid);
    if (auto error = backend.add_profile(selected.interface_id, *xml)) {
        WifiResult r;
        r.status = WifiStatus::failed;
        r.finished = Clock::now();
        error->wifi_failure = WifiFailure::profile;
        r.attempts.push_back({selected, std::move(error), {}, WifiReason::selected});
        return r;
    }
    // The new profile applies to every access point of this network seen by the same adapter.
    for (auto& b : scan.bss)
        if (b.interface_id == selected.interface_id && b.ssid == selected.ssid && b.security == selected.security && b.profile.empty()) b.profile = name;
    auto target = selected;
    target.profile = name;
    auto result = connect_wifi(backend, target, scan, WifiMode::assisted, stop, std::move(policy));
    result.profile_created = true;
    const bool usable = result.status == WifiStatus::internet_reported || result.status == WifiStatus::portal ||
                        result.status == WifiStatus::local_link || result.status == WifiStatus::ip_pending;
    // Nothing is left behind unless it worked: withdraw a profile the network rejected (wrong key,
    // incompatible security) or that never reached a link, so Windows does not keep retrying it.
    if (!usable) result.profile_removed = !backend.remove_profile(selected.interface_id, name).has_value();
    return result;
}

// ---- Internet check ------------------------------------------------------------------------------
std::string sanitize_portal_url(std::string_view url) {
    while (!url.empty() && (url.front() == ' ' || url.front() == '\t')) url.remove_prefix(1);
    while (!url.empty() && (url.back() == ' ' || url.back() == '\t' || url.back() == '\r')) url.remove_suffix(1);
    if (url.size() > 1024) return {};
    const auto scheme = lower(url.substr(0, std::min<std::size_t>(url.size(), 8)));
    const std::size_t host_at = scheme.starts_with("https://") ? 8 : scheme.starts_with("http://") ? 7 : 0;
    if (!host_at || url.size() <= host_at) return {};
    const char first = url[host_at];
    if (first == '/' || first == '?' || first == '#' || first == '@') return {};
    for (const char c : url) if (static_cast<unsigned char>(c) <= 32 || static_cast<unsigned char>(c) >= 127 || c == '"' || c == '<' || c == '>' || c == '\\') return {};
    return std::string(url);
}
ProbeResponse classify_probe_response(std::string_view response) {
    ProbeResponse out;
    if (!response.starts_with("HTTP/1.")) return out;
    const auto line_end = response.find("\r\n");
    if (line_end == response.npos || line_end < 12) return out;
    unsigned status{};
    const auto code = response.substr(9, 3);
    if (std::from_chars(code.data(), code.data() + 3, status).ec != std::errc{}) return out;
    const auto header_end = response.find("\r\n\r\n");
    const auto headers = response.substr(0, header_end == response.npos ? response.size() : header_end);
    const auto body = header_end == response.npos ? std::string_view{} : response.substr(header_end + 4);
    if (status == 200) {
        // Exact body Windows' probe returns. A portal that answers 200 with its own page is a portal.
        auto trimmed = body;
        while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\r' || trimmed.back() == ' ')) trimmed.remove_suffix(1);
        out.verdict = trimmed == probe_body ? InternetVerdict::internet : InternetVerdict::portal;
        return out;
    }
    if (status >= 300 && status < 400) {
        out.verdict = InternetVerdict::portal;
        std::size_t at = line_end + 2;
        while (at < headers.size()) {
            const auto end = std::min(headers.find("\r\n", at), headers.size());
            const auto line = headers.substr(at, end - at);
            if (line.size() > 9 && lower(line.substr(0, 9)) == "location:") { out.portal_url = sanitize_portal_url(line.substr(9)); break; }
            at = end + 2;
        }
        return out;
    }
    // 511 Network Authentication Required (RFC 6585) is the standard captive-portal answer.
    if (status == 511) { out.verdict = InternetVerdict::portal; return out; }
    return out;
}
std::optional<double> median_of(std::vector<double> v) {
    if (v.empty()) return std::nullopt;
    std::sort(v.begin(), v.end());
    const auto n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}
std::optional<double> jitter_of(const std::vector<double>& v) {
    if (v.size() < 2) return std::nullopt;
    double sum{};
    for (std::size_t i = 1; i < v.size(); ++i) sum += std::abs(v[i] - v[i - 1]);
    return sum / static_cast<double>(v.size() - 1);
}

// ---- Keep connected ------------------------------------------------------------------------------
Clock::duration keep_backoff(unsigned failures) {
    using namespace std::chrono;
    if (failures >= 5) return minutes(5);
    return seconds(10) * (1u << failures);
}
KeepAction keep_decide(const KeepTarget& target, KeepState& state, const Interface* adapter, std::optional<InternetVerdict> latest, Clock::time_point now) {
    if (!adapter || !adapter->wireless || target.ssid.empty()) return KeepAction::none;
    const bool on_target = adapter->associated && adapter->ssid == target.ssid && (target.profile.empty() || adapter->profile == target.profile);
    if (adapter->associated && !on_target) return KeepAction::other_network;
    if (!adapter->associated) {
        state.internet_misses = 0;
        if (state.lost_since == Clock::time_point{}) state.lost_since = now;
        if (now - state.lost_since < keep_grace) return KeepAction::wait_windows;
        return now >= state.next_try ? KeepAction::reconnect : KeepAction::backoff;
    }
    state.lost_since = {};
    if (!latest) return KeepAction::none; // no new check since the last decision
    switch (*latest) {
    case InternetVerdict::internet: state.internet_misses = 0; state.failures = 0; return KeepAction::none;
    case InternetVerdict::portal: state.internet_misses = 0; return KeepAction::portal;
    case InternetVerdict::not_run: return KeepAction::none;
    case InternetVerdict::no_address: case InternetVerdict::dns_failed: case InternetVerdict::unreachable: break;
    }
    if (++state.internet_misses < keep_internet_misses) return KeepAction::none;
    if (now < state.next_try) return KeepAction::backoff;
    state.internet_misses = 0;
    return KeepAction::reassociate;
}
void keep_record(KeepState& state, bool success, Clock::time_point now) {
    if (success) { state.failures = 0; state.lost_since = {}; state.internet_misses = 0; state.next_try = now; return; }
    state.next_try = now + keep_backoff(state.failures);
    if (state.failures < 64) ++state.failures;
}

// ---- Multi-path --------------------------------------------------------------------------------
UplinkKind classify_uplink(const Interface& i) {
    if (i.wireless) return UplinkKind::wifi;
    // A phone shared by USB, or a cellular modem, usually appears as an Ethernet-like adapter whose
    // description names the tether. Treat those as metered cellular; a plain NIC is ethernet.
    auto d = lower(i.description + " " + i.name);
    for (const auto* needle : {"rndis", "remote ndis", "ndis based internet", "usb", "iphone", "ipad", "android",
                               "mobile", "cellular", "wwan", "tether", "huawei", "samsung", "xiaomi", "modem"})
        if (d.find(needle) != std::string::npos) return UplinkKind::cellular;
    return UplinkKind::ethernet;
}
std::vector<Uplink> enumerate_uplinks(const Snapshot& snap) {
    std::vector<Uplink> out;
    for (const auto& i : snap.interfaces) {
        if (!i.up || i.kind == "Loopback" || !usable_ipv4(i.address) || !usable_ipv4(i.gateway)) continue;
        // Collapse adapters that share a gateway: that is one real path, not two.
        if (std::any_of(out.begin(), out.end(), [&](const Uplink& u) { return u.gateway == i.gateway; })) continue;
        Uplink u;
        u.interface_id = i.id; u.name = i.name.empty() ? i.description : i.name;
        u.address = i.address; u.gateway = i.gateway; u.index = i.index;
        u.kind = classify_uplink(i);
        u.metered = u.kind == UplinkKind::cellular;
        out.push_back(std::move(u));
    }
    return out;
}
std::vector<UplinkShare> distribute_connections(const std::vector<Uplink>& uplinks, bool allow_metered) {
    // An uplink is usable unless a measurement said it does not reach the Internet.
    std::vector<const Uplink*> usable;
    for (const auto& u : uplinks)
        if (!u.measured || u.verdict == InternetVerdict::internet || u.verdict == InternetVerdict::portal) usable.push_back(&u);
    std::vector<UplinkShare> shares;
    if (usable.empty()) return shares;
    double total{};
    for (const auto* u : usable) {
        // Health score: 1 at <=20 ms, decaying with RTT; halved per lost tenth. Unmeasured = 1.
        double score = 1.0;
        if (u->measured) {
            const double rtt = u->rtt_ms.value_or(60.);
            score = 20.0 / std::max(20.0, rtt);
            if (u->loss_percent) score *= std::max(0.05, 1.0 - *u->loss_percent / 100.0 * 2.0);
        }
        if (u->metered) score *= allow_metered ? 0.5 : 0.1; // backup/overflow only
        score = std::max(score, 0.01);
        shares.push_back({u->interface_id, score, u->kind});
        total += score;
    }
    for (auto& s : shares) s.weight /= total;
    return shares;
}
const UplinkShare* pick_uplink(const std::vector<UplinkShare>& shares, double unit_random) {
    if (shares.empty()) return nullptr;
    const double r = std::clamp(unit_random, 0.0, 0.999999);
    double cumulative{};
    for (const auto& s : shares) { cumulative += s.weight; if (r < cumulative) return &s; }
    return &shares.back();
}
}
