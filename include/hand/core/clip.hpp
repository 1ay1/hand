#pragma once
// hand::core — the clipboard, as a program asks for it (OSC 52, OSC 5522):
// what toe parsed, in hand's words. The app grants or refuses a read
// (src/app/clipboard_ask.cpp) and answers with toe/term/clipboard.hpp.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hand {

/// A program wants the clipboard: OSC 52 "?" (text), or OSC 5522 read (any
/// MIME type; just "." = which types there are).
struct ClipAsk {
    bool kitty = false;               ///< OSC 5522 (else OSC 52)
    std::string targets;              ///< OSC 52: sent back
    std::vector<std::string> mimes;   ///< OSC 5522: the types wanted
    bool primary = false;             ///< the primary selection
    std::string id;                   ///< OSC 5522: sent back unchanged
    std::string pw, name;             ///< OSC 5522: a password and its human name
    bool bel = false;                 ///< OSC 52: answered with BEL
    /// Only which types there are: allowed without asking (the spec).
    [[nodiscard]] bool list_only() const noexcept { return kitty && mimes.size() == 1 && mimes[0] == "."; }
};

/// A program puts data on the clipboard (OSC 5522 write, whole).
struct ClipPut {
    std::vector<std::pair<std::string, std::string>> items;     ///< mime -> bytes
    std::vector<std::pair<std::string, std::string>> aliases;   ///< alias -> mime
    bool primary = false;
    std::string id;
};

}  // namespace hand
