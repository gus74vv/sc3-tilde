// SPDX-License-Identifier: GPL-3.0-only
// 8_SC3Routing.sc — 3.5: a bare `.play` / `.playN` honours the bus of the sc3~
// instance, for JITLib (`Ndef`) and for `{ ... }.play` alike
//
// `Ndef(...).play` is `BusPlug:play` (NodeProxy : BusPlug, see
// JITLib/ProxySpace/BusPlug.sc) and already accepts `out:`/`numChannels:`. When the
// code runs inside a `sc3~`, the external injects `~sc3out` (base bus of THAT
// instance) and `~sc3n` (channels) into the topEnvironment, so using them as
// defaults is enough here: a bare `.play` goes to the object's bus and a bare
// `.playN` to its bus range (`playN` is no longer needed, only for reordering).
// `{ ... }.play` is `Function:play` (a different path, see the end of the file),
// whose stock `outbus` default is the literal 0; it gets the same default here.
//
//   Ndef(\x, { SinOsc.ar(440) }).play;          // ⇒ monitors on ~sc3out
//   Ndef(\x, { SinOsc.ar(440) }).play(out: 3);  // explicit out wins
//   Ndef(\x, { SinOsc.ar([440, 660]) }).playN;  // ⇒ ~sc3out .. ~sc3out+1
//   Ndef(\x, { SinOsc.ar([440, 660]) }).playN([1, 0]); // swapped, as stock
//   { SinOsc.ar(440) ! 2 }.play;                // ⇒ Synth on ~sc3out
//   { SinOsc.ar(440) ! 2 }.play(outbus: 3);     // explicit outbus wins
//   Pbind(\degree, 0, \dur, 0.2).play;          // ⇒ events with out = ~sc3out
//   Pbind(\degree, 0, \out, 3).play;            // explicit \out wins
//   (note: 0).play;                             // ⇒ event out = ~sc3out
//   Synth(\grain, [\freq, 440]);               // ⇒ \out/\i_out = ~sc3out
//   Synth(\grain, [\out, 0, \freq, 440]);     // explicit \out wins
//
// The bus is read from `topEnvironment` and NOT from `currentEnvironment`: inside a
// `ProxySpace` (any `LazyEnvir`) reading a MISSING key CREATES a NodeProxy for it
// (LazyEnvir:at), so `currentEnvironment.at(\sc3out)` handed back a NodeProxy
// instead of the bus number and the `.play` produced nodes that made no sound
// (`ProxySpace.push(s.boot); ~out.play; ~out = { … }` = silence, no error at all).
// `topEnvironment` is where the external writes the pair (sc3_ctx_setup in
// sc3_tilde.cpp) and a plain lookup there has no side effects.
//
// Outside a `sc3~` (or in an internal eval) `~sc3out` is nil and the behaviour is
// identical to stock. `numChannels` is not touched: without it, the Monitor expands
// to the channels of the Ndef itself (InBus.sc:291), which is what we want.
//
// Limits (documented in the help and in the README):
//
//  * `~sc3out` lives in the topEnvironment, so it is valid for the synchronous
//    eval. A `.play`/`.playN` deferred from a Routine, a Task, `Tdef(...).play`
//    or a pattern (Pbind, Pdef, Pbindef, ...) carries the bus of the eval that
//    started it (10_Sc3ThreadBus.sc snapshots the thread and the
//    EventStreamPlayer routines; every event resolves its default `out` through
//    `defaultBus`), so it keeps its instance bus even if another `sc3~` is
//    evaluated in between. A bare function handed to `clock.sched`/`defer` is
//    NOT covered: pass `out:`/`outs:` (or `outbus:` for `{ ... }.play`), or
//    capture the bus before deferring. `send` does not run the setup at all:
//    there the pair keeps the value of the last `eval`.
//  * INSIDE a pushed ProxySpace the `~sc3out` of USER code is a JITLib variable
//    again: `LazyEnvir:at` creates a NodeProxy and `NodeProxy.asControlInput`
//    (BusPlug.sc:92) answers with its OWN `busArg`, so `Out.ar(~sc3out, sig)`
//    compiles, runs and writes to a bus nobody monitors — silence, no error (the
//    same trap as user side); `~sc3out` in there even creates the proxy
//    as a side effect. Use `~out.play`, `topEnvironment.at(\sc3out)`, or capture
//    the bus before the `push`. Fixed neither here nor by overriding
//    `LazyEnvir:at`, which was rejected: it would reserve the two keys inside
//    EVERY ProxySpace and change stock JITLib for everyone.
//  * A SynthDef that hardcodes `Out.ar(0, ...)` and takes no bus argument cannot be
//    redirected: a `Synth` with no `\out`/`\i_out` in its args gets the instance
//    bus injected (see `+ Synth` below), but a graph that ignores its arguments
//    still writes bus 0. Give it an `out` (or initial-rate `i_out`) argument, which
//    a Pbind event fills with its `\out`, or drive it from `~sc3out`.
//
// Note that a bare `~sc3out` inside a pushed ProxySpace still goes through
// LazyEnvir (it is a different environment), so there the JITLib way is the right
// one: `~out.play`.

+ NodeProxy {
	play { |out, numChannels, group, multi = false, vol, fadeTime, addAction|
		out = out ?? { SC3ThreadBus.defaultBus };
		^super.play(out, numChannels, group, multi, vol, fadeTime, addAction)
	}

	// `playN` is the sibling of `play` with an explicit destination list. Stock
	// turns a nil `outs` into 0 (InBus.sc:297) = the hardware buses, which in a 2nd
	// instance would play into the 1st instance's block. Same default here; an
	// explicit `outs` (channel reordering) is untouched.
	playN { |outs, amps, ins, vol, fadeTime, group, addAction|
		outs = outs ?? { SC3ThreadBus.defaultBus };
		^super.playN(outs, amps, ins, vol, fadeTime, group, addAction)
	}
}

// `(note: 0).play` is `Event:play` (Common/Collections/Event.sc), the path every
// Pbind/Pdef event takes too: `out: 0` is NOT the event's own value, it is
// inherited from `serverEvent` in `Event.default.parentEvents`, so in a 2nd
// instance the events wrote into the 1st one's bus block (audible, no error,
// wrong object). Same default here: when the event has no `\out` of its own it
// takes `SC3ThreadBus.defaultBus` (`keys` lists only the event's own keys, so an
// explicit `\out, 0` still wins over the default). Resolved per event, which is
// what makes a running Pbind/Pdef keep the bus it was played with. Body mirrored
// from `Event:play` (Event.sc:69) because a class extension cannot reach the
// method it replaces through `super`; keep in sync if the pinned SuperCollider
// ever changes it.
+ Event {
	play {
		var bus;
		if (parent.isNil) {
			parent = defaultParentEvent;
		};
		if (this.keys.includes(\out).not) {
			bus = SC3ThreadBus.defaultBus;
			if (bus.notNil) { this.put(\out, bus) };
		};
		this.use {
			this[\play].value;
		};
	}
}

// `{ ... }.play` is `Function:play` (Common/Control/asDefName.sc), a different path:
// it calls `GraphBuilder.wrapOut` and builds its own Synth with `outbus = 0` as the
// literal default, so in a 2nd instance it wrote into the 1st one's bus block
// (audible, no error, wrong object) while `Ndef(...).play` already honoured
// `~sc3out`. Same default here: a nil `outbus` takes `~sc3out`, and 0 when there is
// no `~sc3out` (stock behaviour outside a `sc3~`). An explicit `play(outbus: 4)`
// wins. The body mirrors the stock method (asDefName.sc:44) because a class
// extension cannot reach the method it replaces through `super`; keep it in sync
// with `vendor/supercollider` (pinned 3.14.1) if `Function:play` ever changes.
+ Function {
	play { |target, outbus, fadeTime = 0.02, addAction = \addToHead, args|
		var def, synth, server, synthMsg;
		outbus = outbus ?? { SC3ThreadBus.defaultBus } ? 0;
		target = target.asTarget;
		server = target.server;
		if (server.serverRunning.not) {
			("server '" ++ server.name ++ "' not running.").warn;
			^nil
		};
		def = this.asSynthDef(fadeTime: fadeTime,
			name: SystemSynthDefs.generateTempName);
		synth = Synth.basicNew(def.name, server);
		// if notifications are enabled on the server, use the n_end signal to
		// remove the temp synthdef
		if (server.notified) {
			OSCFunc({
				server.sendMsg(\d_free, def.name);
			}, '/n_end', server.addr, argTemplate: [synth.nodeID]).oneShot;
		};
		synthMsg = synth.newMsg(target,
			[\i_out, outbus, \out, outbus] ++ args, addAction);
		def.doSend(server, synthMsg);
		^synth
	}
}

// `Synth(...)` is the path the `.play` fixes never touched: a SynthDef's
// `|out = 0|` default is baked into the graph, and `Synth:*new` sends the
// args verbatim, so a bare `Synth(\name, [\freq, ...])` inside a Routine
// (which snapshots the bus for `.play`, but not for a direct Synth) wrote
// into bus 0 — the first instance's buses, audible, no error. Same default
// here: when the args carry neither `\out` nor `\i_out`, inject both from
// `SC3ThreadBus.defaultBus` (the Routine's carried bus, else `~sc3out`, else
// nil = stock). An explicit `\out, 0` still wins; a def with no bus argument
// ignores the extra pairs, exactly as `Function:play` already does. The
// class methods mirror stock (Node.sc, pinned 3.14.1) because a class
// extension cannot reach the method it replaces through `super`; the
// instance `*Msg` builders go through the same helper, so a bundled
// `basicNew` + `newMsg` gets the default too. `Event:play` does not use
// `Synth:*new` (it builds bundles from `SynthDesc:msgFunc`), so events keep
// their own `\out` handling above.
+ Synth {
	*sc3Args { |args|
		var bus, hasBus = false;
		bus = SC3ThreadBus.defaultBus;
		if (bus.isNil) { ^args };
		if (args.isNil) { ^[\i_out, bus, \out, bus] };
		if (args.isArray.not or: { args.size.even.not }) { ^args };
		args.do { |key, i| if (i % 2 == 0 and: { key == \out or: { key == \i_out } }) { hasBus = true } };
		if (hasBus) { ^args };
		^[\i_out, bus, \out, bus] ++ args
	}

	*new { arg defName, args, target, addAction=\addToHead;
		var synth, server, addActionID;
		target = target.asTarget;
		server = target.server;
		addActionID = addActions[addAction];
		args = this.sc3Args(args);
		synth = this.basicNew(defName, server);
		synth.group = if(addActionID < 2) { target } { target.group };
		server.sendMsg(9, //"s_new"
			defName, synth.nodeID, addActionID, target.nodeID,
			*(args.asOSCArgArray)
		);
		^synth
	}

	*newPaused { arg defName, args, target, addAction=\addToHead;
		var synth, server, addActionID;
		target = target.asTarget;
		server = target.server;
		addActionID = addActions[addAction];
		args = this.sc3Args(args);
		synth = this.basicNew(defName, server);
		synth.group = if(addActionID < 2) { target } { target.group };
		server.sendBundle(nil, [9, defName, synth.nodeID, addActionID, target.nodeID] ++
			args.asOSCArgArray, [12, synth.nodeID, 0]); // "s_new" + "/n_run"
		^synth
	}

	*replace { arg nodeToReplace, defName, args, sameID=false;
		var synth, server, newNodeID;
		args = this.sc3Args(args);
		if(sameID) { newNodeID = nodeToReplace.nodeID };
		server = nodeToReplace.server;
		synth = this.basicNew(defName, server, newNodeID);
		server.sendMsg(9, //"s_new"
			defName,
			synth.nodeID,
			4, // addReplace
			nodeToReplace.nodeID,
			*(args.asOSCArgArray)
		);
		^synth
	}

	*grain { arg defName, args, target, addAction=\addToHead;
		var server;
		target = target.asTarget;
		server = target.server;
		args = this.sc3Args(args);
		server.sendMsg(9, defName.asDefName, -1, addActions[addAction], target.nodeID,
			*(args.asOSCArgArray)); //"/s_new"
		^nil
	}

	newMsg { arg target, args, addAction = \addToHead;
		var addActionID = addActions[addAction];
		args = this.class.sc3Args(args);
		target = target.asTarget;
		group = if(addActionID < 2) { target } { target.group };
		^[9, defName, nodeID, addActionID, target.nodeID] ++ args.asOSCArgArray //"/s_new"
	}

	addToHeadMsg { arg aGroup, args;
		args = this.class.sc3Args(args);
		group = (aGroup ? server.defaultGroup);
		^[9, defName, nodeID, 0, group.nodeID] ++ args.asOSCArgArray	// "/s_new"
	}

	addToTailMsg { arg aGroup, args;
		args = this.class.sc3Args(args);
		group = (aGroup ? server.defaultGroup);
		^[9, defName, nodeID, 1, group.nodeID] ++ args.asOSCArgArray	// "/s_new"
	}

	addAfterMsg { arg aNode, args;
		args = this.class.sc3Args(args);
		group = aNode.group;
		^[9, defName, nodeID, 3, aNode.nodeID] ++ args.asOSCArgArray	// "/s_new"
	}

	addBeforeMsg { arg aNode, args;
		args = this.class.sc3Args(args);
		group = aNode.group;
		^[9, defName, nodeID, 2, aNode.nodeID] ++ args.asOSCArgArray	// "/s_new"
	}

	addReplaceMsg { arg nodeToReplace, args;
		args = this.class.sc3Args(args);
		group = nodeToReplace.group;
		^[9, defName, nodeID, 4, nodeToReplace.nodeID] ++ args.asOSCArgArray	// "/s_new"
	}
}
