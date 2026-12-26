// SPDX-License-Identifier: GPL-3.0-only
// threadbus_logic_test.cpp — logic gate of the per-instance bus for a deferred
// `.play` (SCMaxCompat/SystemOverwrites/10_Sc3ThreadBus.sc). NO server, NO World,
// NO Max: it only exercises the sclang side (the registry, the `.play` snapshots
// and the resolution order of SystemOverwrites/8_SC3Routing.sc).
//
// The race the fix targets (reproduced 22-dic with two `[sc3~]` objects):
//   eval A (instance buses 2/3) creates a Routine and plays it;
//   eval B (instance buses 0/1) runs afterwards and overwrites ~sc3out;
//   when the Routine wakes up it must STILL see bus 2, not the global 0.
// The snapshot is taken SYNCHRONOUSLY at `.play` time (Routine:play /
// PauseStream:refresh / Task:refresh / EventStreamPlayer:*new run during the
// eval), so the registry can be checked without waiting for the clock. The
// end-to-end deferred run (real TempoClock, audio on the buses) lives in
// multi_test.cpp, tests 7e and 7f.
//
// The class library is the fixture `../build/cl/SCClassLibrary` (stock +
// SCMaxCompat, symlinked from build/SCClassLibrary); the Makefile refreshes the
// module copy so this never runs against a stale 10_Sc3ThreadBus.sc.
//
// Usage: make -C external threadbus_logic_test
#include "../phase1/TestClient.h"

#include <cstdio>
#include <string>

static bool gAllOk = true;
static bool check(bool cond, const std::string &what)
{
	gAllOk = gAllOk && cond;
	std::printf("[%s] %s\n", cond ? "OK " : "FAIL", what.c_str());
	return cond;
}

// Evaluate `code` and return everything it posted (markers included).
static std::string run(TestClient &c, const std::string &code)
{
	c.clearPost();
	c.evaluate(code);
	return c.mPost;
}

static const char *kClearRegistry =
    "SC3ThreadBus.registry.keys.as(Array).do({ |k| SC3ThreadBus.registry.removeAt(k) });\n";

int main()
{
	// unbuffered: the harness can crash at shutdown (boost/asio teardown) and a
	// fully-buffered stdout would lose every check printed before it.
	setbuf(stdout, NULL);
	TestClient client;
	if (!client.boot(/*withUserQuarks=*/false)) {
		std::printf("[FAIL] boot: %s\n%s\n", client.mPost.c_str(), client.mErr.c_str());
		return 1;
	}
	check(true, "sclang booted with stock + SCMaxCompat (10_Sc3ThreadBus compiled)");

	// 0) The module is loaded and its API exists.
	{
		const std::string out = run(client, R"SC3(
SC3ThreadBus.registry.notNil.postln;
SC3ThreadBus.defaultBus.class.postln;
)SC3");
		check(out.find("true") != std::string::npos,
		      "SC3ThreadBus.registry exists after boot: " + out);
		check(out.find("Interpreter") == std::string::npos &&
		          out.find("DoesNotUnderstand") == std::string::npos,
		      "SC3ThreadBus.defaultBus is defined: " + out);
	}

	// 1) The race: ~sc3out = 2, play a Routine (the snapshot is synchronous),
	//    then overwrite ~sc3out = 0 (the "other instance" eval). The registry
	//    must still carry 2 for that Routine.
	{
		const std::string out = run(client, R"SC3(
topEnvironment.put(\sc3out, 2);
topEnvironment.put(\sc3n, 2);
~r = Routine { 1 }.play;
("CARRIED=" ++ SC3ThreadBus.registry.at(~r)).postln;
topEnvironment.put(\sc3out, 0);
("AFTER-OVERWRITE=" ++ SC3ThreadBus.registry.at(~r)).postln;
)SC3");
		check(out.find("CARRIED=2") != std::string::npos,
		      "the snapshot at .play time carries bus 2: " + out);
		check(out.find("AFTER-OVERWRITE=2") != std::string::npos,
		      "the registry entry survives the ~sc3out overwrite (bus 2, not 0): " + out);
	}

	// 2) The deferred resolution: when the Routine's body runs, thisThread IS
	//    the Routine and SC3ThreadBus.bus answers the carried bus even though the
	//    global was overwritten. A headless TestClient has no clock pump (tick()
	//    does not advance TempoClock), so instead of `.play` + wait, resume the
	//    Routine SYNCHRONOUSLY with `.value`: the VM runs its body with
	//    thisThread = the Routine, exactly the deferred context. The snapshot is
	//    taken manually with SC3ThreadBus.snapshot (what `.play` does — proven in
	//    test 1 to fire on `.play`).
	{
		const std::string out = run(client, R"SC3(
topEnvironment.put(\sc3out, 2);
~r2 = Routine { ("DEFERRED=" ++ SC3ThreadBus.bus.asString).postln; };
SC3ThreadBus.snapshot(~r2);
topEnvironment.put(\sc3out, 0);
~r2.value;
)SC3");
		check(out.find("DEFERRED=2") != std::string::npos,
		      "the deferred Routine resolves to bus 2 (thisThread registry): " + out);
	}

	// 3) Retro-compatibility: a SYNCHRONOUS resolution (main thread, no registry
	//    entry) falls through to ~sc3out via defaultBus, and bus itself is nil.
	{
		const std::string out = run(client, R"SC3(
topEnvironment.put(\sc3out, 6);
("SYNC=" ++ SC3ThreadBus.defaultBus.asString).postln;
("SYNCNIL=" ++ SC3ThreadBus.bus.asString).postln;
)SC3");
		check(out.find("SYNC=6") != std::string::npos,
		      "defaultBus in a synchronous eval falls through to ~sc3out (6): " + out);
		check(out.find("SYNCNIL=nil") != std::string::npos,
		      "bus is nil outside a snapshotted thread: " + out);
	}

	// 4) No ~sc3out context: the snapshot stores nothing, the resolution is nil
	//    (the caller then uses 0, stock behaviour).
	{
		const std::string out = run(client, R"SC3(
topEnvironment.put(\sc3out, nil);
~r3 = Routine { ("NILCARRIED=" ++ SC3ThreadBus.bus.asString).postln; };
SC3ThreadBus.snapshot(~r3);
~r3.value;
)SC3");
		check(out.find("NILCARRIED=nil") != std::string::npos,
		      "without ~sc3out the registry carries nothing (nil): " + out);
	}

	// 5) The prune keeps the registry bounded. Snapshot 1000 Routines that are
	//    NEVER played (so the clock/scheduler queue is not involved — playing them
	//    would overflow TempoClock's queue, a test artifact). Unplayed Routines
	//    are state tInit, not tDone, so this exercises the drop-to-limit fallback.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 1);
1000.do { SC3ThreadBus.snapshot(Routine { 1 }) };
("SIZE=" ++ SC3ThreadBus.registry.size).postln;
)SC3";
		const std::string out = run(client, code);
		const bool noError = out.find("ERROR") == std::string::npos &&
		                     out.find("not understood") == std::string::npos;
		check(noError, "prune ran over 1000 snapshots without error: " + out);
		check(out.find("SIZE=512") != std::string::npos,
		      "the saturated registry stays exactly at the 512 cap: " + out);
	}

	// 6) The prune drops DEAD threads first (state 6 = tDone), keeping the live
	//    ones. One finished Routine + live ones up to the cap: the next snapshot
	//    prunes the dead entry instead of evicting a live one.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 3);
~dead = Routine { 1 }; ~dead.value;
SC3ThreadBus.snapshot(~dead);
511.do { SC3ThreadBus.snapshot(Routine { 1 }) };
("AT-CAP=" ++ SC3ThreadBus.registry.size).postln;
SC3ThreadBus.snapshot(Routine { 1 });
("DEAD-DROPPED=" ++ SC3ThreadBus.registry.at(~dead).isNil).postln;
("SIZE-AFTER=" ++ SC3ThreadBus.registry.size).postln;
)SC3";
		const std::string out = run(client, code);
		check(out.find("AT-CAP=512") != std::string::npos,
		      "the registry is at the cap before the pruning snapshot: " + out);
		check(out.find("DEAD-DROPPED=true") != std::string::npos,
		      "prune drops the finished Routine's entry: " + out);
		check(out.find("SIZE-AFTER=512") != std::string::npos,
		      "the live entries stay (size back at 512 after the new put): " + out);
	}

	// 7) Nested deferral: a Routine started from INSIDE a thread that already
	//    carries a bus inherits it instead of re-reading ~sc3out (which by then
	//    may be another instance's bus). Regression: the first version of
	//    *snapshot read topEnvironment directly and the inner Routine took 0.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 2); topEnvironment.put(\sc3n, 2);
~outer = Routine { ~inner = Routine { 1 }.play; };
SC3ThreadBus.snapshot(~outer);
topEnvironment.put(\sc3out, 0);
~outer.value;
("OUTER=" ++ SC3ThreadBus.registry.at(~outer)).postln;
("INNER=" ++ SC3ThreadBus.registry.at(~inner)).postln;
)SC3";
		const std::string out = run(client, code);
		check(out.find("OUTER=2") != std::string::npos,
		      "the outer Routine carries bus 2: " + out);
		check(out.find("INNER=2") != std::string::npos,
		      "a Routine played from inside it inherits 2 (not the global 0): " + out);
	}

	// 8) Task: `Task(...).play` goes through PauseStream:play -> Task:refresh,
	//    which points `stream` at the Routine Task built at *new. That Routine is
	//    the thread the body runs in and must carry the eval's bus.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 4); topEnvironment.put(\sc3n, 2);
~t = Task { ("TASKBUS=" ++ SC3ThreadBus.bus.asString).postln; };
~t.play;
topEnvironment.put(\sc3out, 0);
("TASK-CARRIES=" ++ SC3ThreadBus.registry.at(~t.stream)).postln;
~t.stream.value;
)SC3";
		const std::string out = run(client, code);
		check(out.find("TASK-CARRIES=4") != std::string::npos,
		      "Task.play snapshots its inner Routine with bus 4: " + out);
		check(out.find("TASKBUS=4") != std::string::npos,
		      "the Task body resolves to bus 4 after the overwrite: " + out);
	}

	// 9) Tdef: `Tdef(...).play` builds a PauseStream (TaskProxy:playOnce) whose
	//    inner Routine is snapshotted by the PauseStream:refresh hook, and the
	//    user function runs in the Prout Routine that TaskProxy:embedInStream
	//    creates at wake-up time (inherits the bus from the PauseStream Routine).
	//    `Tdef(...).fork` plays a Routine instead, so Routine:play covers it.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 5); topEnvironment.put(\sc3n, 2);
Tdef(\scopeTest, { ("TDEFBUS=" ++ SC3ThreadBus.bus.asString).postln; }).play;
("TDEF-CARRIES=" ++ SC3ThreadBus.registry.at(Tdef(\scopeTest).player.stream)).postln;
topEnvironment.put(\sc3out, 0);
Tdef(\scopeTest).player.stream.value;
topEnvironment.put(\sc3out, 5);
~fr = Tdef(\forkTest, { ("FORKBUS=" ++ SC3ThreadBus.bus.asString).postln; }).fork;
("FORK-CARRIES=" ++ SC3ThreadBus.registry.at(~fr)).postln;
topEnvironment.put(\sc3out, 0);
~fr.value;
)SC3";
		const std::string out = run(client, code);
		check(out.find("TDEF-CARRIES=5") != std::string::npos,
		      "Tdef(...).play snapshots the PauseStream Routine with bus 5: " + out);
		check(out.find("TDEFBUS=5") != std::string::npos,
		      "the Tdef function resolves to bus 5 after the overwrite: " + out);
		check(out.find("FORK-CARRIES=5") != std::string::npos,
		      "Tdef(...).fork snapshots its Routine with bus 5: " + out);
		check(out.find("FORKBUS=5") != std::string::npos,
		      "the forked Tdef body resolves to bus 5 after the overwrite: " + out);
	}

	// 10) Event:play defaults \out from the bus (Pbind / raw event). Stock events
	//     inherit \out: 0 from serverEvent in Event.default.parentEvents, so in a
	//     2nd instance the events wrote into the 1st one's bus block. The default
	//     is applied only when the event has no \out of its own (Event:keys lists
	//     the event's own keys only: an explicit \out, 0 wins, and without ~sc3out
	//     nothing is put). A custom event type records ~out with no server involved.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
Event.addEventType(\sc3probe, { |server| ("PROBEOUT-" ++ ~id ++ "=" ++ ~out).postln });
topEnvironment.put(\sc3out, 2); topEnvironment.put(\sc3n, 2);
~e1 = Pbind(\degree, 0, \dur, 1, \type, \sc3probe, \id, \E1).asStream.next(Event.default.copy); ~e1.play;
~e2 = Pbind(\degree, 0, \dur, 1, \type, \sc3probe, \id, \E2, \out, 0).asStream.next(Event.default.copy); ~e2.play;
~e3 = Pbind(\degree, 0, \dur, 1, \type, \sc3probe, \id, \E3, \out, 7).asStream.next(Event.default.copy); ~e3.play;
topEnvironment.put(\sc3out, nil);
~e4 = Pbind(\degree, 0, \dur, 1, \type, \sc3probe, \id, \E4).asStream.next(Event.default.copy); ~e4.play;
("OWN4=" ++ ~e4.keys.includes(\out)).postln;
)SC3";
		const std::string out = run(client, code);
		check(out.find("PROBEOUT-E1=2") != std::string::npos,
		      "Event:play defaults out to the instance bus 2: " + out);
		check(out.find("PROBEOUT-E2=0") != std::string::npos,
		      "an explicit \\out, 0 in the event wins over the bus: " + out);
		check(out.find("PROBEOUT-E3=7") != std::string::npos,
		      "an explicit \\out, 7 in the event wins over the bus: " + out);
		check(out.find("PROBEOUT-E4=0") != std::string::npos,
		      "without ~sc3out the stock default (out 0) stays: " + out);
		check(out.find("OWN4=false") != std::string::npos,
		      "no ~sc3out: the event is not given an own \\out: " + out);
	}

	// 11) Pbind: Pbind(...).play goes through Pattern:play -> EventStreamPlayer,
	//     which runs the pattern body in its originalStream Routine and Event:play
	//     in its routine. EventStreamPlayer:*new snapshots both at construction
	//     time (synchronous with the eval); after another eval overwrites ~sc3out,
	//     the body and the event still resolve to bus 2. Driven with a far-future
	//     quant (no clock pump here): the snapshot and the registry lookups are
	//     synchronous, and routine.next(0) runs prNext in the player's routine
	//     thread, exactly the deferred context.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 2); topEnvironment.put(\sc3n, 2);
~pb = Pbind(\degree, 0, \dur, 1, \type, \sc3probe, \id, \PB,
	\x, Pfunc({ ("BODYBUS=" ++ SC3ThreadBus.bus.asString).postln;
		~innerR = Routine { ("INNERR=" ++ SC3ThreadBus.bus.asString).postln; }.play; 0 })
).play(nil, nil, 100000);
topEnvironment.put(\sc3out, 0);
("PB-ROUTINE=" ++ SC3ThreadBus.registry.at(~pb.routine)).postln;
("PB-STREAM=" ++ SC3ThreadBus.registry.at(~pb.originalStream)).postln;
~pb.routine.next(0);
("INNER-CARRIES=" ++ SC3ThreadBus.registry.at(~innerR)).postln;
~innerR.value;
~pb.stop;
)SC3";
		const std::string out = run(client, code);
		check(out.find("PB-ROUTINE=2") != std::string::npos,
		      "Pbind(...).play snapshots the EventStreamPlayer routine with bus 2: " + out);
		check(out.find("PB-STREAM=2") != std::string::npos,
		      "Pbind(...).play snapshots the pattern stream Routine with bus 2: " + out);
		check(out.find("BODYBUS=2") != std::string::npos,
		      "the Pbind body resolves to bus 2 after the ~sc3out overwrite: " + out);
		check(out.find("PROBEOUT-PB=2") != std::string::npos,
		      "the Pbind event gets out = 2 after the ~sc3out overwrite: " + out);
		check(out.find("INNER-CARRIES=2") != std::string::npos,
		      "a Routine played from inside the Pbind body inherits 2: " + out);
		check(out.find("INNERR=2") != std::string::npos,
		      "the nested Routine resolves to bus 2: " + out);
	}

	// 12) Pdef (EventPatternProxy, also Pbindef): its play builds the
	//     EventStreamPlayer directly (not through Pattern:play), so it depends on
	//     the same EventStreamPlayer:*new hook. Same race: bus 5 at .play time,
	//     overwritten to 0 before the event runs.
	{
		std::string code = kClearRegistry;
		code += R"SC3(
topEnvironment.put(\sc3out, 5); topEnvironment.put(\sc3n, 2);
Pdef(\sc3pdef, Pbind(\degree, 0, \dur, 1, \type, \sc3probe, \id, \PD)).play(nil, nil, 100000);
topEnvironment.put(\sc3out, 0);
("PDEF-ROUTINE=" ++ SC3ThreadBus.registry.at(Pdef(\sc3pdef).player.routine)).postln;
("PDEF-STREAM=" ++ SC3ThreadBus.registry.at(Pdef(\sc3pdef).player.originalStream)).postln;
Pdef(\sc3pdef).player.routine.next(0);
Pdef(\sc3pdef).stop; Pdef(\sc3pdef).clear;
)SC3";
		const std::string out = run(client, code);
		check(out.find("PDEF-ROUTINE=5") != std::string::npos,
		      "Pdef(...).play snapshots the EventStreamPlayer routine with bus 5: " + out);
		check(out.find("PDEF-STREAM=5") != std::string::npos,
		      "Pdef(...).play snapshots its stream Routine with bus 5: " + out);
		check(out.find("PROBEOUT-PD=5") != std::string::npos,
		      "a Pdef event gets out = 5 after the ~sc3out overwrite: " + out);
	}

	// 13) The bus decision inside a Tdef loop across `wait` yields: a Tdef
	//     played from the bare instance (bus 0) keeps resolving bus 0 for
	//     every `Function:play` even after another instance overwrites
	//     ~sc3out — the Prout Routine's registry entry is the one decision
	//     point, and it survives rescheduling. (Reported from a multichannel
	//     `a.play` loop: the multichannel part only affects envelope
	//     duration, never the bus.) Stepped manually with .next, as in the
	//     Pdef case above.
	{
		const std::string out = run(client, R"SC3(
SC3ThreadBus.registry.keys.as(Array).do({ |k| SC3ThreadBus.registry.removeAt(k) });
topEnvironment.put(\sc3out, 0); topEnvironment.put(\sc3n, 2);
Tdef(\probeLoop, {
	6.do {
		("ITER-BUS=" ++ SC3ThreadBus.defaultBus.asString).postln;
		0.25.wait;
	}
}).play;
topEnvironment.put(\sc3out, 2);
6.do { Tdef(\probeLoop).player.stream.next(0) };
)SC3");
		int zeros = 0, twos = 0;
		size_t pos = 0;
		while ((pos = out.find("ITER-BUS=", pos)) != std::string::npos) {
			if (out[pos + 9] == '0') ++zeros;
			if (out[pos + 9] == '2') ++twos;
			++pos;
		}
		check(zeros == 6 && twos == 0,
		      "all 6 Tdef-loop iterations resolve bus 0 after the ~sc3out "
		      "overwrite: " + out);
	}

	// 14) *snapshot only accepts a Thread: a non-Thread stream (a plain Stream
	//     wrapped by a PauseStream, e.g.) is skipped instead of polluting the
	//     registry (prune reads state, which only a Thread has).
	{
		const std::string out = run(client, R"SC3(
topEnvironment.put(\sc3out, 2);
("GUARD=" ++ SC3ThreadBus.snapshot(1).asString).postln;
)SC3");
		check(out.find("GUARD=nil") != std::string::npos,
		      "snapshot of a non-Thread returns nil and stores nothing: " + out);
	}

	// 15) `Synth.sc3Args` (8_SC3Routing.sc, + Synth): a direct Synth with no
	//     \out/\i_out gets the instance bus injected, an explicit one wins,
	//     and a Routine's carried bus (not the last eval's ~sc3out) is used.
	//     This is the overlapGrain shape: Routine { Synth(\def, [\freq, ...]) }
	//     with no \out, which used to fall back to the SynthDef's out = 0.
	{
		const std::string out = run(client, R"SC3(
SC3ThreadBus.registry.keys.as(Array).do({ |k| SC3ThreadBus.registry.removeAt(k) });
topEnvironment.put(\sc3out, 2); topEnvironment.put(\sc3n, 2);
("SYNTH-NIL=" ++ Synth.sc3Args(nil)).postln;
("SYNTH-BARE=" ++ Synth.sc3Args([\freq, 440, \amp, 0.2])).postln;
("SYNTH-EXPLICIT=" ++ Synth.sc3Args([\out, 0, \freq, 440])).postln;
("SYNTH-I=" ++ Synth.sc3Args([\i_out, 5, \freq, 440])).postln;
("SYNTH-ODD=" ++ Synth.sc3Args([\freq])).postln;
~rs = Routine { ("SYNTH-DEFERRED=" ++ Synth.sc3Args([\freq, 440])).postln };
SC3ThreadBus.snapshot(~rs);
topEnvironment.put(\sc3out, 0);
~rs.value;
topEnvironment.put(\sc3out, nil);
("SYNTH-NOCTX=" ++ Synth.sc3Args([\freq, 440])).postln;
)SC3");
		check(out.find("SYNTH-NIL=[i_out, 2, out, 2]") != std::string::npos,
		      "Synth with no args gets \\i_out/\\out injected: " + out);
		check(out.find("SYNTH-BARE=[i_out, 2, out, 2, freq, 440, amp, 0.2]") !=
		          std::string::npos,
		      "Synth without \\out gets the instance bus prepended: " + out);
		check(out.find("SYNTH-EXPLICIT=[out, 0, freq, 440]") != std::string::npos,
		      "an explicit \\out, 0 wins over ~sc3out: " + out);
		check(out.find("SYNTH-I=[i_out, 5, freq, 440]") != std::string::npos,
		      "an explicit \\i_out wins too: " + out);
		check(out.find("SYNTH-ODD=[freq]") != std::string::npos,
		      "a malformed (odd) args array is left untouched: " + out);
		check(out.find("SYNTH-DEFERRED=[i_out, 2, out, 2, freq, 440]") !=
		          std::string::npos,
		      "a Synth inside a snapshotted Routine uses the carried bus 2, "
		      "not the overwritten ~sc3out: " + out);
		check(out.find("SYNTH-NOCTX=[freq, 440]") != std::string::npos,
		      "without ~sc3out the args are stock (no injection): " + out);
	}

	client.shutdownLibrary();
	client.shutdownRuntime();
	std::printf(gAllOk ? "== threadbus_logic_test: OK ==\n"
	                   : "== threadbus_logic_test: FAIL ==\n");
	return gAllOk ? 0 : 1;
}
