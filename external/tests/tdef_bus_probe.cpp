// SPDX-License-Identifier: GPL-3.0-only
// tdef_bus_probe.cpp — probe for the "some Tdef iterations leak to [sc3~ 2 2]"
// report. Two phases against the real World:
//   1. Graph: build `a`'s body with ~size forced to 1, 2, 3, 5, 8 and post the
//      numOutputs of EnvGen and of the Splay result. If Splay ever returns
//      more than 2 channels, Out.ar writes buses i_out..i_out+size-1 and bus 2
//      gets signal even with outbus=0.
//   2. Real Tdef with the FIXED `a` (pre-evaluated Splay input): play it from
//      a ~sc3out=0 eval and poll buses 0-1 and 2-3. Buses 0-1 must hear it and
//      buses 2-3 must stay silent, for every ~size. (With the user's lazy
//      input, buses 2-3 leak whenever ~size > 1 — see phase 1.)
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "../Sc3Engine.h"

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
	cfg.port = (argc > 1) ? std::atoi(argv[1]) : 0;
	const char *cldir = std::getenv("SC3_CL_DIR");
	cfg.classLibraryDir = cldir ? cldir : "";
	const char *compat = std::getenv("SC3_COMPAT_DIR");
	cfg.compatDir = compat ? compat : "../phase1/compat/SCMaxCompat";

	Sc3Engine &eng = Sc3Engine::instance();
	if (!eng.open(cfg)) {
		Sc3EngineStatus st = eng.status();
		std::printf("[FAIL] open: %s\n", st.error.c_str());
		return 1;
	}
	if (!eng.waitReady(120000)) {
		Sc3EngineStatus st = eng.status();
		std::printf("[FAIL] boot: %s\n", st.error.c_str());
		eng.release();
		return 1;
	}
	const long n = eng.blockLength();
	std::printf("[info] blockLength=%ld servedBuses=%ld unitsAtBoot=%ld\n", n, eng.servedBuses(), eng.numUnits());

	// --- Phase 1: graph shape with ~size forced -------------------------------
	{
		const std::string out = evalWait(eng, R"SC3(
~probe = { |sz|
	var freq, env, osc;
	freq = Array.exprand(sz, 400.0, 5500.0);
	env = Env.sine(dur: freq/110, level: 110/freq);
	osc = {SinOsc.ar(freq)};
	SynthDef.new(\probe, {
		var eg, out;
		eg = EnvGen.kr(env, doneAction: Done.freeSelf);
		out = Splay.ar(osc * eg, spread: 1, level: 0.2, center: 0);
		("PROBE size=%~ envgenCount=%~ splayChannels=%~".format(sz, eg.asArray.size, out.flatten.size)).postln;
		out
	});
};
[1, 2, 3, 5, 8].do { |sz| ~probe.(sz) };
// pre-evaluated input: does Splay stay stereo?
~probe2 = { |sz|
	var freq, env, osc;
	freq = Array.exprand(sz, 400.0, 5500.0);
	env = Env.sine(dur: freq/110, level: 110/freq);
	osc = {SinOsc.ar(freq)};
	SynthDef.new(\probe2, {
		var eg, out;
		eg = EnvGen.kr(env, doneAction: Done.freeSelf);
		out = Splay.ar((osc * eg).value, spread: 1, level: 0.2, center: 0);
		("PROBE2 size=%~ splayChannels=%~".format(sz, out.flatten.size)).postln;
		out
	});
};
[1, 2, 3, 5, 8].do { |sz| ~probe2.(sz) };
// plain array input, no EnvGen
~probe3 = { |sz|
	SynthDef.new(\probe3, {
		var out;
		out = Splay.ar(Array.fill(sz, {SinOsc.ar(440)}), spread: 1, level: 0.2, center: 0);
		("PROBE3 size=%~ splayChannels=%~".format(sz, out.flatten.size)).postln;
		out
	});
};
[1, 2, 3, 5, 8].do { |sz| ~probe3.(sz) };
"PROBE-DONE".postln;
)SC3", "PROBE-DONE", 8000);
		std::printf("%s", out.c_str());
		// %~ separates with '~', not a space. PROBE (the user's lazy input)
		// must show the bug: 2*size channels. PROBE2 (.value) and PROBE3
		// (plain array) must stay stereo for every size.
		auto lineFor = [&](const std::string &tag, const std::string &sz) {
			std::string needle = tag + " size=" + sz + "~";
			size_t at = out.find(needle);
			if (at == std::string::npos)
				return std::string();
			return out.substr(at, out.find('\n', at) - at);
		};
		bool lazyBug = true, preStereo = true, arrayStereo = true;
		for (const char *sz : {"1", "2", "3", "5", "8"}) {
			std::string line = lineFor("PROBE", sz);
			if (line.empty()) {
				lazyBug = false;
				std::printf("[FAIL] no PROBE line for size %s\n", sz);
			} else if (line.find("splayChannels=" + std::to_string(2 * std::atoi(sz))) == std::string::npos) {
				lazyBug = false;
			}
			line = lineFor("PROBE2", sz);
			if (line.empty() || line.find("splayChannels=2") == std::string::npos)
				preStereo = false;
			line = lineFor("PROBE3", sz);
			if (line.empty() || line.find("splayChannels=2") == std::string::npos)
				arrayStereo = false;
		}
		check(lazyBug, "lazy Splay input leaks: 2*size channels for every ~size");
		check(preStereo, ".value input keeps Splay stereo (2 channels) for every ~size");
		check(arrayStereo, "plain array input keeps Splay stereo (2 channels) for every ~size");
	}

	// --- Diagnostic: synchronous a.play -----------------------------------------
	{
		const std::string diagOut = evalWaitSetup(eng, "~sc3out = 0; ~sc3n = 2;",
		              R"SC3(
a = {
	var freq, env, osc;
	~size = [1, 2, 3, 5, 8].choose;
	freq = Array.exprand(~size, 400.0, 5500.0);
	env = Env.sine(dur: freq/110, level: 110/freq);
	osc = {SinOsc.ar(freq)};
	Splay.ar(osc * EnvGen.kr(env, doneAction: Done.freeSelf), spread: 1, level: 0.2, center: 0);
};
~diag = { a.play }.try({ |e| ("DIAG-ERR " ++ e.class ++ " " ++ e.errorString).postln; nil });
"DIAG-PLAYED".postln;
)SC3",
		              "DIAG-PLAYED", 8000);
		std::printf("%s", diagOut.c_str());
		// Sample units + RMS on buses 0-1 for 2s: does the synth live, and
		// does bus 0-1 hear it?
		Sc3AudioCursor dc;
		eng.resetCursor(dc);
		std::vector<double> dl(n), dr(n);
		double *do01[2] = {dl.data(), dr.data()};
		double peak01 = 0.0;
		long peakUnits = 0;
		const auto dt0 = std::chrono::steady_clock::now();
		while (std::chrono::duration_cast<std::chrono::milliseconds>(
		           std::chrono::steady_clock::now() - dt0)
		           .count() < 2000) {
			eng.pull(dc, 0, 2, do01, n);
			peak01 = std::max(peak01, std::max(rms(dl), rms(dr)));
			peakUnits = std::max(peakUnits, eng.numUnits());
		}
		std::printf("[info] diag: peakUnits=%ld peakRMS buses 0-1 = %g\n", peakUnits, peak01);
		eng.evalSilent("~diag.free; ~diag = nil;");
	}

	// --- Phase 2: real Tdef, ~sc3out=0, poll buses 0-1 and 2-3 ----------------
	{
		evalWaitSetup(eng, "~sc3out = 0; ~sc3n = 2;",
		              R"SC3(
a = {
	var freq, env, osc;
	~size = [1, 2, 3, 5, 8].choose;
	freq = Array.exprand(~size, 400.0, 5500.0);
	env = Env.sine(dur: freq/110, level: 110/freq);
	osc = {SinOsc.ar(freq)};
	// FIXED: pre-evaluated input keeps Splay stereo, so Out.ar(0, ...) writes
	// only buses 0-1 even when ~size > 1.
	Splay.ar((osc * EnvGen.kr(env, doneAction: Done.freeSelf)).value, spread: 1, level: 0.2, center: 0);
};
"TDEF-DEF".postln;
)SC3",
		              "TDEF-DEF", 8000);
		evalWaitSetup(eng, "~sc3out = 0; ~sc3n = 2;",
		              R"SC3(
Tdef(\sines, {
	loop {
		a.play;
		("ITER size=%~ defaultBus=%~".format(~size, SC3ThreadBus.defaultBus)).postln;
		exprand(0.05, 0.2).wait;
	}
}).play;
"TDEF-PLAY".postln;
)SC3",
		              "TDEF-PLAY", 8000);

		Sc3AudioCursor c01, c23;
		eng.resetCursor(c01);
		eng.resetCursor(c23);
		std::vector<double> l(n), r(n), m(n), q(n);
		double *o01[2] = {l.data(), r.data()};
		double *o23[2] = {m.data(), q.data()};
		double max01 = 0.0, max23 = 0.0;
		long maxUnits = 0;
		std::string posts;
		const auto t0 = std::chrono::steady_clock::now();
		while (std::chrono::duration_cast<std::chrono::milliseconds>(
		           std::chrono::steady_clock::now() - t0)
		           .count() < 8000) {
			eng.pull(c01, 0, 2, o01, n);
			eng.pull(c23, 2, 2, o23, n);
			max01 = std::max(max01, std::max(rms(l), rms(r)));
			max23 = std::max(max23, std::max(rms(m), rms(q)));
			maxUnits = std::max(maxUnits, eng.numUnits());
			posts += eng.takePost();
		}
		std::printf("[info] max numUnits during Tdef poll: %ld\n", maxUnits);
		eng.evalSilent("Tdef(\\sines).stop;");
		std::printf("%s", posts.c_str());
		std::printf("[info] max RMS buses 0-1 = %g, buses 2-3 = %g\n", max01, max23);
		check(max01 > 0.001, "buses 0-1 heard the Tdef");
		check(max23 == 0.0, "buses 2-3 stay silent (no leak)");
	}

	eng.release();
	std::printf(gAllOk ? "ALL OK\n" : "FAILURES\n");
	return gAllOk ? 0 : 1;
}
