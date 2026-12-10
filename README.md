# Papyrus Improvements NG

An SKSE plugin that makes Skyrim's Papyrus script engine waste less time under heavy script load. It changes how the
engine schedules its own work; it does not change what any script does, and it stores nothing in saves.

## What it does

Every switch is on by default except the measuring ones (WritersAB, WritersABOnFirst);
ErrorRepeatCap defaults to 10, DumpStackCap to 500, and one size (LogQueueKB).

- `NoStackDumps`: the engine never starts a Papyrus stack dump when it is overloaded. A dump stalls the game while it
  writes every running script's stack; measured under a heavy script load, the worst frame went from about 1.5 s to
  17 ms. The patch is written only when the game's bytes are the expected ones, and the log says which.
- `Rollover`: the engine's message slice (latent functions returning to their scripts) also gets the frame time the
  engine's other script work left unused.
- `TaskletAudited` with `TaskletActorReads` (the main table, 0.8.0): 250 game functions, each decided by a full audit
  of the game's code and a second independent review, run at once when their own checks pass, else they wait a slice
  as in the unmodded game. A check may test the arguments (a plain reference, loaded 3D, an item without an equip
  slot, a bool's value), refuse while the game still has work queued that the function would read (a queued task for
  the same reference, a kill, a spell or perk change, a quest stop, a weather change, the player's teleport), or
  refuse while a mod listens to the game event the function would send. Writers that share data take the plugin's
  lock, so no two of them change the same data at once; some also take the game's own lock around the call. Only a
  script thread takes the plugin's lock, before the function starts and holding no game lock, so a thread holding a
  game lock never waits for it. This table includes most functions the older switches below once listed (MoveTo,
  SetPosition, GetActorValue, IsInFaction, GetItemCount and others): they follow these two switches now.
- `TaskletAudited` also runs, without the main table's checks, functions that read or write only data no other thread
  changes during the script update, or only hand their work to the game for later: 92 reads and 63 writes; 8 more
  wait for the script's own earlier changes; with `TaskletActorReads`, 51 more under the plugin's lock.
- With `TaskletAudited` or `TaskletActorReads`, these always wait a slice, so they never run beside a moved function
  that changes the same data: ReferenceAlias.ForceRefTo and Clear, FormList.AddForms, SKSE's UI.OpenCustomMenu,
  CloseCustomMenu and Form.SetPlayerKnows, Game.SetGameSettingString, SKSE's leveled-list getters and setters, and
  PapyrusUtil's free-camera functions. UnequipAll, UnequipItemSlot, EquipItem, UnequipItem, SetOutfit, EquipShout,
  UnequipShout, RemoveShout, Spell.Unload, Disable/EnablePlayerControls, AdvanceSkill, SetPlayerAIDriven and
  Utility.GameTimeToString stay on the game's route.
- The older switches, each still on its own: `TaskletNatives` (Game.GetPlayer, Utility.GetCurrentRealTime,
  RandomFloat, RandomInt, ObjectReference.Is3DLoaded, GetLinkedRef, Actor.IsWeaponDrawn); `TaskletRegistrations`
  (RegisterForSingleUpdate, RegisterForUpdate, RegisterForUpdateGameTime and their Unregister calls on effects and
  forms, at once as on aliases); `TaskletLatent` (Utility.Wait, WaitMenuMode, WaitGameTime and
  RegisterForSingleUpdateGameTime on forms and effects start their wait at once, as the game's own Enable does; a wait
  of 0 or less still waits a slice, so a loop on Wait(0) keeps yielding a frame);
  `TaskletWriters` (ObjectReference.BlockActivation, Utility.SetINIFloat, Actor.RemoveSpell, SKSE's Form.SetWeight:
  each changes data under a lock, through the game's queue or with one aligned store; RemoveSpell only queues the
  removal); `TaskletCheapReads` (Location.IsChild, Weather.GetClassification, SKSE's Form.GetWeight,
  Actor.IsCommandedActor, GetSleepState, ObjectReference.GetWorldSpace, Package.GetTemplate, Cell.IsInterior);
  `TaskletParity` (ObjectReference.GetBaseObject, needs TaskletActorReads). Math functions, GlobalVariable.GetValue,
  Game.GetForm and a few alias reads run at once with FastMode alone.
- Every function above runs at once only during the engine's script update, never in the two later passes where the
  engine also resumes scripts (beside the render and after it), and never right after the same script changed
  something the game applies later (an item, a spell, a move, a quest stop): then it waits for the next slice as in
  the unmodded game, so a script always sees its own changes.
- `FastMode`: Papyrus Improvements NG's own fast mode, the switch over every `Tasklet*` switch (each
  keeps its own setting). FastMode=0 leaves every function on the game's route; Rollover, NoStackDumps and the error
  switches stay.
- Beside Papyrus Tweaks with its native speed-up on (bSpeedUpNativeCalls), FastMode is off and the log says so.
  Only one of the two fast modes runs at a time.
- `ErrorSkipFormat`: a script error's message and stack trace are not built when nothing reads them (Papyrus logging is
  off and no log listener is registered). The error is still counted and posted, with an empty text.
- `ErrorRepeatCap`: at most this many errors a second per error site (the engine's error site and the script function)
  are built and logged; the rest are counted but not logged, and once a second the site logs `Papyrus Improvements NG:
  suppressed <n> repeats of the last error at <site>`. 0 turns it off.
- `OffThreadLog`: Papyrus log lines are written by the plugin's own thread; the script thread that logs one only copies
  it into a queue of `LogQueueKB` (default 2048, 64 to 16384). A line reaches Papyrus.0.log up to about 10 ms later and
  is stamped then. When the queue is full the line is dropped, and the log later says how many were.
- `DumpStackCap` (default 500, 1 to 5000): with `NoStackDumps=0`, a stack dump writes at most this many stacks, then logs
  `Papyrus Improvements NG: stack dump wrote <n> stacks, skipped <m> (DumpStackCap=<cap>) in <t> ms`.


Every patch is written while the plugin loads or the data loads, before any game thread runs the patched code.

## Requirements

- Skyrim Special Edition 1.6.1170 (Steam). On any other version it writes one log line and installs nothing.
- SKSE for that version. No Address Library or CommonLib needed.

## Install

Copy `PapyrusImprovementsNG.dll` into `Data/SKSE/Plugins`. To turn a switch off, put a `PapyrusImprovementsNG.ini` beside it:

```
[PapyrusImprovementsNG]
NoStackDumps=1
Rollover=1
FastMode=1
TaskletNatives=1
TaskletRegistrations=1
TaskletActorReads=1
TaskletLatent=1
TaskletCheapReads=1
TaskletParity=1
TaskletAudited=1
ErrorSkipFormat=1
ErrorRepeatCap=10
OffThreadLog=1
LogQueueKB=2048
DumpStackCap=500
TaskletWriters=1
WritersAB=0
```

`WritersAB` (seconds, 0 off) is for measuring: it turns the TaskletWriters marks and the update registrations above
RegisterForSingleUpdate off and on with that period and logs each flip; it starts off, or on with `WritersABOnFirst=1`.

The log, `PapyrusImprovementsNG.log`, is written to `Documents\My Games\Skyrim Special Edition\SKSE` beside SKSE's own
log (beside the DLL when that folder is missing): what was installed, then one counts line a minute.

## Renamed from LeanScripts

0.4.0 renames the plugin: `PapyrusImprovementsNG.dll`, `PapyrusImprovementsNG.ini` (section `[PapyrusImprovementsNG]`) and
`PapyrusImprovementsNG.log`. Delete the old LeanScripts DLL, and rename your old ini file and section to keep your settings.

## Known limits

- Rollover was measured against the unmodded game, not beside Papyrus Tweaks NG's fast mode.
- Only 1.6.1170 is supported.
- Quest stage and running checks may see another script's SetStage, Start or Stop one frame later; a script always sees its own.
- A game function another plugin has already hooked is skipped, with a log line. No known mod hooks the ones used here.
- ErrorRepeatCap: the suppressed count of a site's last second is logged only when that site errors again; more than
  256 sites at once share slots and evict each other (counts restart).
- Overlap check (with FastMode): every native PIN marks rests on the game's script update never running beside a
  script thread. If a PIN-marked call sees it running, every PIN mark turns off for the session and the log says so
  (overlap); while a save freezes the scripts, that call waits as before (frozen). An update that starts after the
  check is not seen. A save freeze asked and cancelled within one frame while a script thread runs could look like an
  overlap and turn PIN's marks off for that session (no known instance). If another plugin changed the mark recorder's
  or the check's code (01446483, 0144E988/0144E990), FastMode is off.
- TaskletRegistrations and TaskletWriters: an update registration, an activation block, an ini value, a spell removal, a
  weight or a location's keyword data may take effect one frame earlier than before, so its order against another script's queued call may change.
- FastMode is off, and the log says which, when the VM update job slot (02011A90), the native-call site (0144EAF2) or
  the mark recorder or check (01446483, 0144E988/0144E990) is not the game's; the main table is off when the task-queue
  push (00659699) is not.
- ErrorSkipFormat and ErrorRepeatCap also apply to Debug.Trace and TraceStack lines, which take the same route; an
  error the cap drops reaches no log-event listener either.
- `DumpStackCap=0` leaves the game's own dump (with `NoStackDumps=0`).
- A game or SKSE function another plugin has registered its own code for is left on the game's route, with a log line;
  one re-registered after the game's data has loaded is not seen.
- Another plugin that writes at the native-call site (0144EAF2), the callable test (0144E990) or the task push
  (00659699) after this plugin turns its marks off for the session, with the site in the log: a hook there cannot be
  chained safely.
- po3 Tweaks' fast RandomInt and RandomFloat mark the same two functions TaskletNatives marks; with both, they follow
  this plugin's rules (at once only in the script update).
- Papyrus Tweaks' `DisableFastMode()` is not read: no mod is known to call it.
- OffThreadLog: lines still queued when the game crashes or quits are lost (SKSE sends no quit message).

## Build

Visual Studio 2022 with the C++ x64 tools, then:

```
pwsh -NoProfile -File build.ps1
```

The plugin lands in `build/PapyrusImprovementsNG.dll`.

## License

GPL-3.0-or-later (LICENSE.txt).
