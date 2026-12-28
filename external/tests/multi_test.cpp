// SPDX-License-Identifier: GPL-3.0-only
// multi_test.cpp — headless gate of 3.5 (multi-instance through buses).
//
// Verifies the render model of the engine without Max: the World advances **a
// single time per absolute sample position** and each instance (`Sc3AudioCursor`)
// reads its own bus window from the same stream.
//
//   1. two cursors of the same bus, on the same "tick" ⇒ identical samples and the
//      World advanced `frames` (not 2×frames)
//   2. per-bus isolation: a Synth that writes only to bus 2 does not sound on the
//      cursor of bus 0 (and bus 2 does sound)
//   3. different windows (64 vs 128 frames) over the same stream ⇒ the content
//      matches (same audio, different "signal vector")
//   4. bus with no writers ⇒ exact silence (mAudioBusTouched: stopping the Synth
//      does not leave the last block stuck)
//   5. cursor more than the whole history behind ⇒ underrun counted + jump to the
//      present, without blocking or crashing
//   6. resetCursor() leaves the cursor at the "now" of the stream
//
// Usage: ./build/multi_test [port]
//        SC3_CL_DIR / SC3_COMPAT_DIR / SC3_DEBUG_OSC as in engine_test.
//
// Port: default 0 = AUTO (the kernel picks it) ⇒ runs with the SC IDE open.

#include "../Sc3Engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

static bool gAllOk = true;
static bool check(bool cond, const std::string &what)
{
	gAllOk = gAllOk && cond;
	std::printf("[%s] %s\n", cond ? "OK " : "FAIL", what.c_str());
	return cond;
}

static double rms(const std::vector<double> &v)
{
	if (v.empty())
		return 0.0;
	double acc = 0.0;
	for (double s : v)
		acc += s * s;
	return std::sqrt(acc / (double)v.size());
}

static bool allZero(const std::vector<double> &v)
{
	for (double s : v)
		if (s != 0.0)
			return false;
	return true;
}

static std::string evalWait(Sc3Engine &eng, const std::string &code,
                            const std::string &marker, int timeoutMs = 4000)
{
	eng.eval(code);
	std::string acc;
	const auto t0 = std::chrono::steady_clock::now();
	while (std::chrono::duration_cast<std::chrono::milliseconds>(
	           std::chrono::steady_clock::now() - t0)
	           .count() < timeoutMs) {
		acc += eng.takePost();
		if (acc.find(marker) != std::string::npos)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return acc;
}

// Same, but with the instance setup in its OWN compile — the way the external
// feeds ~sc3out/~sc3n to the user code (sc3_ctx_setup in sc3_tilde.cpp).
static std::string evalWaitSetup(Sc3Engine &eng, const std::string &setup,
                                 const std::string &code, const std::string &marker,
                                 int timeoutMs = 4000)
{
	eng.evalWithSetup(setup, code);
	std::string acc;
	const auto t0 = std::chrono::steady_clock::now();
	while (std::chrono::duration_cast<std::chrono::milliseconds>(
	           std::chrono::steady_clock::now() - t0)
	           .count() < timeoutMs) {
		acc += eng.takePost();
		if (acc.find(marker) != std::string::npos)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return acc;
}

int main(int argc, char **argv)
{
	Sc3EngineConfig cfg;
	cfg.port = (argc > 1) ? std::atoi(argv[1]) : 0; // 4.x: 0 = auto
	const char *cldir = std::getenv("SC3_CL_DIR");
	cfg.classLibraryDir = cldir ? cldir : "";
	const char *compat = std::getenv("SC3_COMPAT_DIR");
	cfg.compatDir = compat ? compat : "../phase1/compat/SCMaxCompat";
	cfg.verbose = std::getenv("SC3_DEBUG_OSC") != nullptr;

	Sc3Engine &eng = Sc3Engine::instance();
	if (!eng.open(cfg)) {
		Sc3EngineStatus st = eng.status();
		std::printf("[FAIL] open: %s\n", st.error.c_str());
		return 1;
	}
	if (!eng.waitReady(120000)) {
		Sc3EngineStatus st = eng.status();
		std::printf("[FAIL] boot: %s\n", st.error.c_str());
		std::string e = eng.takeError();
		if (!e.empty())
			std::printf("       err: %s\n", e.c_str());
		eng.release();
		return 1;
	}

	const long n = eng.blockLength();
	const long served = eng.servedBuses();
	std::printf("[info] blockLength=%ld servedBuses=%ld rendered=%llu\n", n, served,
	            (unsigned long long)eng.renderedSamples());
	check(n > 0 && served >= 4, "engine ready with served buses (blockLength " +
	                                std::to_string(n) + ", served " +
	                                std::to_string(served) + ")");
	check(served == std::min<long>(eng.status().worldBuses, Sc3Engine::kServedBuses),
	      "servedBuses = min(worldBuses, kServedBuses)");

	// --- Synth that writes ONLY to bus 2 --------------------------------------
	eng.eval("SynthDef(\\mtone2, { Out.ar(2, SinOsc.ar(440, 0, 0.5)) }).add;");
	for (int i = 0; i < 12; ++i)
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	// The node count is the baseline, not zero: other Synths may still be alive here.
	const long unitsBase = eng.numUnits();
	eng.eval("y = Synth(\\mtone2);");
	// The /s_new is a datagram: it is processed on a render pass, so it needs pulls, and
	// how many depends on the machine. A single pull plus a fixed sleep was enough
	// locally and not on the CI runner (measured there: units=0 after one pull + 30 ms),
	// so poll until the node lands and then let it write a block.
	std::vector<double> warm(64, 0.0);
	{
		Sc3AudioCursor c;
		double *outs[1] = {warm.data()};
		for (int i = 0; i < 300 && eng.numUnits() <= unitsBase; ++i) {
			eng.resetCursor(c);
			(void)eng.pull(c, 2, 1, outs, 64);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
	}
	check(eng.numUnits() > unitsBase, std::string("the Synth was created (units=") +
	                                      std::to_string(eng.numUnits()) + ", baseline " +
	                                      std::to_string(unitsBase) + ")");

	// --- 1. dos cursores, mismo bus, mismo tick -------------------------------
	{
		Sc3AudioCursor a, b;
		eng.resetCursor(a);
		eng.resetCursor(b);
		const uint64_t before = eng.renderedSamples();
		std::vector<double> va(64, -1.0), vb(64, -1.0);
		double *oa[1] = {va.data()};
		double *ob[1] = {vb.data()};
		const bool oka = eng.pull(a, 2, 1, oa, 64);
		const bool okb = eng.pull(b, 2, 1, ob, 64);
		const uint64_t advanced = eng.renderedSamples() - before;
		check(oka && okb, "two cursors on the same bus read the same tick");
		check(advanced == 64, std::string("the World advanced 64 samples, not 128 (advanced ") +
		                          std::to_string((long)advanced) + ")");
		check(va == vb, "the second cursor read the SAME samples (bit-identical)");
		check(rms(va) > 0.1, std::string("bus 2 has signal (RMS ") +
		                         std::to_string(rms(va)) + ")");
	}

	// --- 2. per-bus isolation ------------------------------------------------
	{
		Sc3AudioCursor c0, c2;
		eng.resetCursor(c0);
		eng.resetCursor(c2);
		std::vector<double> l(64, -1.0), r(64, -1.0), m(64, -1.0);
		double *o0[2] = {l.data(), r.data()};
		double *o2[1] = {m.data()};
		const bool ok0 = eng.pull(c0, 0, 2, o0, 64);
		const bool ok2 = eng.pull(c2, 2, 1, o2, 64);
		check(ok0 && ok2, "cursors on different buses coexist (0 and 2)");
		check(allZero(l) && allZero(r), "bus 0 silent (nobody writes there)");
		check(rms(m) > 0.1, std::string("bus 2 sounding (RMS ") + std::to_string(rms(m)) + ")");
	}

	// --- 3. different windows over the same stream ----------------------------
	{
		Sc3AudioCursor c64, c128;
		eng.resetCursor(c64);
		eng.resetCursor(c128);
		std::vector<double> v64, v128(128, -1.0);
		double *o128[1] = {v128.data()};
		const bool ok128 = eng.pull(c128, 2, 1, o128, 128);
		bool ok = ok128;
		for (int i = 0; i < 2; ++i) {
			std::vector<double> v(64, -1.0);
			double *o[1] = {v.data()};
			ok = eng.pull(c64, 2, 1, o, 64) && ok;
			v64.insert(v64.end(), v.begin(), v.end());
		}
		check(ok, "pulls with 64 and 128 frames coexist");
		check(v64 == v128, "64 vs 128 windows match sample by sample");
	}

	// --- 4. bus with no writers ⇒ exact silence ------------------------------
	{
		eng.eval("y.free;"); // cut the only writer of bus 2
		Sc3AudioCursor c;
		eng.resetCursor(c);
		std::vector<double> v(64, -1.0);
		double *o[1] = {v.data()};
		eng.pull(c, 2, 1, o, 64); // one block of margin so the /n_free arrives
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		eng.resetCursor(c);
		std::fill(v.begin(), v.end(), -1.0);
		const bool ok = eng.pull(c, 2, 1, o, 64);
		check(ok, "pull of bus 2 after freeing the Synth");
		check(allZero(v), "a bus with no writers comes out in exact silence (mAudioBusTouched)");
		eng.eval("y = nil;");
	}

	// --- 4b. window spanning a touched and an untouched block (lazy-zero) ------
	{
		eng.eval("y = Synth(\\mtone2);");
		Sc3AudioCursor span, first;
		eng.resetCursor(first);
		std::vector<double> vf(64, -1.0);
		double *of[1] = {vf.data()};
		// Poll until a sounding block, then free and poll until the first
		// silent block: the /n_free is async, so the free must be observed
		// in the rendered stream, not assumed after one pull.
		uint64_t lastSoundingStart = 0;
		bool sawSound = false, sawSilence = false;
		for (int i = 0; i < 300 && !sawSilence; ++i) {
			const uint64_t start = first.pos;
			if (!eng.pull(first, 2, 1, of, 64))
				break;
			if (rms(vf) > 0.1) {
				sawSound = true;
				lastSoundingStart = start;
				eng.eval("y.free;");
			} else if (sawSound) {
				sawSilence = true; // first block rendered after the free
			}
			if (!sawSilence)
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		check(sawSound && sawSilence, "sounding then silent blocks rendered (lazy-zero span)");
		// The window starts at the last sounding block: the next block is
		// untouched, so it must come out as silence, not as a repeat.
		span.pos = lastSoundingStart;
		std::vector<double> v128(128, -1.0);
		double *o128[1] = {v128.data()};
		check(eng.pull(span, 2, 1, o128, 128), "128-frame window spanning touched + untouched blocks");
		std::vector<double> h1(v128.begin(), v128.begin() + 64);
		std::vector<double> h2(v128.begin() + 64, v128.end());
		check(rms(h1) > 0.1, "first half (touched block) has signal");
		check(allZero(h2), "second half (untouched block) is exact silence, not a repeat");
		eng.eval("y = nil;");
	}

	// --- 5. cursor atrasado ⇒ underrun contado y salto al presente ------------
	{
		eng.eval("y = Synth(\\mtone2);");
		Sc3AudioCursor stale, adv;
		eng.resetCursor(stale);
		eng.resetCursor(adv);
		std::vector<double> v(64, 0.0);
		double *o[1] = {v.data()};
		const long underBefore = eng.underruns();
		// advance the World more than the history (>= 4096 samples ⇒ > 64
		// blocks)
		bool ok = true;
		for (int i = 0; i < 80; ++i)
			ok = eng.pull(adv, 2, 1, o, 64) && ok;
		check(ok, "80 blocks ahead (5120 samples > history)");
		const bool staleOk = eng.pull(stale, 2, 1, o, 64);
		check(!staleOk, "the lagging cursor returns false (silence)");
		check(eng.underruns() > underBefore, "the underrun was counted");
		const bool after = eng.pull(stale, 2, 1, o, 64);
		check(after, "after the jump to the present the cursor reads again");
		eng.eval("y.free; y = nil;");
	}

	// --- 6. resetCursor() points at now --------------------------------------
	{
		Sc3AudioCursor c;
		eng.resetCursor(c);
		const uint64_t r = eng.renderedSamples();
		check(c.pos == r, "resetCursor leaves pos = renderedSamples (" + std::to_string((long)r) +
		                      ")");
	}

	// --- 7. JITLib .play uses ~sc3out (SCMaxCompat module) -------------------
	{
		const std::string out = evalWait(eng, R"SC3(
~sc3out = 6; ~sc3n = 2;
Ndef(\mtndef, { SinOsc.ar(300) }).play;
if(Ndef(\mtndef).monitorIndex == 6) { "SC3PLYOK".postln }
	{ ("SC3PLYFAIL:" ++ Ndef(\mtndef).monitorIndex).postln };
)SC3", "SC3PLY");
		check(out.find("SC3PLYOK") != std::string::npos,
		      "the bare .play takes ~sc3out (monitor on bus 6)");
		const std::string out2 = evalWait(eng, R"SC3(
Ndef(\mtndef).stop; Ndef(\mtndef).clear;
~sc3out = 6;
Ndef(\mtndef2, { SinOsc.ar(300) }).play(out: 3);
if(Ndef(\mtndef2).monitorIndex == 3) { "SC3PLYOK2".postln }
	{ ("SC3PLYFAIL2:" ++ Ndef(\mtndef2).monitorIndex).postln };
)SC3", "SC3PLY");
		check(out2.find("SC3PLYOK2") != std::string::npos,
		      "the explicit .play(out: 3) wins over ~sc3out");
		eng.eval("Ndef(\\mtndef2).stop; Ndef(\\mtndef2).clear;");
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// --- 7c. JITLib .playN uses ~sc3out too (SCMaxCompat module) ---------------
	// Stock turns a nil `outs` into 0 (InBus.sc:297) = the hardware buses, so on a
	// 2nd instance a bare .playN wrote into the 1st instance's block: audible, no
	// error, wrong object. The default is the instance bus now, and the channel
	// expansion (bus base + N channels) is stock.
	{
		const std::string out = evalWait(eng, R"SC3(
~sc3out = 4; ~sc3n = 2;
Ndef(\mtnpn, { SinOsc.ar([300, 400]) * 0.1 }).playN;
if(Ndef(\mtnpn).monitor.outs == [4, 5]) { "SC3PNOK".postln }
	{ ("SC3PNFAIL:" ++ Ndef(\mtnpn).monitor.outs).postln };
)SC3", "SC3PN");
		check(out.find("SC3PNOK") != std::string::npos,
		      "a bare .playN takes ~sc3out and expands to its channels ([4, 5]): " + out);
		const std::string out2 = evalWait(eng, R"SC3(
Ndef(\mtnpn2, { SinOsc.ar([300, 400]) * 0.1 }).playN([1, 0]);
if(Ndef(\mtnpn2).monitor.outs == [1, 0]) { "SC3PNOK2".postln }
	{ ("SC3PNFAIL2:" ++ Ndef(\mtnpn2).monitor.outs).postln };
)SC3", "SC3PN");
		check(out2.find("SC3PNOK2") != std::string::npos,
		      "an explicit .playN([1, 0]) wins over ~sc3out and keeps the order: " + out2);
		eng.eval("Ndef(\\mtnpn).clear; Ndef(\\mtnpn2).clear;");
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// --- 7d. Function.play uses ~sc3out too (SCMaxCompat module) --------------
	// `{ ... }.play` is Function:play (Common/Control/asDefName.sc), whose stock
	// default `outbus` is the literal 0: in a 2nd instance it wrote into the 1st
	// one's bus block (audible, no error, wrong object) while Ndef(...).play
	// already honoured ~sc3out. Same default now; an explicit `outbus:` wins and
	// outside a sc3~ (no ~sc3out) it still falls back to 0.
	{
		const std::string setup =
		    "topEnvironment.put(\\sc3out, 2); topEnvironment.put(\\sc3n, 2);";
		auto settle = [&](long bus, int nch, std::vector<double> **out) {
			Sc3AudioCursor c;
			double *o[2] = {out[0]->data(), nch > 1 ? out[1]->data() : nullptr};
			eng.resetCursor(c);
			eng.pull(c, bus, nch, o, 512); // margin for the /s_new
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
			eng.resetCursor(c);
			std::fill(out[0]->begin(), out[0]->end(), 0.0);
			if (nch > 1)
				std::fill(out[1]->begin(), out[1]->end(), 0.0);
			eng.pull(c, bus, nch, o, 512);
		};
		// stereo Function: bus 2 (300 Hz) and bus 3 (700 Hz), bus 0 stays silent.
		evalWaitSetup(eng, setup,
		    "y = { SinOsc.ar([300, 700], 0, 0.2) }.play; \"SC3FNOK\".postln;",
		    "SC3FNOK");
		std::vector<double> l(512, 0.0), r(512, 0.0), z0(512, 0.0);
		std::vector<double> *st[2] = {&l, &r};
		settle(2, 2, st);
		std::vector<double> *mono[2] = {&z0, &z0};
		settle(0, 1, mono);
		check(rms(l) > 0.05 && rms(r) > 0.05,
		      std::string("a bare { ... }.play takes ~sc3out (buses 2 and 3 sound: RMS ") +
		          std::to_string(rms(l)) + " / " + std::to_string(rms(r)) + ")");
		check(rms(z0) < 0.001,
		      "it no longer lands on the first instance's block (bus 0 silent): RMS " +
		          std::to_string(rms(z0)));
		// an explicit outbus wins over ~sc3out.
		evalWaitSetup(eng, setup,
		    "y.free; y = { SinOsc.ar(300, 0, 0.2) }.play(outbus: 4); "
		    "\"SC3FNOK2\".postln;",
		    "SC3FNOK2");
		settle(4, 1, mono);
		const double rms4 = rms(z0);
		check(rms4 > 0.05,
		      "an explicit play(outbus: 4) wins over ~sc3out (RMS " +
		          std::to_string(rms4) + ")");
		// outside a sc3~ (no ~sc3out) the stock default (bus 0) stays.
		evalWait(eng, R"SC3(
topEnvironment.put(\sc3out, nil);
y.free; y = { SinOsc.ar(300, 0, 0.2) }.play;
"SC3FNOK3".postln;
)SC3", "SC3FNOK3");
		settle(0, 1, mono);
		const double rms0 = rms(z0);
		check(rms0 > 0.05,
		      "without ~sc3out a bare Function.play falls back to bus 0 (RMS " +
		          std::to_string(rms0) + ")");
		eng.eval("y.free; y = nil;");
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// --- 7e. a .play deferred from a Routine/Task/Tdef keeps its instance bus ---
	// The race (10_Sc3ThreadBus.sc): eval A (instance bus 2) starts a deferral that
	// plays a Synth a bit later; eval B (instance bus 0) runs before it wakes and
	// overwrites ~sc3out. The snapshot taken at .play time must make the deferred
	// .play land on bus 2, not on the last eval's bus. Routine, Task and
	// Tdef(...).play take different paths (Stream:play, PauseStream/Task:refresh,
	// PauseStream:refresh + Prout:asStream), so all three are exercised here end
	// to end: real TempoClock, real audio on the buses.
	{
		const std::string setupA =
		    "topEnvironment.put(\\sc3out, 2); topEnvironment.put(\\sc3n, 2);";
		const std::string setupB =
		    "topEnvironment.put(\\sc3out, 0); topEnvironment.put(\\sc3n, 2);";
		auto settleOne = [&](long bus, std::vector<double> &out) {
			Sc3AudioCursor c;
			double *o[1] = {out.data()};
			eng.resetCursor(c);
			eng.pull(c, bus, 1, o, 512); // margin for the /s_new
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
			eng.resetCursor(c);
			std::fill(out.begin(), out.end(), 0.0);
			eng.pull(c, bus, 1, o, 512);
		};
		auto runDeferred = [&](const std::string &label, const std::string &code,
		                       const std::string &marker) {
			eng.evalWithSetup(setupA, code);
			// the other instance is evaluated BEFORE the deferral wakes up
			eng.evalWithSetup(setupB, "\"SC3B\".postln;");
			std::string acc;
			const auto t0 = std::chrono::steady_clock::now();
			while (std::chrono::duration_cast<std::chrono::milliseconds>(
			           std::chrono::steady_clock::now() - t0)
			           .count() < 4000) {
				acc += eng.takePost();
				if (acc.find(marker) != std::string::npos)
					break;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			check(acc.find(marker) != std::string::npos,
			      label + ": the deferred .play ran: " + acc);
			std::vector<double> b2(512, 0.0), b0(512, 0.0);
			settleOne(2, b2);
			settleOne(0, b0);
			check(rms(b2) > 0.05,
			      label + " lands on its own instance bus 2 (RMS " +
			          std::to_string(rms(b2)) + ")");
			check(rms(b0) < 0.001,
			      label + " does not land on the last eval's bus 0 (RMS " +
			          std::to_string(rms(b0)) + ")");
		};
		runDeferred("a deferred Routine.play",
		            "y.free; y = nil; ~rt = Routine({ 0.3.wait; "
		            "y = { SinOsc.ar(300, 0, 0.2) }.play; \"SC3RTDONE\".postln }).play;",
		            "SC3RTDONE");
		runDeferred("a deferred Task.play",
		            "y.free; y = nil; ~tk = Task({ 0.3.wait; "
		            "y = { SinOsc.ar(300, 0, 0.2) }.play; \"SC3TKDONE\".postln }).play;",
		            "SC3TKDONE");
		runDeferred("a deferred Tdef(...).play",
		            "y.free; y = nil; Tdef(\\mtdef, { 0.3.wait; "
		            "y = { SinOsc.ar(300, 0, 0.2) }.play; \"SC3TDDONE\".postln }).play;",
		            "SC3TDDONE");
		eng.eval("Tdef(\\mtdef).stop; Tdef(\\mtdef).clear; y.free; y = nil;");
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// --- 7f. Pbind / Pdef default \out and deferral (SCMaxCompat module) ---------
	// Stock events inherit \out: 0 from serverEvent (Event.default.parentEvents), so
	// a bare Pbind in a 2nd instance wrote into the 1st one's bus block. Event:play
	// now defaults \out from SC3ThreadBus.defaultBus, and EventStreamPlayer:*new
	// snapshots the player's two Routines so a running pattern keeps the bus of the
	// eval that started it (Pdef builds the EventStreamPlayer directly, Pbind goes
	// through Pattern:play). End to end: real TempoClock, real audio on the buses.
	{
		const std::string setupA =
		    "topEnvironment.put(\\sc3out, 2); topEnvironment.put(\\sc3n, 2);";
		const std::string setupB =
		    "topEnvironment.put(\\sc3out, 0); topEnvironment.put(\\sc3n, 2);";
		eng.eval("SynthDef(\\mpb, { arg out = 0, freq = 440, amp = 0.2, gate = 1; "
		         "var env = EnvGen.kr(Env.asr(0.01, 1, 0.05), gate, doneAction: 2); "
		         "Out.ar(out, SinOsc.ar(freq, 0, amp) * env) }).add;");
		// Wait for the SynthDesc: without it the event uses the default msgFunc,
		// which neither sends gate nor releases the notes.
		bool descOk = false;
		for (int i = 0; i < 100 && !descOk; ++i) {
			const std::string out = evalWait(
			    eng, "(SynthDescLib.global.at(\\mpb).notNil).postln; \"SC3DS\".postln;",
			    "SC3DS", 500);
			descOk = out.find("true") != std::string::npos;
			if (!descOk)
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		check(descOk, "the \\mpb SynthDesc reached SynthDescLib");
		// The clock fires the first event a bit after .play (the player's start
		// closure + server latency), so poll the bus instead of a fixed sleep.
		auto pullRms = [&](long bus) {
			std::vector<double> v(512, 0.0);
			Sc3AudioCursor c;
			double *o[1] = {v.data()};
			eng.resetCursor(c);
			eng.pull(c, bus, 1, o, 512);
			return rms(v);
		};
		auto waitSound = [&](long bus, double thr, int timeoutMs) {
			double last = 0.0;
			const auto t0 = std::chrono::steady_clock::now();
			while (std::chrono::duration_cast<std::chrono::milliseconds>(
			           std::chrono::steady_clock::now() - t0)
			           .count() < timeoutMs) {
				last = pullRms(bus);
				if (last > thr)
					return last;
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
			}
			return last;
		};
		auto waitSilence = [&](long bus, double thr, int timeoutMs) {
			double last = 1.0;
			int quiet = 0;
			const auto t0 = std::chrono::steady_clock::now();
			while (std::chrono::duration_cast<std::chrono::milliseconds>(
			           std::chrono::steady_clock::now() - t0)
			           .count() < timeoutMs) {
				last = pullRms(bus);
				if (last < thr) {
					if (++quiet >= 8)
						return last;
				} else {
					quiet = 0;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
			}
			return last;
		};
		auto playOnA = [&](const std::string &code, const std::string &marker) {
			const std::string out = evalWaitSetup(eng, setupA, code, marker);
			check(out.find(marker) != std::string::npos, "the pattern started: " + out);
			// the other instance is evaluated right after: ~sc3out becomes 0 while
			// the pattern keeps running
			eng.evalWithSetup(setupB, "\"SC3B\".postln;");
		};
		// bare Pbind: default out = instance bus 2, bus 0 silent.
		playOnA("~pb = Pbind(\\instrument, \\mpb, \\freq, 300, \\dur, 0.05, "
		        "\\legato, 2).play(quant: 0); \"SC3PBOK\".postln;",
		        "SC3PBOK");
		const double s2 = waitSound(2, 0.02, 3000);
		const double z0 = waitSilence(0, 0.001, 1500);
		check(s2 > 0.02, "a bare Pbind lands on its instance bus 2 (RMS " + std::to_string(s2) + ")");
		check(z0 < 0.001,
		      "the bare Pbind does not land on the last eval's bus 0 (RMS " +
		          std::to_string(z0) + ")");
		eng.eval("~pb.stop; ~pb = nil;");
		check(waitSilence(2, 0.001, 3000) < 0.001,
		      "stopping the bare Pbind silences bus 2");

		// Pdef (EventPatternProxy): builds the EventStreamPlayer directly.
		playOnA("Pdef(\\mpdef, Pbind(\\instrument, \\mpb, \\freq, 300, \\dur, 0.05, "
		        "\\legato, 2)).play(quant: 0); \"SC3PDOK\".postln;",
		        "SC3PDOK");
		const double q2 = waitSound(2, 0.02, 3000);
		const double q0 = waitSilence(0, 0.001, 1500);
		check(q2 > 0.02, "a Pdef(...).play lands on its instance bus 2 (RMS " + std::to_string(q2) + ")");
		check(q0 < 0.001,
		      "the Pdef does not land on the last eval's bus 0 (RMS " +
		          std::to_string(q0) + ")");
		eng.eval("Pdef(\\mpdef).stop; Pdef(\\mpdef).clear;");
		check(waitSilence(2, 0.001, 3000) < 0.001, "stopping the Pdef silences bus 2");

		// explicit \out in the Pbind wins over the instance bus.
		playOnA("~pbx = Pbind(\\instrument, \\mpb, \\freq, 300, \\dur, 0.05, "
		        "\\legato, 2, \\out, 0).play(quant: 0); \"SC3PXOK\".postln;",
		        "SC3PXOK");
		const double r0 = waitSound(0, 0.02, 3000);
		const double r2 = waitSilence(2, 0.001, 1500);
		check(r0 > 0.02,
		      "an explicit Pbind out: 0 wins over ~sc3out (bus 0 sounds: RMS " +
		          std::to_string(r0) + ")");
		check(r2 < 0.001,
		      "the explicit out: 0 keeps the instance bus 2 silent (RMS " +
		          std::to_string(r2) + ")");
		eng.eval("~pbx.stop; ~pbx = nil;");
		check(waitSilence(0, 0.001, 3000) < 0.001, "stopping the explicit-out Pbind silences bus 0");
	}

	// --- 7g. a direct Synth (no \out) inside a Routine takes the instance bus ---
	// `Synth(\def, [...])` never went through a `.play`: the SynthDef's
	// `|out = 0|` default sent it to bus 0 (the first instance) even in an
	// eval on buses 2/3. `+ Synth` in 8_SC3Routing.sc now injects
	// `\i_out`/`\out` from SC3ThreadBus.defaultBus when the args carry
	// neither. End to end: a Routine started on bus 2 makes a bare Synth
	// after eval B overwrites ~sc3out with 0; the sound must stay on 2.
	{
		const std::string setupA =
		    "topEnvironment.put(\\sc3out, 2); topEnvironment.put(\\sc3n, 2);";
		const std::string setupB =
		    "topEnvironment.put(\\sc3out, 0); topEnvironment.put(\\sc3n, 2);";
		eng.eval("SynthDef(\\mgrain, { arg out = 0, freq = 440, amp = 0.2; "
		         "Out.ar(out, SinOsc.ar(freq, 0, amp) ! 2) }).add;");
		for (int i = 0; i < 12; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		auto pullRms = [&](long bus) {
			std::vector<double> v(512, 0.0);
			Sc3AudioCursor c;
			double *o[1] = {v.data()};
			eng.resetCursor(c);
			eng.pull(c, bus, 1, o, 512);
			return rms(v);
		};
		auto waitSound = [&](long bus, double thr, int timeoutMs) {
			double last = 0.0;
			const auto t0 = std::chrono::steady_clock::now();
			while (std::chrono::duration_cast<std::chrono::milliseconds>(
			           std::chrono::steady_clock::now() - t0)
			           .count() < timeoutMs) {
				last = pullRms(bus);
				if (last > thr)
					return last;
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
			}
			return last;
		};
		auto waitSilence = [&](long bus, double thr, int timeoutMs) {
			double last = 1.0;
			int quiet = 0;
			const auto t0 = std::chrono::steady_clock::now();
			while (std::chrono::duration_cast<std::chrono::milliseconds>(
			           std::chrono::steady_clock::now() - t0)
			           .count() < timeoutMs) {
				last = pullRms(bus);
				if (last < thr) {
					if (++quiet >= 8)
						return last;
				} else {
					quiet = 0;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
			}
			return last;
		};
		eng.evalWithSetup(setupA, "~sg = Routine({ 0.3.wait; "
		                          "Synth(\\mgrain, [\\freq, 300]); \"SC3SGOK\".postln }).play;");
		eng.evalWithSetup(setupB, "\"SC3B\".postln;");
		const double s2 = waitSound(2, 0.02, 4000);
		const double z0 = waitSilence(0, 0.001, 1500);
		check(s2 > 0.02,
		      "a bare Synth inside a Routine lands on its instance bus 2 (RMS " +
		          std::to_string(s2) + ")");
		check(z0 < 0.001,
		      "the bare Synth does not land on the last eval's bus 0 (RMS " +
		          std::to_string(z0) + ")");
		eng.eval("~sg.stop; ~sg = nil; s.freeAll;");
		check(waitSilence(2, 0.001, 3000) < 0.001,
		      "freeAll silences the bare Synth on bus 2");
	}

	// --- 7b. a pushed ProxySpace does not break the routing ----------
	// `ProxySpace.push` leaves currentEnvironment as a LazyEnvir, and reading a
	// MISSING key there CREATES a NodeProxy for it (LazyEnvir:at). The bus used to
	// be read from currentEnvironment, so inside a space the bare .play got a
	// NodeProxy instead of the bus number: nodes were created and nothing sounded
	// (`ProxySpace.push(s.boot); ~out.play; ~out = { ... }` = silence, no error).
	// Second half of the same bug: the setup must write topEnvironment, otherwise
	// the `~sc3out` of the NEXT eval lands INSIDE the space (again as a NodeProxy)
	// and the space is polluted.
	{
		const std::string setup =
		    "topEnvironment.put(\\sc3out, 6); topEnvironment.put(\\sc3n, 2);";
		const std::string out = evalWaitSetup(eng, setup, R"SC3(
p = ProxySpace.push(s.boot);
~out.play;
~out = { SinOsc.ar(300) };
if(~out.monitorIndex == 6) { "SC3PSOK".postln } { ("SC3PSFAIL:" ++ ~out.monitorIndex).postln };
if(p.envir.at(\sc3out).isNil) { "SC3PSNOBUS".postln } { "SC3PSPOLLUTED".postln };
"SC3PSEND".postln;
)SC3", "SC3PSEND");
		check(out.find("SC3PSOK") != std::string::npos,
		      "inside a pushed ProxySpace the bare .play still takes ~sc3out (monitor "
		      "on bus 6): " + out);
		check(out.find("SC3PSPOLLUTED") == std::string::npos,
		      "the ProxySpace did not get a \\sc3out NodeProxy: " + out);
		// Setup of a SECOND eval, with the space still current: it must not land in it.
		const std::string out2 =
		    evalWaitSetup(eng, setup, R"SC3(
if(p.envir.at(\sc3out).isNil) { "SC3PSNOBUS2".postln } { "SC3PSPOLLUTED2".postln };
"SC3PSEND2".postln;
)SC3", "SC3PSEND2");
		check(out2.find("SC3PSNOBUS2") != std::string::npos,
		      "a second eval's setup does not write ~sc3out into the current ProxySpace: " +
		          out2);
		eng.eval("~out.clear; p.pop;");
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// --- 8. STEREO source in the same sc3~: both channels come out -------------
	// (a MONO Ndef/Synth takes 1 bus => only the first outlet; stereo takes 2 =>
	// both. If this fails, the channel mapping of the object is broken.)
	{
		eng.eval("SynthDef(\\mst2, { Out.ar(2, [SinOsc.ar(300), SinOsc.ar(900)] * 0.2) }).add;");
		for (int i = 0; i < 12; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		eng.eval("z = Synth(\\mst2);");
		Sc3AudioCursor c;
		eng.resetCursor(c);
		std::vector<double> l(64, 0.0), r(64, 0.0);
		double *o[2] = {l.data(), r.data()};
		eng.pull(c, 2, 2, o, 64); // margin for the /s_new
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		eng.resetCursor(c);
		std::fill(l.begin(), l.end(), 0.0);
		std::fill(r.begin(), r.end(), 0.0);
		const bool ok = eng.pull(c, 2, 2, o, 64);
		check(ok, "stereo pull (2 channels from bus 2)");
		check(rms(l) > 0.05 && rms(r) > 0.05,
		      std::string("BOTH channels come out (RMS L ") + std::to_string(rms(l)) +
		          " / R " + std::to_string(rms(r)) + ")");
		check(l != r, "channel 0 = bus 2 and channel 1 = bus 3 (different signals)");
		eng.eval("z.free; z = nil;");
	}

	// --- the engine is refcounted BY OWNER ---------------------------
	// Two `sc3~` objects (two owners) share one World. `open`/`release` are
	// idempotent per owner, so: a double `open` from the same object does not
	// inflate the count, releasing an owner that is not there does nothing, and the
	// World is torn down only when the LAST owner leaves. With a plain counter a
	// double open leaked one reference and the last `close` left the World running
	// (DSP cost kept, `open` answering "already open" and no boot in the console).
	{
		int ownerA = 0, ownerB = 0, stranger = 0;
		const auto before = eng.status().bootMs;
		eng.open(cfg, &ownerA); // already open+ready: no boot
		eng.open(cfg, &ownerA); // idempotent per owner (a counter would count twice)
		eng.open(cfg, &ownerB);
		check(eng.isReady() && eng.status().bootMs == before,
		      "open() by more owners reuses the running World (no new boot)");
		eng.release(); // the owner this test opened with (nullptr)
		eng.release(&ownerA);
		check(eng.isReady(), "the engine stays up while one owner is left");
		// With a plain counter this one would NOT close (3 opens, 2 releases) — the
		// reference leaked by the double `open` above was exactly the bug.
		eng.release(&ownerB);
		check(!eng.isReady() && std::string(eng.stateName()) == "idle",
		      std::string("the last release tears the World down (state=") +
		          eng.stateName() + ")");
		eng.release(&ownerB); // releasing twice must not underflow (the old counter did)
		eng.release(&stranger); // never an owner
		check(std::string(eng.stateName()) == "idle",
		      "repeated/foreign release() is a no-op (no underflow)");
	}

	eng.release();
	std::printf(gAllOk ? "== multi_test: OK ==\n" : "== multi_test: FAIL ==\n");
	return gAllOk ? 0 : 1;
}
