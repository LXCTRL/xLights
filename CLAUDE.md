# CLAUDE.md

@AGENTS.md

This stub remains so tools that look for `CLAUDE.md` still find the pointer.

## Fork notes (LXCTRL/xLights)

- `origin` = LXCTRL/xLights fork, `upstream` = xLightsSequencer/xLights.
- Active branch: `XLights-Media-Server`. Feature design lives in [`DESIGN.md`](DESIGN.md).
- Keep changes upstream-friendly: follow AGENTS.md as-is, avoid cosmetic churn.
- The iPad app is out of scope for this fork. Do not delete `src-iPad/` or the iPad targets (that would
  conflict with upstream), but skip AGENTS.md §3 parity work: no `src-iPad/` changes, no
  `plans/platform-parity/` rows, no `iPad - ` README entries, and no `xLights-iPadLib` builds. Do still
  build the desktop and run the unit tests.
