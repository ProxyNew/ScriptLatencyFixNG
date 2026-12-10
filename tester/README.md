# Latency tester (optional)

`ScriptLatencyFixNG_Tester.esp` (ESL) gives the player a lesser power, **Script Latency Test**. Cast it to start the
test (results to the Papyrus log, as notifications, or both); cast it again to stop. It works like Elephant's Script
Latency Tester, but times what Script Latency Fix NG changes: ten common game calls a script makes on the player in a
row (health, combat, weapon drawn, sneaking, position, location, gold count, level, cell, dead), once a frame. Every
3 seconds it reports the average wait per game call and for the whole ten-call script, with its highest and lowest.

The unmodded game makes each call wait for the next frame's script slot: about one frame per call (17.6 ms per call,
176 ms for the ten at 60 FPS). With Script Latency Fix NG the ten calls run at once and the test shows 0.0 ms. The
game's real-time clock advances once a frame, so 0.0 means the whole script finished within the frame it started in.

Build: compile `src/*.psc` with the Creation Kit's Papyrus compiler, then
`dotnet build writer -p:MutagenDir=<folder with Mutagen 0.54 DLLs>` and run
`slft_writer <Skyrim.esm> ScriptLatencyFixNG_Tester.esp`.
