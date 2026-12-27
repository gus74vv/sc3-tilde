# sc3~ 0.17.0 · sc_code 0.10.0

## Flashy eval blink, like scnvim

Evaluating now flashes the evaluated block with three binary pulses
(`@blinkmode flash`, default), instead of fading for 500 ms: pulses of
`@blinkduration / @blinkrepeats` ms spaced `@blinkduration` apart
(default: 3 pulses of 50 ms every 150 ms). `@blinkmode fade` restores the
IDE InCubic fade, and `@blinkrepeats` (1–16) sets the pulse count.

## Performance: editor and engine

- `sc_code`: incremental buffer (splice diffs, incremental line index),
  indent from the highlight cache, wrap relayout of only the edited suffix,
  completion gated by a valid prefix, and a 1 Hz barrier on the class
  library index.
- `sc3~`: OSC drain capped per audio block (32 packets / 64 KB), the worker
  now waits for the next scheduled event instead of polling, `statusLight`
  (atomics only) for the periodic flush, eval backpressure (at most 32
  pending, excess reported on `error`), and a single-pass gain+peak in
  `perform64`.

## Fixes

- `⌘/` / `⌃.` panic no longer posts twice: `sc3~` posts the panic line
  itself when it receives the outlet message.
- Editing the text now marks the patcher as modified (`jpatcher_set_dirty`),
  so unsaved edits are not lost silently.
- README: example of a `SynthDef` taking the instance bus via `|out = 0|`.

No breaking changes.
