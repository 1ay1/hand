#!/bin/sh
# A glyph sheet: what agentty and zero draw, one block per line, with a ruler
# of ASCII above each so drift off the grid shows as misaligned columns.
printf '\033[2J\033[H'
r='|123456789|123456789|123456789|123456789|'
line() { printf '%s\r\n%s\r\n' "$r" "$1"; }
line '|─│┌┐└┘├┤┬┴┼╭╮╯╰═║╔╗╚╝╠╣╦╩╬━┃┏┓┗┛┄┆┈┊╌╎|'
line '|▀▁▂▃▄▅▆▇█▉▊▋▌▍▎▏▐░▒▓▕▖▗▘▙▚▛▜▝▞▟|      |'
line '|⠁⠂⠄⠇⠋⠏⠙⠦⠧⠴⠸⠹⠼⠿⡿⣟⣯⣷⣻⣽⣾⠀⣿⡀⢀⠈⠐⠠⡇⢸|      |'
line '|←↑→↓↔↕↖↗↘↙↩↪↳↵↹↺↻⇄⇅⇐⇒⇔⇥⇧⟳⟵⟶|          |'
line '|⌃⌥⌫⌕⌈⌉⌊⌋⎺⎻⎼⎽⏎⏺■□▢▣▤▰▱▲△▶▸▼▾◆◇◉○●◌◦|  |'
line '|★✦✧✶✷✸✹✺✓✗✕✎⚙⚠❯♠♡♣♭♮♯•…·‹›–—|          |'
line '|∀∂∃∅∇∈∉∑√∞∫≈≠≤≥⊂⊃⊕⊗⊢⊤⊥⋯⟨⟩℘ℝℕ℧|         |'
line '|⚡ wide|＋ wide|中文 wide|🔔 wide|  |'
line '|αβγδ λμπσ ω ΣΩ Ж ж Ё é ñ ü ß|          |'
