// SPDX-License-Identifier: GPL-3.0-only
// threadbus_logic_test.cpp — logic gate of the per-instance bus for a deferred
// `.play` (SCMaxCompat/9_Sc3ThreadBus.sc). NO server, NO World, NO Max: it only
// exercises the sclang side (the registry, the Stream:play snapshot and the
// resolution order of 8_SC3Routing.sc).
//
// The race the fix targets (reproduced 22-dic with two `[sc3~]` objects):
//   eval A (instance buses 2/3) creates a Routine and plays it;
//   eval B (instance buses 0/1) runs afterwards and overwrites ~sc3out;
//   when the Routine wakes up it must STILL see bus 2, not the global 0.
// The snapshot is taken SYNCHRONOUSLY at `.play` time (Stream:play runs during
// the eval), so the registry can be checked without waiting for the clock.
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
	check(true, "sclang booted with stock + SCMaxCompat (9_Sc3ThreadBus compiled)");

	// 0) The module is loaded and the registry exists.
	{
		const std::string out = run(client, "SC3ThreadBus.registry.notNil.postln;");
		check(out.find("true") != std::string::npos,
		      "SC3ThreadBus.registry exists after boot: " + out);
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
	//    entry) still falls through to ~sc3out.
	{
		const std::string out = run(client, R"SC3(
topEnvironment.put(\sc3out, 6);
("SYNC=" ++ (SC3ThreadBus.bus ?? { topEnvironment.at(\sc3out) })).postln;
)SC3");
		check(out.find("SYNC=6") != std::string::npos,
		      "a synchronous resolution falls through to ~sc3out (6): " + out);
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
		const std::string sizeOut = run(client, R"SC3(
topEnvironment.put(\sc3out, 1);
1000.do { SC3ThreadBus.snapshot(Routine { 1 }) };
SC3ThreadBus.registry.size.postln;
)SC3");
		const bool noError = sizeOut.find("ERROR") == std::string::npos &&
		                     sizeOut.find("not understood") == std::string::npos &&
		                     sizeOut.find("full") == std::string::npos;
		check(noError, "prune ran over 1000 snapshots without error: " + sizeOut);
		// snapshot/post nothing else, so the only posted value is the size number
		const long size = std::atol(sizeOut.c_str());
		std::printf("       (posted registry size = %ld)\n", size);
		check(size > 0 && size <= 512,
		      "the registry size stays within the 512 limit: " + sizeOut);
	}

	// 6) Scope boundary, empirically (the Tdef question). The snapshot hook is
	//    on `+ Routine { play }`. `Routine{...}.play` snapshots the bus into the
	//    registry; `Tdef(...).play` and `Task({...}).play` route through
	//    `PauseStream:play` (TaskProxy:play -> playOnce -> PauseStream.play, which
	//    launches via clock.schedAbs at Stream.sc:355), never through
	//    `Routine:play` -- so they take NO snapshot. With no registry entry the
	//    deferred body's SC3ThreadBus.bus is nil and 8_SC3Routing falls back to
	//    the global ~sc3out. (Headless has no clock pump, so the body is not run
	//    here; the decisive synchronous fact is that .play leaves the registry
	//    untouched.) The registry is emptied first: test 5 left it at the 512
	//    cap, where a fresh snapshot would prune and skew the counts.
	{
		const std::string out = run(client, R"SC3(
("TDEF-AVAIL=" ++ Tdef.notNil.asString).postln;
SC3ThreadBus.registry.keys.as(Array).do({ |k| SC3ThreadBus.registry.removeAt(k) });
topEnvironment.put(\sc3out, 2);
~r = Routine { 1 }.play;
("ROUTINE-SIZE=" ++ SC3ThreadBus.registry.size).postln;
("ROUTINE-CARRIES=" ++ SC3ThreadBus.registry.at(~r)).postln;
Tdef(\scopeTest, { 1 }).play;
("TDEF-SIZE=" ++ SC3ThreadBus.registry.size).postln;
Task({ 1 }).play;
("TASK-SIZE=" ++ SC3ThreadBus.registry.size).postln;
~unsnap = Routine { ("UNSNAP-BUS=" ++ SC3ThreadBus.bus.asString).postln; };
~unsnap.value;
)SC3");
		check(out.find("TDEF-AVAIL=true") != std::string::npos,
		      "JITLib Tdef is available in the headless boot: " + out);
		check(out.find("ROUTINE-SIZE=1") != std::string::npos,
		      "Routine.play snapshots: the registry grows to 1: " + out);
		check(out.find("ROUTINE-CARRIES=2") != std::string::npos,
		      "the Routine snapshot carries bus 2: " + out);
		check(out.find("TDEF-SIZE=1") != std::string::npos,
		      "Tdef.play takes NO snapshot (registry stays 1) -> uncovered: " + out);
		check(out.find("TASK-SIZE=1") != std::string::npos,
		      "Task.play takes NO snapshot (registry stays 1) -> uncovered: " + out);
		check(out.find("UNSNAP-BUS=nil") != std::string::npos,
		      "a thread with no registry entry resolves to nil (-> ~sc3out fallback): " + out);
	}

	client.shutdownLibrary();
	client.shutdownRuntime();
	std::printf(gAllOk ? "== threadbus_logic_test: OK ==\n"
	                   : "== threadbus_logic_test: FAIL ==\n");
	return gAllOk ? 0 : 1;
}