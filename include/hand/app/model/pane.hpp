#pragma once
// hand::model — the file pane beside the terminal (ctrl+shift+e): the active
// tab's directory, local or over SFTP.

#include <hand/ssh/hosts.hpp>

#include <mayag/widget/file_pane.hpp>
#include <mayag/widget/host_list.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hand {

/// How to take a change to the files back.
struct PaneUndo {
    enum class Kind : std::uint8_t { none, remove, move_back, untrash } kind = Kind::none;
    std::vector<std::string> paths;            ///< remove: these; move_back / untrash: where they are now
    std::vector<std::string> back;             ///< move_back / untrash: where they go back to
};

/// A change to the files, as a task is asked to make it.
struct PaneChange {
    enum class Kind : std::uint8_t { create, rename, trash, duplicate, copy_into, move_into, undo } kind = Kind::create;
    std::vector<std::string> from;             ///< what it acts on
    std::string              to;               ///< the new path / the folder it goes into
    PaneUndo                 undo;             ///< Kind::undo: what to take back
    std::string              undo_label;
};

struct PaneModel {
    bool                                   open = false;
    /// What the sidebar shows: the files, or the hosts. One panel, one width,
    /// one side; `ui.focused` is "the sidebar has the keyboard", either view.
    enum class View : std::uint8_t { files, hosts } view = View::files;
    mayag::dsl::HostListState              hosts;
    std::string                            hosts_probed;   ///< the host the hosts view last probed (one per selection)
    float                                  width = 300.0f;
    float                                  grab_width = 300.0f;   ///< the width when its edge was pressed
    bool                                   dragging = false;      ///< its edge is held: grids wait (fit())
    mayag::dsl::FilePaneState              ui;
    std::string                            where;          ///< "" local, else the ssh host's alias
    std::optional<Host>                    host;           ///< the host it lists over SFTP
    /// The host wants a password and a terminal is logging in to it: the panel
    /// waits for that login (it polls the shared socket, never the server).
    bool                                   awaiting_login = false;
    std::string                            path;           ///< the folder shown
    std::string                            followed;       ///< the shell's directory, as last seen (its row is marked >_)
    std::string                            reveal;         ///< select this row once its folder's contents arrive (a cd revealed it)
    std::string                            workspace;      ///< the tree's top (where the shell began): a list visit doesn't lose it
    bool                                   following = true;   ///< moves with the shell's cd -- the list goes there, the tree reveals it (browsing stops it; f / the chip resumes)
    std::uint64_t                          shown_for = 0;  ///< the terminal tab the panel follows now (switching tabs: it follows that one)
    std::vector<mayag::dsl::FileEntry>     entries;
    bool                                   loading = false;
    std::string                            error, busy, note;
    std::uint64_t                          token = 0;      ///< the listing awaited (older ones are dropped)
    std::map<std::string, double>          fresh_at;       ///< name -> when a re-read found it new (the glow)
    std::optional<mayag::dsl::FilePreview> preview;
    std::string                            preview_path;   ///< what preview shows (or is being read)

    // ── where you have been ──
    std::vector<std::string>               back, forward;  ///< the folders before / after this one
    /// Each folder's place as you left it: the selected name and the scroll.
    struct Spot { std::string name; float scroll = 0.0f; };
    std::map<std::string, Spot>            spots;
    std::string                            land_on;        ///< the name to select once the listing arrives
    // ── the tree ──
    std::shared_ptr<std::map<std::string, std::vector<mayag::dsl::FileEntry>>> children =
        std::make_shared<std::map<std::string, std::vector<mayag::dsl::FileEntry>>>();
    // ── the files themselves ──
    std::vector<std::string>               clip;           ///< copied / cut paths
    bool                                   clip_cut = false;
    std::string                            clip_where;     ///< the machine they are on ("" local)
    std::optional<PaneUndo>                undo;           ///< the last change, to take back
    std::string                            undo_label, undo_where;
    std::vector<std::string>               ask_delete;     ///< remote delete waiting on a yes

    // ── each terminal's pane ──
    /// The panel is the window's (it stays put across tabs) and always shows a
    /// TERMINAL's place: the tab in front if it is one, else the terminal the
    /// front tab came from (an editor tab is that shell's). What it showed for
    /// each terminal is kept: switching back brings back its folder, open tree
    /// folders, selection, scroll and history -- at once, then re-read quietly.
    struct TabView {
        std::string where; std::optional<Host> host;
        std::string path, followed;
        std::vector<mayag::dsl::FileEntry> entries;
        std::shared_ptr<std::map<std::string, std::vector<mayag::dsl::FileEntry>>> children;
        int sel = 0; float scroll = 0.0f;
        std::set<std::string> expanded, marked;
        std::string filter;
        std::vector<std::string> back, forward;
        std::map<std::string, Spot> spots;
    };
    std::map<std::uint64_t, TabView>       by_tab;         ///< by the terminal's SessionId
};

}  // namespace hand
