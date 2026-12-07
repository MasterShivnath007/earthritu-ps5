#pragma once

// Single source of truth for the running app version.  The console boot
// banner, the settings footer and the Credits panel all read kAppVersion, so a
// bump is one edit; sce_sys/param.json (contentVersion) and the build number in
// ps5/build_ps5.sh are the only other places that carry a version.

#include <array>
#include <cstdio>
#include <string>
#include <string_view>

namespace nimbus {

inline constexpr char kAppVersion[] = "01.200.006";

// Read one run of decimal digits, bounded so a hostile tag cannot overflow.
inline bool version_read_component(std::string_view text, size_t &index, int &value) {
    value = 0;
    bool any = false;
    while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
        if (value < 1000000) value = value * 10 + (text[index] - '0');
        ++index;
        any = true;
    }
    return any;
}

// Scan for the first three-component version in `text`: "1.2.3", "v01.200.001",
// "release 2.10.3".  Exactly three dot-separated numeric components are
// required, so a date such as "2026-12-07" or a two-component tag is rejected.
inline bool parse_version_triple(std::string_view text, std::array<int, 3> &out) {
    for (size_t pos = 0; pos < text.size(); ++pos) {
        if (text[pos] < '0' || text[pos] > '9') continue;
        // Only start a component at a boundary, never inside a number or after
        // the dot of a previous component.
        if (pos > 0 && ((text[pos - 1] >= '0' && text[pos - 1] <= '9') || text[pos - 1] == '.'))
            continue;
        std::array<int, 3> parts{0, 0, 0};
        size_t i = pos;
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k) {
            ok = version_read_component(text, i, parts[k]);
            if (ok && k < 2) {
                ok = i < text.size() && text[i] == '.';
                if (ok) ++i;
            }
        }
        // The triple must end on a boundary too, or "1.2.3.4" would read as 1.2.3.
        if (ok && i < text.size() &&
            ((text[i] >= '0' && text[i] <= '9') || text[i] == '.'))
            ok = false;
        if (!ok) continue;
        out = parts;
        return true;
    }
    return false;
}

// Negative when a < b, zero when equal, positive when a > b.  Leading zeros do
// not matter: "01.200.001" equals "1.200.1".
inline int compare_versions(const std::array<int, 3> &a, const std::array<int, 3> &b) {
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

// Plain decimal form of a parsed triple in the app's own style, e.g.
// "01.200.001".  The notification quotes the same shape as the build, not the
// unpadded "1.200.1" the comparer works in.
inline std::string version_string(const std::array<int, 3> &parts) {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%02d.%03d.%03d", parts[0], parts[1], parts[2]);
    return buffer;
}

// True when `candidate` names a version strictly newer than `reference`.
// `normalised` receives the candidate's triple whenever it parses (empty when
// it does not), so the caller can show the remote version even when it is old.
inline bool version_is_newer(std::string_view candidate, std::string_view reference,
                             std::string &normalised) {
    normalised.clear();
    std::array<int, 3> remote{0, 0, 0};
    if (!parse_version_triple(candidate, remote)) return false;
    normalised = version_string(remote);
    std::array<int, 3> local{0, 0, 0};
    if (!parse_version_triple(reference, local)) return false;
    return compare_versions(remote, local) > 0;
}

}  // namespace nimbus
