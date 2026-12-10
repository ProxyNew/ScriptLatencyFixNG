# Changelog

## 1.1.0 (10 Dec 2026)

- Optional in-game page with SKSE Menu Framework: what is running and any conflict another mod caused, a FastMode
  switch for the session, and a script-lag box over the game (measured only while it is shown; `ShowBox` in the ini).
- A game function another mod rewrote at its start (Improved Camera's ForceFirstPerson/ForceThirdPerson, Skyrim Souls
  RE's IsInMenuMode) keeps the game's route, and the log names the mod's DLL; before, only a replaced function was
  seen.
- Debug.ToggleAI always waits a slice: po3 Tweaks' default Toggle Global AI fix rewrites the function it calls.
- NoStackDumps' log line says to set Papyrus Tweaks NG's `iStackDumpTimeoutMS=0` when that setting took the patch site.

## 1.0.1 (10 Dec 2026)

- Skyrim VR: installs under SKSEVR again. SKSEVR reports the one VR build as 1.4.15.1, which 1.0.0 refused ("runtime
  010400F1 is not ... VR 1.4.15, nothing installed"); the runtime's fourth number is now ignored.

## 1.0.0 (10 Dec 2026)

- First public release. The archive carries ScriptLatencyFixNG.ini with every switch and a line on each.
- The source is split by job under `src/`; `natives.tsv` is the natives table's only source (the build generates the
  code table from it) and gives each function's reason in one plain sentence. No behaviour change.
- Skyrim SE 1.5.97 and Skyrim VR 1.4.15 are supported: the callable-test patch goes in at SKSE's PostPostLoad (its
  call crosses a qword there), the task-queue push is hooked at the queue's vtable slot on every version (1.5.97 and
  VR inline the push into each poster), and the mark recorder finds its call within the qwords.
- Renamed to Script Latency Fix NG: the DLL, ini (section `[ScriptLatencyFixNG]`) and log are now
  ScriptLatencyFixNG.dll, ScriptLatencyFixNG.ini and ScriptLatencyFixNG.log.
- Skyrim 1.6.640 and 1.7.104 are supported beside 1.6.1170: one address table per version, the player's
  teleport-request byte per version, and the mark recorder compares only the call it replaces.
- 0.8.0. Every native function the game's scripts call was decided: 250 run at once behind their own checks (argument
  tests, work the game still has queued, mods listening to the event they send, the plugin's lock or the game's),
  the rest as before. A second review of every decision tightened many rows. New log count `pended=`: calls that
  waited for work the game had not yet applied. Utility.GameTimeToString waits a slice again. EquipItem, UnequipItem, SetOutfit, EquipShout,
  UnequipShout, RemoveShout and Spell.Unload stay on the game's route (each can wait for work the main thread finishes
  after the script update). FastMode=0 now installs neither its job swap nor the native-call hook, and with FastMode
  off nothing runs per call. TaskletFunctors removed: its functions are in the main table. The sound-condition hook (00325D1C) is gone: only script threads take the plugin's lock.
  One table and one switch: every Tasklet* switch and WritersAB are removed; FastMode covers all 492 moved functions
  (285 behind checks). FastMode needs the task-queue push hook too. Another plugin writing over the three patches
  FastMode rests on (seen when a save loads or a new game starts) turns its marks off for the session. The minute counts line ends `refused=<n>` with the refusals by
  test (`t<test>=<n>`, nonzero only); the separate "2d refused" line and `guarded=` are gone.
  Removed DumpStackCap, OffThreadLog (with LogQueueKB) and ErrorRepeatCap: each served only players with Papyrus
  logging on or stack dumps on, and the game's own handling serves them. The counts line loses their counts.
- 0.7.0. A script now always sees its own earlier changes. Many game functions only hand their change to the game,
  which applies it after the script update; a function moved to run at once could read the old state (IsInFaction
  after the script's own AddToFaction, IsDead after Kill, HasMagicEffectWithKeyword after RemoveSpell, IsStopping
  after Stop). Now, once a script calls any function that may change game data, its moved reads and writes wait for
  the next slice until the game has applied the change, as in the unmodded game. A call the slice runs (also one a
  loaded save queued) counts from the frame it runs in. The log line `ordered=` counts the calls this sent to the slice.
- The moved functions run at once only in the engine's script update. The engine also resumes scripts in two later
  passes (beside the render, and after it), where they now wait as in the unmodded game.
- GetActorValue, GetActorValuePercentage and GetActorValueMax run at once only when the actor value's cached copy is
  current: refreshing a stale copy has no lock, so a stale one waits for the slice. DamageResist (the armor rating
  reads 0 while it is rebuilt) and InventoryWeight always wait. GetDistance runs at once only between ordinary
  references and actors: the game moves projectiles during the script update. The log line `guarded=` counts the
  calls these checks sent to the slice.
- ExtraRounds removed: its extra rounds ran calls queued after a script's own change in the same frame, before the
  game applied the change (a RemoveSpell, then HasMagicEffectWithKeyword still true; a DisableNoWait, then Is3DLoaded
  still true), an order the unmodded game never gives. With it off, the write-then-read test passes every case the
  unmodded game passes (job pvm-14c); with it on, two fail in every round (pvm-14b).
- New TaskletAudited (on): 113 reads and 66 writes run at once, from a full audit of the game's native functions
  (each checked against every thread that runs beside the script update, a loader-thread trace, and inline game
  events). A missing function is logged as "mark: <Class>.<Name> not found".
- TaskletAudited: 19 rows the audit rated movable with the order ledger as their guard, and with TaskletActorReads 62
  under PIN's lock taken around every call of the native (writers exclusive, readers shared). Location's
  keyword-data lock is now that lock, so the 00294F80 jump patch is gone. SKSE's UI.OpenCustomMenu and
  CloseCustomMenu wait a slice: they post to the UI message queue the moved menu natives post to.
- TaskletAudited with TaskletActorReads: 28 rows run at once only when their arguments pass a test (refusals logged
  per test once a minute as "2d refused"), else they queue. HasMagicEffectWithKeyword moves here from TaskletParity
  and queues while the actor's 3D is unloaded. SKSE's Form.SetPlayerKnows waits a slice.
- The VM update job is always swapped; FastMode needs it.

Defaults: FastMode on, every Tasklet* switch on (TaskletFunctors since pvm-08a and pvm-08b), Rollover on, NoStackDumps on, ErrorSkipFormat on, ErrorRepeatCap 10,
OffThreadLog on with LogQueueKB 2048, DumpStackCap 500.

- 0.6.0. SharedReads removed: a shared read could see an object's own script between two of its own calls (Health
  -10, then +10 on Self), a state Papyrus keeps from other scripts. Its overlap check moves to every PIN-marked
  tasklet call: if the script update is ever seen beside a tasklet, every PIN mark turns off for the session. FastMode
  needs the mark recorder (01446483), which lists what to turn off, and the check (0144E990).
- TaskletFunctors on by default (MoveTo, SetPosition, SetAngle, RemoveItem, MoveToMyEditorLocation): on
  and off every 45 s in one launch, the moved calls' queue wait fell to almost none with frame p95 unchanged, no new
  error, and a save written and its steps run after it (pvm-08a real load order, pvm-08b heavy load at HvLoad 30;
  RemoveItem's queue wait 324 ms a second to 0).
- New TaskletWriters (on, under FastMode): ObjectReference.BlockActivation (the extra-data list's write lock),
  Utility.SetINIFloat (one aligned store to a setting the load built) and Actor.RemoveSpell run at once. RemoveSpell
  only queues task 0x5d: its push (00650340 to 0064FF30) always returns 1, and the flag of the inline branch is cleared
  only at a reload (001B9AB0) and after the main loop (00641C60), never inside the script update.
- TaskletWriters also covers SKSE's Form.SetWeight (one aligned float store) and Location.SetKeywordData, whose
  unlocked array growth (00294F80) now runs under the plugin's lock: its tail jump at 009FF8B1 goes through a stub.
  TaskletCheapReads adds SKSE's Form.GetWeight; TaskletFunctors adds RemoveItem and MoveToMyEditorLocation, which only
  look up handles and read fields the marked reads already read before queueing their functor.
- TaskletRegistrations also covers RegisterForUpdate, RegisterForUpdateGameTime, UnregisterForUpdate and
  UnregisterForUpdateGameTime on forms and effects (the update lists under the VM's lock vm+0x714, as the game's
  marked Alias twins).
- New WritersAB (measuring, 0 off) with WritersABOnFirst: flips the TaskletWriters marks, the new registrations and
  the TaskletFunctors marks every N seconds in one launch, logging `writers=<0|1> qpc= time=`.

- New SharedReads (on; real-load proof with a save, jobs pvm-04 to pvm-06): a listed read whose object another script holds runs at once on its script thread
  instead of a frame later in the main thread's message slice; checked at the call sites 0144E621 and 0144E990, off
  with FastMode=0 (so beside Papyrus Tweaks' native speed-up), and off for the session when the main thread's script update is seen during a
  shared read; while a save freezes the scripts, a read waits as before. SharedReadsAB flips it every N seconds for in-launch A/B runs.
- New FastMode (on): one switch over every Tasklet* switch and ExtraRounds, the plugin's own fast mode in
  place of Papyrus Tweaks' bSpeedUpNativeCalls. Beside that setting (its jmp at 0144E98D) FastMode is off and the log
  says so: the marks there were no-ops or overrode its exclusions, which made self-paced script loops outrun the VM's
  budget.
- New TaskletParity (on, with TaskletActorReads): eleven reads Papyrus Tweaks' fast mode runs at once run at once here
  too (Cell.IsAttached, GetBaseObject, FormList.GetSize, HasForm, Actor.IsEquipped, GetActorValueMax,
  GetEquippedWeapon, HasMagicEffectWithKeyword, Game.FindClosestActor and the two Find...OfAnyTypeInList).
- New ExtraRounds (1, range 0 to 3, under FastMode): while calls wait and the script update stayed within its budget,
  up to that many more rounds of the message slice, the resume share and the tasklets run in the same frame on the VM
  update job's own thread. The counts line adds `rounds extra=`.
- TaskletNatives also covers Quest.IsStageDone, GetCurrentStageID, IsRunning, IsCompleted, IsStopping and
  Utility.RandomFloat, RandomInt, GetCurrentGameTime (the same bodies on 1.5.97, 1.6.640, 1.6.1170, 1.7.104; VR by
  name).
- TaskletNatives also covers Actor.IsDead, IsWeaponDrawn, GetCombatTarget and ObjectReference.GetCurrentLocation,
  GetLinkedRef, GetAngleX/Y/Z.
- New TaskletRegistrations (on): RegisterForSingleUpdate on effects and forms registers at once, as on aliases;
  TaskletNatives=0 no longer turns it off.
- New TaskletActorReads (on): nine actor and inventory reads run at once (IsHostileToActor stays on the main thread); ForceRefTo, Clear and AddForms then wait a
  slice, so nothing writes that data during a read.
- New TaskletLatent (on): Utility.Wait, WaitMenuMode, WaitGameTime and RegisterForSingleUpdateGameTime on forms and
  effects start their wait or registration at once instead of a slice later.
- New TaskletFunctors (off): ObjectReference.MoveTo, SetPosition and SetAngle queue their change at once instead of a
  slice later.
- New TaskletCheapReads (on): Location.IsChild, Weather.GetClassification, Actor.IsCommandedActor, GetSleepState,
  ObjectReference.GetParentCell, GetWorldSpace, GetEditorLocation, Package.GetTemplate and Cell.IsInterior run at once.
- New OffThreadLog (on): Papyrus log lines are written by the plugin's own thread from a queue of LogQueueKB (2048).
- New DumpStackCap (500): with NoStackDumps=0, a stack dump writes at most this many stacks and logs how many it skipped.
- ErrorRepeatCap's site lock and the log queue's lock yield the core after 64 spins.
- NoStackDumps says "already off" when Papyrus Tweaks (iStackDumpTimeoutMS=0) has already removed the dump.
- The log is written to Documents\My Games\<game>\SKSE beside SKSE's own log (beside the DLL when that folder is
  missing).

## 0.4.0

- Renamed from LeanScripts: the plugin is WhirlwindScripts.dll, its settings WhirlwindScripts.ini (section
  [WhirlwindScripts]) and its log WhirlwindScripts.log. Rename your old ini section and file to keep your settings.
- New ErrorSkipFormat: a script error's text and stack trace are not built when Papyrus logging is off and nothing listens.
- New ErrorRepeatCap (default 10 a second): an error site that repeats more often is counted but not logged; 0 turns it off.
- The game's code is patched with a single write, so no thread can run a half-written patch.

## 0.3.1

- First version on GitHub: NoStackDumps, Rollover and TaskletNatives (see README.md).
