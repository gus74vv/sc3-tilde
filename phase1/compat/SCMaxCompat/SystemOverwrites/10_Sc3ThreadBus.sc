// SPDX-License-Identifier: GPL-3.0-only
// 10_Sc3ThreadBus.sc — a `.play` deferred from a Routine/Task keeps the bus of
// the instance that STARTED it
//
// Problem (reproduced 22-dic with two `[sc3~]` objects): the external writes
// `~sc3out` into the topEnvironment on EVERY eval (sc3_ctx_setup in
// sc3_tilde.cpp), so a `.play` deferred from a Routine/clock reads the bus of
// the LAST eval of ANY instance when it wakes up. With `[sc3~]` on buses 0/1
// and `[sc3~ 2 2]` on buses 2/3, a Routine created in the second object played
// through the first one's buses as soon as the first object was evaluated.
//
// Solution: the deferral carries the bus. The `.play` that starts the deferral
// runs SYNCHRONOUSLY during the eval, so `~sc3out` still holds the right value
// there. This hook snapshots it into a registry keyed by the thread object
// (identity, not name) BEFORE the clock is touched; when the thread wakes up,
// `thisThread` IS that thread (the Routine, or the internal Routine of a Task /
// Tdef / EventStreamPlayer), and the `.play` / event defaults in 8_SC3Routing.sc
// consult the registry first:
//
//   explicit out:/outbus:  >  registry[thisThread]  >  ~sc3out  >  0
//
// A `.play` started from INSIDE a thread that already carries a bus INHERITS it
// (`*snapshot` goes through `*defaultBus`): a Routine that spawns another Routine
// — or a Tdef, whose Prout Routine is born at wake-up time — must not re-read
// ~sc3out, which by then may belong to another instance.
//
// The synchronous eval (main thread, no registry entry) falls through to the
// global, exactly as before: retro-compatible.
//
// Why an IdentityDictionary: the ivars of Thread have a FIXED layout (the class
// header of Thread.sc forbids adding any) and its `environment` slot has no
// accessor, so the bus cannot live on the Thread itself. A dictionary keyed by
// object identity is the only place a per-thread value can go.
//
// Scope: the hooks only SNAPSHOT, they never change the scheduling.
//
//   + Routine { play }        `Stream:play` (Stream.sc:206), the deferral for
//                             Routine and its subclasses — this is also what
//                             `Tdef(...).fork` uses (TaskProxy:fork, Pdef.sc:394).
//   + PauseStream { refresh } The PauseStream that `Tdef(...).play` builds
//                             (TaskProxy:playOnce, Pdef.sc:344); its inner Routine
//                             is born in refresh (Stream.sc:414), and THAT Routine
//                             is what the clock runs. Its `originalStream` is the
//                             Routine that `Pattern:asStream` built at `.play` time
//                             (Pdef.sc:344 -> `Pprotect(...).asStream`), which the
//                             PauseStream embeds: that one is snapshotted too (the
//                             second thread the deferred body may run in).
//   + Task { refresh }        Task builds its own Routine at `*new` (Stream.sc:466)
//                             and only re-points `stream` in its own refresh
//                             (Stream.sc:480), so the PauseStream hook never runs
//                             for it.
//   + Prout { asStream }      The USER function of a `Tdef(...).play` does not run
//                             in the PauseStream's Routine: `TaskProxy:embedInStream`
//                             reads its source (a Prout, see TaskProxy:convertFunction,
//                             Pdef.sc:315) through `asStream` (Patterns.sc:174), which
//                             builds the Routine the function actually runs in. That
//                             Routine is born at WAKE-UP time inside the PauseStream's
//                             Routine, and `*snapshot`'s `*defaultBus` makes it inherit
//                             that bus.
//   + EventStreamPlayer { *new }  Patterns (Pbind, Pdef/Pbindef, asEventStreamPlayer,
//                             PatternConductor, ...) run in an EventStreamPlayer: the
//                             pattern body (Pfunc, \do, \finish, ...) executes in the
//                             `stream` Routine (Pattern:asStream / Pprotect.asStream),
//                             while `Event:play` executes in the player's `routine`
//                             (Stream.sc:491 init -> prNext -> playAndDelta). Both are
//                             snapshotted here, at construction time (synchronous with
//                             the eval that called `.play`); every event then resolves
//                             its default `out` through `defaultBus` (8_SC3Routing.sc,
//                             `Event:play`), so the events themselves stay on the bus
//                             of the eval that started the pattern even after another
//                             sc3~ is evaluated. The *new body is mirrored (1 line);
//                             `super.new` does reach `PauseStream:*new`, so only the
//                             `.event_(...).init` part is repeated.
//
// NOT covered, and documented in the README: a bare function handed to
// `clock.sched`/`defer` (it runs in the clock's own thread, no snapshot). A
// direct `Synth` is not a deferral either, but `+ Synth` in 8_SC3Routing.sc
// injects `\i_out`/`\out` from `*defaultBus` when the args carry neither, so
// a bare `Synth` inside a snapshotted thread takes the carried bus. Only a
// SynthDef that hardcodes `Out.ar(0, ...)` and ignores its arguments stays on
// bus 0: give it an `out` (or `i_out`) argument, which a pattern event fills
// with its `\out`.
//
// Leak bound: a stopped Routine gets no sclang callback (the VM primitive
// `_RoutineStop` just marks the thread done), so entries are pruned lazily:
// when the registry grows past `kMaxEntries`, the dead ones (state == 6, the
// VM's tDone) are dropped, and the oldest entries are dropped if even that is
// not enough. There is NO TempoClock hook: overriding stock `stop`/`clear`
// just to prune earlier would mirror scheduling internals (TempoClock's queue
// layout) for no functional gain and would drift silently on an SC bump.

SC3ThreadBus {
	classvar <registry, <kMaxEntries = 512;

	*initClass {
		registry = IdentityDictionary.new;
	}

	// The bus carried by the CURRENT thread, or nil when this thread has no
	// entry (main thread, a bare clock.sched/defer function, ...). `thisThread`
	// inside a running Routine IS the Routine; a function nested synchronously
	// in it sees the same thread.
	*bus { ^registry.at(thisThread) }

	// What a `.play` should use when its argument is nil: the bus carried by the
	// current thread, else the instance bus of the last eval (`~sc3out`), else
	// nil (the caller then applies its stock default, e.g. 0). Single place for
	// the resolution order shared by 8_SC3Routing.sc.
	*defaultBus { ^this.bus ?? { topEnvironment.at(\sc3out) } }

	// Snapshot the bus for `thread` (the thread that will run the deferral).
	// Called synchronously from the `.play` hooks, while `~sc3out` still holds
	// the value the external wrote for this eval. `defaultBus` makes the
	// snapshot inherit the bus of the thread we are in, so a deferred `.play`
	// started from inside another Routine keeps that Routine's bus.
	*snapshot { |thread|
		var bus;
		// Only a Thread runs user code with `thisThread` pointing at it: a plain
		// Stream (e.g. a PauseStream wrapping a non-Routine stream) is skipped.
		if (thread.isNil or: { thread.isKindOf(Thread).not }) { ^nil };
		bus = this.defaultBus;
		if (bus.isNil) { ^nil }; // no sc3~ context: nothing to carry
		if (registry.size >= kMaxEntries) { this.prune };
		registry.put(thread, bus);
		^bus
	}

	// Drop the entries of threads the VM finished (state 6 = tDone). Called
	// when the registry grows too large.
	*prune {
		var dead = IdentityDictionary.new;
		registry.keysValuesDo { |thread, bus|
			if (thread.state == 6) { dead.put(thread, bus) }
		};
		dead.keysDo { |thread| registry.removeAt(thread) };
		// Still at the limit (threads that never finish): drop entries until
		// back under it. `registry.keys` is a Set, so snapshot it to an Array
		// first; removing from the dictionary while iterating the snapshot is
		// safe. Arbitrary but bounded, which is all the leak guard needs.
		if (registry.size >= kMaxEntries) {
			var keys = registry.keys.as(Array);
			var excess = registry.size - kMaxEntries + 1;
			excess.do { |i|
				if (i < keys.size) { registry.removeAt(keys.at(i)) };
			};
		}
	}
}

+ Routine {
	// `Stream:play` (Stream.sc:206) is inherited by Routine, so `super.play`
	// reaches it: no mirror needed here (unlike Function:play, which Function
	// defines itself and whose superclass has no `play`).
	play { arg clock, quant;
		SC3ThreadBus.snapshot(this);
		^super.play(clock, quant)
	}
}

+ PauseStream {
	// `Tdef(...).play` and `Task(...).play` defer through a PauseStream, whose
	// inner Routine is the thread the clock actually runs. Snapshot it where it
	// is born. Body mirrored from `PauseStream:refresh` (Stream.sc:414): a class
	// extension cannot reach the method it replaces through `super` when the
	// class defines it itself (PauseStream does). Keep in sync if the pinned
	// SuperCollider ever changes it.
	refresh {
		stream = Routine { |inval|
			protect {
				originalStream.embedInStream(inval)
			} {
				this.streamError;
			}
		};
		originalStream.threadPlayer_(this);
		SC3ThreadBus.snapshot(stream);
		// `Pattern:asStream` already built a Routine for `originalStream` when the
		// PauseStream was created (Tdef: `Pprotect(...).asStream`); the PauseStream
		// embeds it, so the body runs in THAT thread. Snapshot it as well when it
		// is a Thread.
		if (originalStream.isKindOf(Thread)) { SC3ThreadBus.snapshot(originalStream) };
	}
}

+ Task {
	// Task builds its Routine at `*new` (Stream.sc:466) and overrides refresh
	// (Stream.sc:480) only to re-point `stream`: the PauseStream hook above
	// never runs for it. Same snapshot, mirrored one-liner.
	refresh {
		stream = originalStream.threadPlayer_(this);
		SC3ThreadBus.snapshot(stream);
	}
}

+ Prout {
	// The Routine a Tdef function runs in (see the header). Mirrors stock
	// `Prout:asStream` (Patterns.sc:174); the bus is inherited from the thread
	// that is embedding the Prout, so a Tdef played from a Routine keeps the
	// bus of the eval that played it.
	asStream {
		var stream = Routine.new(routineFunc);
		SC3ThreadBus.snapshot(stream);
		^stream
	}
}

+ EventStreamPlayer {
	// Patterns: Pbind/Pdef/Pbindef/PatternConductor all build an
	// EventStreamPlayer synchronously during the `.play`. Its `routine` is the
	// thread where `Event:play` runs (`prNext -> playAndDelta`), and `stream` is
	// the Routine where the pattern body runs; both carry the bus of this eval.
	// Mirrors stock `EventStreamPlayer:*new` (Stream.sc:496) — `super.new`
	// reaches `PauseStream:*new` — and keeps the `.event_(...).init` chain.
	*new { arg stream, event;
		var player = super.new(stream).event_(event ?? { Event.default }).init;
		SC3ThreadBus.snapshot(player.routine);
		SC3ThreadBus.snapshot(stream);
		^player
	}
}
