#pragma once
// hand::model — SSH: where hosts come from, and the hosts page (ctrl+shift+h),
// a tab like the settings. Every ssh tab reads the same HostBook.

#include <hand/core/kept.hpp>
#include <hand/core/types.hpp>
#include <hand/ssh/hosts.hpp>

#include <mayag/mayag.hpp>
#include <mayag/widget/ssh_manager.hpp>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace hand {

/// The hosts page: every host, organised and editable, one keystroke from a tab.
struct ManagerModel {
    bool                                    open = false;   ///< its tab is in front (the page has the keyboard)
    mayag::dsl::SshManagerState             ui;
    std::vector<int>                        ports;          ///< listening TCP ports (tunnel status), ~1 Hz while open
    std::vector<std::string>                port_owners;
    bool                                    ports_known = true;
    std::vector<ImportSource>               imports;        ///< PuTTY / MobaXterm sessions (read when the page opens)
    /// The last link probe per host (only hosts you selected): up + round trip, or why not.
    struct Link { mayag::dsl::SshHost::Link state = mayag::dsl::SshHost::Link::unknown; int rtt_ms = -1; std::string error; };
    std::map<std::string, Link>             links;
    std::string                             probed;         ///< the alias the last probe was asked for (one in flight per selection)
    /// The tab you opened the page from: "Here" types the ssh into it.
    SessionId                               from = kNoSession;
};

struct SshModel {
    HostSources  sources;
    HostBook     book;      ///< loaded at start and whenever the page opens (the files can change)
    ManagerModel manager;
    /// Hosts a tab could not be kept on (ssh.keep_there) this run, and why:
    /// their tabs are plain ssh, without trying again each time.
    std::map<std::string, std::string> not_there;
    /// The places this machine's keepers reach, as they last said
    /// (PlaceNews): a tab kept there shows its link from this.
    struct PlaceLink {
        kept::PlaceNow now;
        double down_at = -1.0;    ///< link clock when it stopped being up (-1: up)
        double retry_at = -1.0;   ///< link clock of the keeper's next try (-1: none said)
    };
    std::map<std::string, PlaceLink> places;
    /// Every tab the keepers hold, as they last said (KeptNews), by keeper
    /// address ("": this user's): this computer's and, relayed, each
    /// place's -- shown in a window or not. The tabs page lists them.
    std::map<std::string, std::vector<kept::Row>> listed;
    /// The tabs page (ctrl+shift+l): the row the keys are on, what was typed to narrow it.
    struct TabsPage {
        int sel = 0;
        std::string filter;
        mayag::ScrollState scroll;
        /// The screens of the tabs last selected, each as its keeper had it
        /// (TabLook; the selected one's is followed while the page is in front):
        /// the preview beside the list. Newest last, a few kept so going back to
        /// a row shows it at once. A tab of this window is drawn from its own screen.
        struct Look {
            std::string address;
            std::uint64_t tab = 0;
            std::shared_ptr<const mayag::dsl::TermGrid> grid;    ///< null: none, and `why`
            std::string why;
        };
        std::vector<Look> looks;
        static constexpr std::size_t kLooks = 12;
        /// What each listed tab shows now, in words, as its keeper last had it
        /// (TabGlance; followed while the page is in front), by keeper address
        /// and tab: a row says its tab's last line, and what is typed finds a
        /// tab by its screen.
        struct Glance {
            std::string text;        ///< the screen's lines
            std::string tail;        ///< the last of them that says something ("": a program that owns the screen)
            std::uint64_t at = 0;
            double printed = -1e9;   ///< link clock when it was last seen to have printed
        };
        std::map<std::pair<std::string, std::uint64_t>, Glance> glances;
        /// A row's tab, for what is done to it from the page: a pane of this
        /// window by its session, any other by its keeper and id.
        struct Key {
            std::string address;
            std::uint64_t tab = 0;
            SessionId sid = kNoSession;
            friend bool operator==(const Key&, const Key&) = default;
        };
        std::vector<Key> marks;         ///< marked (tab): enter, del and the rest act on all of them
        std::vector<Key> armed;         ///< del was pressed on these: again ends them (TabsAct; it lapses, `armed_serial`)
        std::uint64_t armed_serial = 0;
        /// Asked to end, until their keeper lists them no more (link clock when asked).
        std::vector<std::pair<Key, double>> ending;
    };
    TabsPage tabs_page;
    /// `ssh dev` typed in a plain tab: once a run per host, a word offers a
    /// tab kept on dev instead (`offer`: the host the toast's action opens).
    std::set<std::string> offered;
    std::string offer;
    /// Tabs open in a window at a place this one just connected to: once a
    /// run per place, a word offers to bring them here. `connected`: when it
    /// did (link clock; the listing may come a moment later); `open_offer`:
    /// the place the toast's action brings them from.
    std::map<std::string, double> connected;
    std::set<std::string> open_offered;
    std::string open_offer;
    /// This machine's tabs that only another computer shows now, by keeper
    /// address (LentNews); `out_offered`: a word offered them back, once a run.
    std::map<std::string, std::vector<kept::PlaceNow::Open>> out;
    bool out_offered = false;
    /// A host found without hand: the toast's action installs it there.
    std::string offer_install;
    std::set<std::string> installing;   ///< under way now
    std::set<std::string> linking;      ///< machines being linked from the tabs page (LinkPlace), until PlaceLinked
    /// `hand --tabs-of X`: this window opened for machine X's tabs, and waits for
    /// its keeper's word on them ("" once they came, or none did in time).
    std::string gather;
    /// `hand --tab ADDRESS#ID ...`: this window opened for these tabs (the tabs
    /// page's "in a new window"), and waits for their keepers to list them.
    std::vector<TabsPage::Key> gather_keys;
    /// ssh's questions for places (PlaceAsks), oldest first: the first is
    /// the one shown. `draft`: what is typed for it (never shown if secret).
    std::vector<kept::Question> questions;
    std::string draft;
    float asked_t = 0.0f;   ///< 0..1: the front question's entrance (eased in Tick; 0 again for the next)
};

}  // namespace hand
