// channels.scd — channel identification probe (sent with `evalfile` from channels.maxpat).
//
// DC, one distinct value per channel: ch0 = 0.25 (must leave outlet 0) and
// ch1 = 0.75 (must leave outlet 1). DC and not a sine: [snapshot~] reads a single
// sample, and a sine can be caught at a zero crossing.
//   0.25 / 0.75 = outlet index is the channel index (mapping is right)
//   0.75 / 0.25 = mirrored: ch1 leaves outlet 0 (issue #4)
~chk !? { |s| s.free };
~chk = { [DC.ar(0.25), DC.ar(0.75)] }.play(outbus: ~sc3out);
