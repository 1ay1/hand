// hand::view — the review tab (ctrl+shift+d): what the coding agent in a
// terminal changed since it started, file by file (docs/VISION.md, rule 11).

#include "view.hpp"

#include <mayag/widget/changes_panel.hpp>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

Node review_page(const Ctx& c, const Model& m) {
    const Session& rv = m.tab();
    const auto t = m.tabs.find(rv.review_of);
    std::vector<ChangedFile> files;
    ChangesPanelOptions op{.actions = false};
    std::string title = "changes";
    if (!t) {
        op.empty = "The terminal this reviewed has closed.";
    } else {
        const Session& se = m.at(*t);
        const auto& a = se.agent;
        for (const auto& f : a.files) files.push_back({f.path, f.status, f.added, f.removed, false});
        const std::string who = a.name.empty() ? std::string{"the agent"} : a.name;
        title = (a.name.empty() ? std::string{"changes"} : a.name) + "  \u00B7  tab " + std::to_string(*t + 1);
        if (!a.error.empty()) op.empty = "Not watched: " + a.error + ".";
        else if (a.base.empty()) op.empty = "Taking a snapshot of the tree\u2026";
        else if (a.files.empty()) op.empty = "Nothing changed yet. Files " + who + " writes show here as it writes them.";
        else op.empty = "Reading the diff\u2026";
        if (!a.root.empty()) op.note = (a.last.empty() ? std::string{} : who + " last wrote " + a.last + "   \u00B7   ") + "since it started, in " + a.root;
    }
    return (node(changes_panel(c, "review", title, files, rv.review_sel, rv.review_diff, op)) | size(m.size.x, m.size.y) | owns_keys).build();
}

}  // namespace hand::view
