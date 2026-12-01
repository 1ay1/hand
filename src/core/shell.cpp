// hand::shell_integration — the scripts, written to a private runtime dir.

#include <mayag/core/target.hpp>
#include <hand/core/shell.hpp>

#include <hand/core/platform.hpp>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace hand {

namespace {

namespace fs = std::filesystem;

constexpr const char* kFish = R"FISH(# hand shell integration (injected; your config is untouched)
status is-interactive; or exit
if set -q HAND_ORIG_XDG_DATA_DIRS
    set -gx XDG_DATA_DIRS $HAND_ORIG_XDG_DATA_DIRS
    set -e HAND_ORIG_XDG_DATA_DIRS
else
    set -e XDG_DATA_DIRS
end
set -q __hand_si; and exit
set -g __hand_si 1

# hand reflows the screen itself on resize (like kitty / VTE): fish must not
# also repaint the prompt by counting rows up from the cursor, or the two
# disagree and stale prompt rows / blank gaps pile up on every drag.
set -g fish_handle_reflow 0

function __hand_osc7 --on-variable PWD
    printf '\e]7;file://%s%s\a' $hostname (string escape --style=url -- $PWD)
end
function __hand_prompt_start --on-event fish_prompt
    printf '\e]133;A\a'
    # mark where the typed command begins: after whatever prompt is set
    # (wrapped lazily, so prompts defined later in config.fish are kept)
    if not functions -q __hand_orig_prompt; and functions -q fish_prompt
        functions -c fish_prompt __hand_orig_prompt
        function fish_prompt
            __hand_orig_prompt
            printf '\e]133;B\a'
        end
    end
end
function __hand_preexec --on-event fish_preexec
    printf '\e]133;C\a'
end
function __hand_postexec --on-event fish_postexec
    printf '\e]133;D;%s\a' $status
end
__hand_osc7
# an ssh typed here shares its login with hand's file panel (the panel joins
# the connection; a password asked once serves both), as hand's own ssh tabs
# do -- unless your ssh config already shares connections its own way
if set -q HAND_SSH_CONTROL
    function ssh --wraps ssh
        if command ssh -G $argv 2>/dev/null | string match -q 'controlmaster false'
            command ssh -o ControlMaster=auto -o "ControlPath=$HAND_SSH_CONTROL/%C" -o ControlPersist=10m $argv
        else
            command ssh $argv
        end
    end
end
)FISH";

constexpr const char* kZsh = R"ZSH(# hand shell integration (injected; your config is untouched)
if [[ -n "$HAND_ORIG_ZDOTDIR" ]]; then ZDOTDIR="$HAND_ORIG_ZDOTDIR"; unset HAND_ORIG_ZDOTDIR; else unset ZDOTDIR; fi
[[ -f "${ZDOTDIR:-$HOME}/.zshenv" ]] && source "${ZDOTDIR:-$HOME}/.zshenv"
if [[ -o interactive && -z "$__hand_si" ]]; then
  __hand_si=1
  autoload -Uz add-zsh-hook
  __hand_precmd() {
    local s=$?
    (( ${+__hand_ran} )) && print -n "\e]133;D;$s\a"
    unset __hand_ran
    print -n "\e]7;file://$HOST$PWD\a\e]133;A\a"
    [[ "$PS1" == *$'\e]133;B'* ]] || PS1="$PS1%{"$'\e]133;B\a'"%}"
  }
  __hand_preexec() { __hand_ran=1; print -n "\e]133;C\a"; }
  add-zsh-hook precmd __hand_precmd
  add-zsh-hook preexec __hand_preexec
  if [[ -n "$HAND_SSH_CONTROL" ]]; then   # an ssh typed here shares its login with the file panel
    ssh() { if command ssh -G "$@" 2>/dev/null | grep -qx 'controlmaster false'; then command ssh -o ControlMaster=auto -o "ControlPath=$HAND_SSH_CONTROL/%C" -o ControlPersist=10m "$@"; else command ssh "$@"; fi; }
  fi
fi
)ZSH";

constexpr const char* kBash = R"BASH(# hand shell integration (injected; your config is untouched)
[[ -f ~/.bashrc ]] && source ~/.bashrc
if [[ $- == *i* && -z "$__hand_si" ]]; then
  __hand_si=1
  __hand_prompt() {
    local s=$?
    printf '\e]133;D;%s\a\e]7;file://%s%s\a\e]133;A\a' "$s" "$HOSTNAME" "$PWD"
  }
  PROMPT_COMMAND="__hand_prompt${PROMPT_COMMAND:+;$PROMPT_COMMAND}"
  PS1="$PS1\[\e]133;B\a\]"
  PS0="\[\e]133;C\a\]$PS0"
  if [[ -n "$HAND_SSH_CONTROL" ]]; then   # an ssh typed here shares its login with the file panel
    ssh() { if command ssh -G "$@" 2>/dev/null | grep -qx 'controlmaster false'; then command ssh -o ControlMaster=auto -o "ControlPath=$HAND_SSH_CONTROL/%C" -o ControlPersist=10m "$@"; else command ssh "$@"; fi; }
  fi
fi
)BASH";

fs::path runtime_dir() {
    if (const char* x = std::getenv("XDG_RUNTIME_DIR"); x && *x) return fs::path{x} / "hand" / "shell";
#if MAYAG_OS_WINDOWS
    // %LOCALAPPDATA% is the per-user, non-roaming spot for generated files;
    // it survives reboots (unlike temp), which keeps the scripts stable.
    if (const char* l = std::getenv("LOCALAPPDATA"); l && *l) return fs::path{l} / "hand" / "shell";
#endif
    return fs::temp_directory_path() / ("hand-shell-" + plat::user_token());
}

bool write_file(const fs::path& p, const char* text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out{p, std::ios::binary | std::ios::trunc};
    out << text;
    return static_cast<bool>(out);
}

}  // namespace

ShellLaunch shell_integration(const std::string& shell) {
    ShellLaunch out;
    const auto slash = shell.find_last_of("/\\");
    std::string name = slash == std::string::npos ? shell : shell.substr(slash + 1);
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (name.size() > 4 && name.ends_with(".exe")) name.resize(name.size() - 4);
    const fs::path dir = runtime_dir();
    if (name == "pwsh" || name == "powershell") {
        // PowerShell says nothing about its directory. Wrap the prompt (the
        // user's own, profile and all, still runs) to print OSC 7 first.
        // Inline, not a script file: a command line is not subject to the
        // execution policy, which blocks scripts on a default Windows.
        out.args = {"-NoExit", "-Command",
                    "$global:__hand_p=$function:prompt; function global:prompt { "
                    "$l=$executionContext.SessionState.Path.CurrentLocation; "
                    "if($l.Provider.Name -eq 'FileSystem'){ $q=$l.ProviderPath.Replace([string][char]92,'/').Replace('%','%25'); "
                    "[Console]::Write([string][char]27+']7;file://'+$env:COMPUTERNAME+'/'+$q+[char]7) }; & $global:__hand_p }"};
        return out;
    }
    if (name == "fish") {
        if (!write_file(dir / "fish" / "vendor_conf.d" / "hand-shell-integration.fish", kFish)) return {};
        const char* x = std::getenv("XDG_DATA_DIRS");
        const std::string orig = x && *x ? x : "";
        if (!orig.empty()) out.env.emplace_back("HAND_ORIG_XDG_DATA_DIRS", orig);
        out.env.emplace_back("XDG_DATA_DIRS", dir.string() + ":" + (orig.empty() ? "/usr/local/share:/usr/share" : orig));
        out.reflow_aware = true;
    } else if (name == "zsh") {
        if (!write_file(dir / "zsh" / ".zshenv", kZsh)) return {};
        if (const char* z = std::getenv("ZDOTDIR"); z && *z) out.env.emplace_back("HAND_ORIG_ZDOTDIR", z);
        out.env.emplace_back("ZDOTDIR", (dir / "zsh").string());
    } else if (name == "bash") {
        if (!write_file(dir / "bash" / "hand.bash", kBash)) return {};
        out.args = {"--rcfile", (dir / "bash" / "hand.bash").string()};
    }
    return out;
}

}  // namespace hand
