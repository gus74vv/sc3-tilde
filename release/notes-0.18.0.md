# sc3~ 0.18.0 · sc_code 0.11.0

## `@postraw`: selector-less post outlet

`@postraw 1` adds an extra outlet after the post outlet. The post line is
sent there as a plain message, with the marker stripped: no leading
`post:`/`sc3~:`/`error:` prefix, no `anything` selector. The `post` outlet
is unchanged.

## Performance: history ring

The engine history ring now writes once per bus per block (wrap handled in
`pullChunk`), reuses the previous block's ring position, and skips
zeroing untouched buses on the first block after a reset. The
`histFrames` decision tracks the maximum cursor lag seen since the last
reset, ignoring unreset cursors. The `info` output gained `dsp64: blocks`
for the history decision.

## sc_code: completion and index

- Completion now populates its pool on the first keystroke: the receiver
  starts on a sentinel, so the initial `set_external(class_names())` runs
  even before any dot is typed.
- New **Regenerate index** item in the context menu: it emits the index
  generator through the `eval` outlet, and the editor reloads the dump
  when its `mtime`/`size` changes.

No breaking changes.
