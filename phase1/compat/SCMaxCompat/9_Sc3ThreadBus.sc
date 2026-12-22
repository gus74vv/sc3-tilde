// SPDX-License-Identifier: GPL-3.0-only
// 9_Sc3ThreadBus.sc — a `.play` deferred from a Routine keeps the bus of the
// instance that STARTED it
//
// Problem (reproduced 22-dic with two `[sc3~]` objects): the external writes
// `~sc3out` into the topEnvironment on EVERY eval (sc3_ctx_setup in
// sc3_tilde.cpp), so a `.play` deferred from a Routine/clock reads the bus of
// the LAST eval of ANY instance when it wakes up. With `[sc3~]` on buses 0/1
// and `[sc3~ 2 2]` on buses 2/3, a Routine created in the second object played
// through the first one's buses as soon as the first object was evaluated.
//
// Solution: the deferral carries the bus. `Routine{...}.play` is `Stream:play`
// (Thread/Stream.sc:206 in the pinned 3.14.1): it is called SYNCHRONOUSLY
// during the eval, so `~sc3out` still holds the right value there. This hook
// snapshots it into a registry keyed by the Routine (identity, not name) BEFORE
// the clock is touched; when the Routine wakes up, `thisThread` IS the Routine,
// and the three `.play` defaults in 8_SC3Routing.sc consult the registry first:
//
//   explicit out:/outbus:  >  registry[thisThread]  >  ~sc3out  >  0
//
// The synchronous eval (main thread, no registry entry) falls through to the
// global, exactly as before: retro-compatible.
//
// Why an IdentityDictionary: the ivars of Thread have a FIXED layout (the class
// header of Thread.sc forbids adding any) and its `environment` slot has no
// accessor, so the bus cannot live on the Thread itself. A dictionary keyed by
// object identity is the only place a per-Routine value can go.
//
// Scope: the hook sits on `+ Routine { play }` (a mirror of `Stream:play`,
// which `Routine : Thread : Stream` inherits), so it covers `Routine` and its
// subclasses (e.g. `FuncStreamAsRoutine`) — the deferred case the external
// documents. It does NOT cover `Task`/`PauseStream`: `Task : PauseStream :
// Stream` is a separate branch whose `play` is `PauseStream:play` (it overrides
// `Stream:play`) and which starts its internal Routine via `clock.sched`, never
// through `Routine:play` — so no snapshot is taken. A bare function scheduled
// with `clock.sched`/`defer` likewise bypasses `Routine:play` and would need a
// separate snapshot/restore patch on `Clock`; both are left alone (documented
// in the README) — pass an explicit `out:`/`outbus:` for those. Patterns play
// through `Pattern:play` (asEventStreamPlayer), a different path, untouched.
//
// Leak bound: a stopped Routine gets no sclang callback (the VM primitive
// `_RoutineStop` just marks the thread done), so entries are pruned lazily:
// when the registry grows past `kMaxEntries`, the dead ones (state == 6, the
// VM's tDone) are dropped, and the oldest entries are dropped if even that is
// not enough. `TempoClock:stop`/`TempoClock:clear` also prune, which covers
// CmdPeriod (`TempoClock:cmdPeriod` calls `clear` + `stop` on the non-
// permanent clocks). NOTE: the hook is on `TempoClock`, NOT on `Clock`: the
// base `Clock:stop`/`Clock:clear` are shadowed by `TempoClock` (it redefines
// them with its own primitives), so hooking the base class would never run for
// the `TempoClock.default` that `Routine.play` uses.

SC3ThreadBus {
	classvar <registry, <kMaxEntries = 512;

	*initClass {
		registry = IdentityDictionary.new;
	}

	// Snapshot the bus of the instance that is STARTING the deferral. Called
	// synchronously from `Stream:play` (see the hook at the end of this file),
	// while `~sc3out` still holds the value the external wrote for this eval.
	*snapshot { |thread|
		var bus;
		if (thread.isNil) { ^nil };
		bus = topEnvironment.at(\sc3out);
		if (bus.isNil) { ^nil }; // no sc3~ context: nothing to carry
		if (registry.size >= kMaxEntries) { this.prune };
		registry.put(thread, bus);
		^bus
	}

	// The bus carried by the CURRENT thread, or nil (the caller then falls
	// through to ~sc3out, as before). `thisThread` inside a running Routine IS
	// the Routine; a function nested synchronously in it sees the same thread.
	*bus { ^registry.at(thisThread) }

	// Drop the entries of threads the VM finished (state 6 = tDone). Called
	// when the registry grows too large, and from the TempoClock prune hook.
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
	// Mirror of `Stream:play` (Thread/Stream.sc:206 in the pinned 3.14.1), with
	// the bus snapshot in front. The body is copied because a class extension
	// cannot reach the method it replaces through `super` (the same reason
	// 8_SC3Routing.sc mirrors `Function:play`); keep it in sync if the pinned
	// SuperCollider ever changes `Stream:play`.
	play { arg clock, quant;
		SC3ThreadBus.snapshot(this);
		clock = clock ? TempoClock.default;
		clock.play(this, quant.asQuant);
	}
}

+ TempoClock {
	// Prune hook: a CmdPeriod (`TempoClock:cmdPeriod`) calls `clear` and `stop`
	// on the non-permanent clocks, which is the moment the deferred Routines of
	// a previous eval are known to be dead. Mirrors `TempoClock:stop` /
	// `TempoClock:clear` (Common/Core/Clock.sc), kept in sync as above; the
	// hook is here and NOT on `Clock` because `TempoClock` redefines both with
	// its own primitives (a `+ Clock` hook would never run for the default).
	stop {
		this.changed(\stop);
		this.releaseDependants;
		all.take(this);
		this.prStop;
		SC3ThreadBus.prune;
	}

	clear { arg releaseNodes = true;
		// flag tells EventStreamPlayers that CmdPeriod is removing them, so
		// nodes are already freed
		if (queue.size > 1) {
			forBy(1, queue.size-1, 3) {|i|
				queue[i+1].removedFromScheduler(releaseNodes)
			};
		};
		SC3ThreadBus.prune;
		^this.prClear;
	}
}