# talise-config UI redesign (prototype, not yet approved)

Status 2026-12-15: prototype only, branch (development branch, not published here), based on (development branch, not published here) 87d062f. Not merged. the author reviews the before/after pages first; the real GUI branch is not changed until they approve.

What the prototype changes (all in `host/talise-config/gui`):

- `Style.cpp`: new QSS (Ubuntu 10pt, read-only values as plain text, brighter input borders, solid "Needs firmware / Needs FPGA update" tags, drawn check boxes, nav list), item-view check box style.
- `Widgets.cpp`: mono font Ubuntu Mono 11pt, combo boxes back to the proportional font, badge wording.
- `MainWindow.cpp/.hpp`: left grouped navigation instead of the 15-tab bar, Connect/Disconnect button state.
- `StatusBar.cpp`: shorter owner text under a "Streams" caption, spelled-out counters and temperatures.
- `Plot.cpp`: larger tick and title fonts, more top margin.
- Wording in `CapturePage`, `RadioPages`, `TxPage`, `BistMonPages`, `InitPage`.

Expected result: no behaviour change; same widgets, same RPCs. Screenshots of every page are produced with `talise-config transport=mock --shots DIR`.

Known follow-ups (not in the prototype): truncated "Use" column of the AD9528 channel table and the register description column at the larger font; empty lower halves of ORx, Calibration, Drivers; two-row status bar; language option.
