// hand --glyphs: every glyph agentty and zero draw, in every installed
// monospace family, through the font stack hand runs with (mayag's
// default_stack + the family as the terminal's face). FAIL when a glyph has
// no face (tofu) or a cluster is off the terminal grid (its row would drift).

#include "cli.hpp"
#include "tui_glyphs.hpp"

#include <mayag/mayag.hpp>

#include <cmath>
#include <cstdio>
#include <set>
#include <string>

namespace hand::cli {

using namespace mayag;

int glyph_audit() {
    const std::string all{reinterpret_cast<const char*>(kTuiGlyphs)};
    std::vector<std::string> glyphs;
    for (std::size_t i = 0; i < all.size();) {
        const std::size_t a = i;
        (void)typo::utf8::decode(all, i);
        glyphs.emplace_back(all.substr(a, i - a));
    }
    std::set<std::string> seen;
    int fonts = 0, bad = 0;
    for (const auto& fam : typo::system::Database::instance().families()) {
        if (!fam.monospace || !seen.insert(fam.name).second) continue;
        auto st = typo::system::default_stack(typo::FontConfig{.mode = typo::RenderMode::hybrid, .atlas_size = 1024}, 400, false);
        const std::array<std::string_view, 1> one{fam.name};
        if (!typo::system::attach_family(*st, FontFamily::mono, one)) continue;
        ++fonts;
        typo::ShapeParams p;
        p.size_px = 16.0f;
        p.family = FontFamily::mono;
        p.ligatures = false;
        const float cell = st->shape("MMMMMMMMMM", p).width / 10.0f;
        p.cell_px = cell;   // as the terminal shapes its rows
        std::string missing, off;
        for (const auto& g : glyphs) {
            const auto r = st->shape(g, p);
            if (r.glyphs.empty()) continue;
            if (r.glyphs.front().missing) { missing += g; continue; }
            const float cells = std::round(r.width / cell);
            if (cells < 1.0f || cells > 2.0f || std::fabs(r.width - cells * cell) > 0.5f) off += g;
        }
        const bool ok = missing.empty() && off.empty();
        bad += ok ? 0 : 1;
        std::printf("  %-4s %-30s cell %5.2f px%s%s%s%s\n", ok ? "ok" : "FAIL", fam.name.c_str(), cell,
                    missing.empty() ? "" : "  missing: ", missing.c_str(), off.empty() ? "" : "  off-grid: ", off.c_str());
    }
    std::printf("%zu glyphs agentty and zero draw, in %d monospace families: %s\n", glyphs.size(), fonts, bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}

}  // namespace hand::cli
