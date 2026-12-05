#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "campuslink/ui.hpp"
#include "campuslink/build_info.hpp"
#include "campuslink/network.hpp"
#include "campuslink/simulation.hpp"

#include <cstdio>
#include <charconv>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef CAMPUSLINK_VERSION
#error The build must define CAMPUSLINK_VERSION from VERSION.
#endif
#define CL_STRINGIFY_IMPL(value) #value
#define CL_STRINGIFY(value) CL_STRINGIFY_IMPL(value)

namespace {
constexpr int width = 960;
constexpr int height = 600;

struct SdlLifetime {
    ~SdlLifetime() { SDL_Quit(); }
};

int sdl_error(const char* operation) {
    std::fprintf(stderr, "%s: %s\n", operation, SDL_GetError());
    return 1;
}

int run(bool self_test) {
    const int runtime_version = SDL_GetVersion();
    if (runtime_version != SDL_VERSION) {
        std::fprintf(stderr, "SDL runtime/header mismatch: %d != %d\n", runtime_version, SDL_VERSION);
        return 1;
    }
    if (self_test && !SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE)) {
        return sdl_error("SDL_SetHintWithPriority");
    }
    const SdlLifetime lifetime;
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return sdl_error("SDL_Init(video)");
    }
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window{
        SDL_CreateWindow("CAMPUSLINK " CL_STRINGIFY(CAMPUSLINK_VERSION) " | SDL3 startup", width, height,
                         SDL_WINDOW_RESIZABLE | (self_test ? SDL_WINDOW_HIDDEN : 0)),
        SDL_DestroyWindow};
    if (!window) {
        return sdl_error("SDL_CreateWindow");
    }

    if (self_test) {
        const char* driver = SDL_GetCurrentVideoDriver();
        if (!driver || std::string_view{driver} != "dummy") {
            std::fputs("Self-test requires the offline SDL dummy driver.\n", stderr);
            return 1;
        }
        int actual_width{};
        int actual_height{};
        if (!SDL_GetWindowSize(window.get(), &actual_width, &actual_height)) {
            return sdl_error("SDL_GetWindowSize");
        }
        if (actual_width != width || actual_height != height ||
            (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_HIDDEN) == 0) {
            std::fputs("Unexpected SDL self-test window geometry or visibility.\n", stderr);
            return 1;
        }
        SDL_Event quit{};
        quit.type = SDL_EVENT_QUIT;
        if (!SDL_PushEvent(&quit)) {
            return sdl_error("SDL_PushEvent(quit)");
        }
    }

    for (;;) {
        SDL_Event event{};
        const bool received = self_test ? SDL_WaitEventTimeout(&event, 1000) : SDL_WaitEvent(&event);
        if (!received) {
            return sdl_error(self_test ? "Self-test quit event missing" : "SDL_WaitEvent");
        }
        if (event.type == SDL_EVENT_QUIT ||
            (!self_test && event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
             event.window.windowID == SDL_GetWindowID(window.get()))) {
            break;
        }
    }
    // The window is destroyed before the SDL lifetime ends.
    return 0;
}
}  // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view{argv[1]} == "--version") {
        std::printf("CAMPUSLINK %s | %s | %s | %s | %s\n", campuslink::build::version, campuslink::build::revision,
            campuslink::build::architecture, campuslink::build::system, campuslink::build::configuration); return 0;
    }
    const bool self_test = argc == 2 && std::string_view{argv[1]} == "--self-test";
    const bool graphics = argc == 2 && std::string_view{argv[1]} == "--graphics-smoke";
    const bool ui_test = argc == 2 && std::string_view{argv[1]} == "--ui-smoke";
    if (argc == 2 && std::string_view{argv[1]} == "--profile") {
        try {
            const campuslink::sim::Budget budget;
            const auto profile = campuslink::sim::profile(budget);
            std::printf("LOGICAL_SIMULATION_CAPACITY | limits: %u clients, %u MiB RSS growth budget, %u ms wall, %u ms process CPU\n",
                budget.max_clients, budget.memory_mib, budget.wall_ms, budget.cpu_ms);
            std::puts("clients,transitions,events_per_second,wall_ms,cpu_ms,batch_p95_us,baseline_rss,sampled_peak_rss,sampled_growth,accounted_bytes,status");
            const auto capacity = profile.completed_clients();
            for (const auto& s : profile.samples) {
                std::printf("%u,%u,%.1f,%.3f,%.3f,%.3f,%llu,%llu,%llu,%llu,%s\n", s.clients, s.events,
                    s.elapsed_ms > 0 ? 1000 * s.events / s.elapsed_ms : 0, s.elapsed_ms, s.cpu_ms, s.p95_us,
                    static_cast<unsigned long long>(s.baseline_rss), static_cast<unsigned long long>(s.sampled_peak_rss),
                    static_cast<unsigned long long>(s.sampled_growth), static_cast<unsigned long long>(s.accounted_bytes), s.within_budget ? "PASS" : "BUDGET_STOP");
            }
            std::printf("maximum_completed_within_budgets=%u (offline workload, not radio capacity)\n", capacity);
            std::printf("profile_stop=%s\n", campuslink::sim::name(profile.end).data());
            return capacity ? 0 : 1;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Profiler: %s\n", e.what()); return 1;
        }
    }
    if (argc == 3 && std::string_view{argv[1]} == "--clp1-loopback") {
        const std::string_view text(argv[2]);
        unsigned port{};
        const auto converted = std::from_chars(text.data(), text.data() + text.size(), port);
        if (converted.ec != std::errc{} || converted.ptr != text.data() + text.size() || !port || port > 65535) return 2;
        if (const auto result = campuslink::net::loopback_protocol(port)) {
            std::fprintf(stderr, "%s: %u (%s)\n", result->operation.c_str(), result->code, result->detail.c_str()); return 1;
        }
        std::puts("PASS: native Winsock CLP1 client round trips for 1, 16 and 64 KiB"); return 0;
    }
    if (argc == 2 && std::string_view{argv[1]} == "--inventory-smoke") {
#ifdef _WIN32
        const auto snapshot = campuslink::net::platform().inspect({});
        std::printf("Native inventory: %zu interfaces, %zu diagnostics\n", snapshot.interfaces.size(), snapshot.errors.size());
        for (const auto& e : snapshot.errors) std::printf("%s: %u\n", e.operation.c_str(), e.code);
        return snapshot.interfaces.empty() ? 1 : 0;
#else
        std::fputs("Physical inventory is not available on this platform\n", stderr);
        return 3;
#endif
    }
    if (argc == 2 && std::string_view{argv[1]} == "--internet-check") {
        // Read-only field check of the active Wi-Fi link: low-volume probe, never changes the connection.
        const auto snapshot = campuslink::net::platform().inspect({});
        for (const auto& i : snapshot.interfaces) {
            if (!i.wireless || !i.associated) continue;
            const auto c = campuslink::net::platform().check_internet(i, {});
            constexpr const char* names[]{"not_run", "no_address", "dns_failed", "unreachable", "portal", "internet"};
            const auto num = [](std::optional<double> v) { return v ? std::to_string(static_cast<long long>(*v + 0.5)) : std::string("n/a"); };
            std::printf("INTERNET_CHECK verdict=%s gateway_ms=%s dns_ms=%s rtt_ms=%s jitter_ms=%s handshakes=%u/%u portal_url=%s\n",
                names[static_cast<unsigned>(c.verdict)], num(c.gateway_ms).c_str(), num(c.dns_ms).c_str(), num(c.rtt_ms).c_str(),
                num(c.jitter_ms).c_str(), c.rtt_replies, c.rtt_attempts, c.portal_url.empty() ? "-" : c.portal_url.c_str());
            return c.verdict == campuslink::net::InternetVerdict::internet ? 0 : 1;
        }
        std::fputs("No associated Wi-Fi adapter\n", stderr);
        return 3;
    }
    if (argc == 2 && std::string_view{argv[1]} == "--uplinks") {
        // Read-only: list every real independent uplink and measure each. No connection is changed.
        const auto snapshot = campuslink::net::platform().inspect({});
        const auto uplinks = campuslink::net::enumerate_uplinks(snapshot);
        std::printf("UPLINKS count=%zu aggregation_possible=%s\n", uplinks.size(),
            campuslink::net::aggregation_possible(uplinks) ? "yes" : "no");
        constexpr const char* kinds[]{"wifi", "ethernet", "cellular", "other"};
        constexpr const char* verdicts[]{"not_run", "no_address", "dns_failed", "unreachable", "portal", "internet"};
        std::vector<campuslink::net::Uplink> measured = uplinks;
        for (auto& u : measured) {
            for (const auto& i : snapshot.interfaces) if (i.id == u.interface_id) {
                const auto c = campuslink::net::platform().check_internet(i, {});
                u.verdict = c.verdict; u.rtt_ms = c.rtt_ms; u.measured = true;
                std::printf("  %-8s %-16s gw=%-15s %-11s rtt_ms=%s\n", kinds[static_cast<unsigned>(u.kind)], u.address.c_str(),
                    u.gateway.c_str(), verdicts[static_cast<unsigned>(c.verdict)], u.rtt_ms ? std::to_string(static_cast<long long>(*u.rtt_ms + 0.5)).c_str() : "n/a");
                break;
            }
        }
        const auto shares = campuslink::net::distribute_connections(measured, true);
        for (const auto& sh : shares) std::printf("  plan %-8s %s -> %.0f%%\n", kinds[static_cast<unsigned>(sh.kind)], sh.interface_id.c_str(), sh.weight * 100);
        return uplinks.empty() ? 1 : 0;
    }
    if (argc != 1 && !self_test && !ui_test && !graphics) {
        std::fputs("Usage: CampusLink [--version | --self-test | --ui-smoke | --inventory-smoke | --internet-check | --uplinks | --profile | --graphics-smoke | --clp1-loopback PORT]\n", stderr);
        return 2;
    }
    const int result = self_test ? run(true) : campuslink::ui::run(ui_test || graphics, graphics);
    if (self_test && result == 0) {
        std::printf("PASS: SDL %d runtime, dummy window and quit event\n", SDL_GetVersion());
    }
    if (ui_test && result == 0) std::puts("PASS: SDL dummy + ImGui software rendering, 14 panels and 10 connection states in four language/theme combinations and quit event");
    if (graphics && result == 0) std::puts("PASS: native SDL Vulkan, 14 panels and 10 connection states in four language/theme combinations and quit event");
    return result;
}
