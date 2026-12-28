# sc3~ 0.18.0 · sc_code 0.11.0

### Added

- `@postraw 0/1`: when set, an extra outlet after `post` emits the post
  line as a plain message, with the marker stripped (no `post:`/`sc3~:`
  prefix, no `anything` selector). The `post` outlet is unchanged.
- `info` reports `dsp64: blocks` for the history decision.
- `sc_code`: context-menu **Regenerate index** — emits the index
  generator through the `eval` outlet; the editor reloads the dump when
  its `mtime`/`size` changes.

### Changed

- History ring: one write per bus per block (wrap handled in
  `pullChunk`), reusing the previous block's ring position, and lazy
  zeroing of untouched buses on the first block after a reset. The
  `histFrames` decision tracks the maximum cursor lag since the last
  reset, ignoring unreset cursors.

### Fixed

- `sc_code`: completion populates its pool on the first keystroke
  (class names were missing until a dot was typed and deleted).

No breaking changes.
