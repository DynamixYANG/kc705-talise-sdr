# 2026-12-26 GUI build for the t15 delivery (host side of main)

Source: branch (development branch, not published here) = fcb2802 (pkt-v2 host, libkc705 stream-start fix 0f6f842, SSE2 convert / 64 KB Rx default merge) + one GUI change: the status bar segment "Underflows n · Overflows n" was sized for the zero state and elided at 1972 px once the counter had digits; its size sample now has six digits. No T29 / T30 code (9febc9c stays on (development branch, not published here)).
Expectation: builds without warnings that did not exist before; ctest 108/108; GUI status bar shows the full counter text at 1972 px (visual check on the board host, not part of the host tests). Binary: build-release/talise-config in a separate build directory, the running build/ is not touched.
