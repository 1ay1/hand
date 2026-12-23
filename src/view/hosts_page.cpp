// hand::view — the hosts tab (ctrl+shift+h): the host manager as the tab's
// page, edge to edge in the content column (windowed: no card), like the
// settings.

#include "view.hpp"

#include <mayag/widget/ssh.hpp>
#include <mayag/widget/ssh_manager.hpp>

namespace hand::view {

using namespace mayag;
using namespace mayag::dsl;
using namespace hand::detail;

Node hosts_page(const Ctx& c, const Model& m) {
    const std::string& sp = m.ssh.sources.store;   // hosts.vibe's file name
    const auto slash = sp.find_last_of("/\\");
    const std::string store = slash == std::string::npos ? sp : sp.substr(slash + 1);
    SshManagerProps mp{.now = unix_now(m),
                       .source = m.ssh.book.config_label.empty() ? "~/.ssh/config" : m.ssh.book.config_label,
                       .store = store.empty() ? "hosts.vibe" : store,
                       .width = m.size.x,
                       .height = m.size.y};
    for (const auto& f : m.ssh.book.folders) mp.folders.push_back({f.name, f.user, f.jump, f.identity, f.port});
    for (const auto& s : m.ssh.manager.imports) {
        SshImportSource is{s.name, s.where, static_cast<int>(s.hosts.size()), 0};
        for (const auto& h : s.hosts) is.fresh += m.ssh.book.find(h.alias) ? 0 : 1;
        mp.imports.push_back(std::move(is));
    }
    mp.tunnels_known = m.ssh.manager.ports_known;
    mp.files_tab = false;   // a host's files are a terminal's there: connect and look
    mp.windowed = true;
    mp.bring_key = chord(m, "ctrl+shift+R", "\u2303\u21e7R");
    return (node(ssh_manager(c, "mgr", host_rows(m), m.ssh.manager.ui, mp,
                             [](SshManagerOp op) -> App::Msg { return App::Manager{std::move(op)}; }))
            | size(m.size.x, m.size.y) | clip).build();
}

}  // namespace hand::view
