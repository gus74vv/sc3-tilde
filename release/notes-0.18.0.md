# sc3~ 0.18.0 · sc_code 0.11.0

### Added

- `@postraw 0/1`: when set, an extra outlet after `post` emits the post
  line as a plain message (no `anything` selector) with the marker
  stripped, so `postln` data can be routed to other Max objects without
  `[route]`/`[regexp]`. The `post` outlet is unchanged.
- `info` reports `dsp64: blocks` for the history decision.
- `sc_code`: context-menu **Regenerate index** — emits the index
  generator through the `eval` outlet; the editor reloads the dump when
  its `mtime`/`size` changes.

### Changed (optimization pass — audio history path)

- The history ring writes one copy per bus per block (the previous
  double write is gone); `pullChunk` reads windows that cross the
  history boundary in two segments, reusing the previous block's ring
  position. Measured in Max: `hist` segment 24.1 → 9.3 µs/block,
  `pull` 32.4 → 16.2 µs/block.
- Lazy-zero for untouched buses: untouched buses are no longer zeroed
  on the first block after a reset, and the ring emits silence for
  invalid blocks instead of stale data. Idle CPU with the server
  booted: 3–4% → 1% (Max meter).
- `histFrames` stays at 4096: measured `maxLag` of 1536 samples (24
  blocks) with two instances running, above the 1024-frame window, so
  a smaller history would have underrun. `maxLag` ignores unreset
  cursors, since their lag is stream age, not drift.

### Fixed

- `sc_code`: completion pool is populated on the first keystroke (class
  names were missing until a dot was typed and deleted).

No breaking changes.
