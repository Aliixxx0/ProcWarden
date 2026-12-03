#pragma once

// Terminal colour themes for the CLI. Two looks, deliberately different:
//
//   SETTINGS  cool (cyan headers, yellow values)  -> `procwarden settings|set`
//   LIVE      band-coloured (green..red)          -> `watch`, `status`, `top`
//
// Colour is on when stdout is a TTY. `NO_COLOR` in the environment or
// `--no-color` turns it off; `--color=always` turns it on (that is what the IDE
// terminal and the scenario tests use). Nothing here writes to the terminal by
// itself: every helper returns an empty string when colour is off, so the
// layout is identical either way.

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "pw/ipc/status_table.hpp"

namespace pw {
namespace theme {

enum class Mode { Auto, Always, Never };

inline Mode g_mode = Mode::Auto;  // set once in main()

inline bool enabled() {
    if (g_mode == Mode::Never) return false;
    if (g_mode == Mode::Always) return true;
    if (std::getenv("NO_COLOR") != nullptr) return false;
    return isatty(STDOUT_FILENO) == 1;
}

inline const char* paint(const char* seq) { return enabled() ? seq : ""; }

inline const char* reset() { return paint("\033[0m"); }
inline const char* dim() { return paint("\033[2m"); }
inline const char* bold() { return paint("\033[1m"); }

// SETTINGS theme
inline const char* head() { return paint("\033[1;36m"); }     // bold cyan
inline const char* value() { return paint("\033[1;33m"); }    // bold yellow
inline const char* note() { return paint("\033[2;37m"); }     // dim white

// LIVE theme
inline const char* live_head() { return paint("\033[1;35m"); }  // bold magenta
inline const char* accent() { return paint("\033[1;34m"); }     // bold blue

// Band colour, used by both themes (a RED machine must look red everywhere).
inline const char* band_color(Band b) {
    switch (b) {
        case Band::Green: return paint("\033[32m");
        case Band::Yellow: return paint("\033[33m");
        case Band::Orange: return paint("\033[35m");
        case Band::Red: return paint("\033[1;31m");
    }
    return "";
}

inline const char* ok() { return paint("\033[32m"); }
inline const char* warn() { return paint("\033[33m"); }
inline const char* bad() { return paint("\033[1;31m"); }

// "37 %" - the percent the brief asks to show next to the number.
inline std::string percent(double part, double whole) {
    if (whole <= 0.0) return "0 %";
    const double p = 100.0 * part / whole;
    if (p > 100.0) return "100 %";
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d %%", static_cast<int>(p + 0.5));
    return buf;
}

// A filled bar: [#####.....] - width is in characters. When `fill_color` is
// given (and colour is on) only the filled run is painted.
inline std::string bar(double part, double whole, int width, const char* fill_color = nullptr) {
    if (width < 4) width = 4;
    double frac = (whole > 0.0) ? part / whole : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    const int filled = static_cast<int>(frac * width + 0.5);

    const bool colored = fill_color != nullptr && enabled() && filled > 0;
    std::string out;
    out.reserve(width + 32);
    if (colored) out += fill_color;
    for (int i = 0; i < width; ++i) out += (i < filled) ? '#' : '.';
    if (colored) out += reset();
    return out;
}

// ASCII chart from a series (the 120-point ring in the status table).
inline std::string sparkline(const std::vector<double>& xs, int width = 48) {
    static const char* kRamp = " .:-=+*#%@";
    if (xs.empty() || width < 4) return std::string();
    std::vector<double> pts = xs;
    if (static_cast<int>(pts.size()) > width) {
        // Down-sample so the chart fits the terminal.
        std::vector<double> reduced;
        const double step = static_cast<double>(pts.size()) / width;
        for (int i = 0; i < width; ++i) {
            const auto a = static_cast<std::size_t>(i * step);
            const auto b = static_cast<std::size_t>((i + 1) * step);
            double sum = 0.0;
            int n = 0;
            for (std::size_t k = a; k < b && k < pts.size(); ++k) {
                sum += pts[k];
                ++n;
            }
            reduced.push_back(n > 0 ? sum / n : 0.0);
        }
        pts = std::move(reduced);
    }

    double lo = pts.front();
    double hi = pts.front();
    for (double v : pts) {
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (hi - lo < 1e-9) hi = lo + 1e-9;

    std::string out;
    out.reserve(pts.size());
    for (double v : pts) {
        const int idx = static_cast<int>((v - lo) / (hi - lo) * 9.99);
        out += kRamp[idx < 0 ? 0 : (idx > 9 ? 9 : idx)];
    }
    return out;
}

}  // namespace theme
}  // namespace pw
