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
- `TaskletNatives`: a few read-only functions (Game.GetPlayer, Utility.GetCurrentRealTime, Weather.GetCurrentWeather,
  ObjectReference.Is3DLoaded, GetPositionX/Y/Z, Quest.IsStageDone, GetCurrentStageID, IsRunning,
  IsCompleted, Utility.RandomFloat, RandomInt, GetCurrentGameTime, Actor.IsDead, IsWeaponDrawn, GetCombatTarget,
  ObjectReference.GetCurrentLocation, GetLinkedRef, GetAngleX/Y/Z, Quest.IsStopping) run straight away instead of
  waiting for a later slice.
- `TaskletRegistrations`: RegisterForSingleUpdate, RegisterForUpdate, RegisterForUpdateGameTime, UnregisterForUpdate and
  UnregisterForUpdateGameTime on effects and forms register or unregister at once, as on aliases. It has its own
  switch: TaskletNatives=0, which in 0.4.0 left every function waiting, no longer turns this off.
- `TaskletActorReads`: seven actor and inventory reads (Actor.IsInCombat, IsInFaction, GetFactionRank, IsSneaking, ObjectReference.GetItemCount, Form.HasKeyword,
  FormList.GetAt) run at once; ReferenceAlias.ForceRefTo, Clear and FormList.AddForms then wait a slice, so nothing
  writes that data during a read.
- `TaskletLatent`: Utility.Wait, WaitMenuMode, WaitGameTime and RegisterForSingleUpdateGameTime on forms and effects
  start their wait or registration at once instead of a slice later, as the game's own Enable does.
- `TaskletFunctors`: ObjectReference.MoveTo, SetPosition, SetAngle, RemoveItem and MoveToMyEditorLocation
  hand their change to the game at once
  instead of waiting a slice; the game applies it at the same point as before (after the frame's render).
- `TaskletWriters`: writers that change game data only under a lock, the game's queue or one aligned store
  (ObjectReference.BlockActivation, Utility.SetINIFloat, Actor.RemoveSpell, SKSE's Form.SetWeight, and
  Location.SetKeywordData under the plugin's own lock, now taken around the whole call) run at once instead of waiting a slice. RemoveSpell still only
  queues the removal, which the game applies where it did before.
- `TaskletCheapReads`: ten reads that write nothing (Location.IsChild, Weather.GetClassification, SKSE's Form.GetWeight,
  Actor.IsCommandedActor, GetSleepState, ObjectReference.GetParentCell, GetWorldSpace, GetEditorLocation,
  Package.GetTemplate, Cell.IsInterior) run at once. Most read one stored value; GetWorldSpace and GetEditorLocation
  look the cell and its location up the way GetCurrentLocation does.
- `TaskletParity`: ten reads Papyrus Tweaks' fast mode also runs at once (Cell.IsAttached,
  ObjectReference.GetBaseObject, FormList.GetSize, HasForm, Actor.IsEquipped, GetEquippedWeapon,
  HasMagicEffectWithKeyword, Game.FindClosestActor, FindClosestReferenceOfAnyTypeInList,
  FindRandomReferenceOfAnyTypeInList) run at once. It needs TaskletActorReads, whose guard keeps their writers waiting.
- `TaskletAudited`: 113 reads and 66 writes (FastMode) a full audit of the game's native functions found safe to run
  at once: each reads or writes only data no other thread changes during the script update, or only hands its work
  to the game for later, and none sends a game event that other mods listen to.
  It also runs 19 guarded rows whose guard is the order ledger (a script's read waits for its own earlier write, as
  before), and with TaskletActorReads 62 more under the plugin's own lock, which every call of such a native takes, so
  two scripts never change the same flags at once. SKSE's UI.OpenCustomMenu and CloseCustomMenu, which post to the
  same UI message queue as the moved menu natives, then wait a slice. With both switches, 27 more (and HasMagicEffectWithKeyword, from TaskletParity) run at once only when
  their arguments pass a test (the reference is a plain one, its 3D is loaded, the game would queue the work anyway, a
  bool is true, an owner has the right type), else they wait a slice; SKSE's Form.SetPlayerKnows then waits a slice.
- Guarded functions (TaskletAudited with TaskletActorReads, 0.8.0): 255 game functions, each decided by a full audit
  and a second independent review, run at once only when their own checks pass, else they wait a slice as in the
  unmodded game. A check may test the arguments (a plain reference, loaded 3D, an item without an equip slot, a bool's
  value), refuse while the game still has work queued that the function would read (a queued task for the same
  reference, a kill, a spell or perk change, a quest stop, a weather change, the player's teleport), or refuse while a
  mod listens to the game event the function would send. Writers that share data take the plugin's lock, so no two
  of them change the same data at once; some also take the game's own lock around the call. Only a script thread
  takes the plugin's lock, before the function starts and holding no game lock, so a thread holding a game lock never
  waits for it. Functions named under an earlier switch that now carry
  such a check need these two switches too. UnequipAll, UnequipItemSlot, Disable/EnablePlayerControls, AdvanceSkill,
  SetPlayerAIDriven and Utility.GameTimeToString wait a slice, as do PapyrusUtil's free-camera functions and SKSE's
  leveled-list getters and setters, so they never run beside a moved writer of the same data.
- Every function above runs at once only during the engine's script update, never in the two later passes where the
  engine also resumes scripts (beside the render and after it), and never right after the same script changed
  something the game applies later (an item, a spell, a move, a quest stop): then it waits for the next slice as in
  the unmodded game, so a script always sees its own changes.
- `FastMode`: Papyrus Improvements NG's own fast mode, the switch over every `Tasklet*` switch (each
  keeps its own setting). FastMode=0 leaves every function on the game's route; Rollover, NoStackDumps and the error
  switches stay.
- Beside Papyrus Tweaks with its native speed-up on (bSpeedUpNativeCalls), FastMode is off and the log says so.
  Papyrus Tweaks already runs the plain reads at once, and the ones it leaves waiting on purpose (Quest, Utility, Wait,
  RegisterForSingleUpdate, Set and Move) pace scripts that loop on them, which then run more often than the engine's
  script budget allows.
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


The game's code is patched with a single write, so no thread can run a half-written patch.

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
TaskletFunctors=1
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

`WritersAB` (seconds, 0 off) is for measuring: it turns the TaskletWriters marks, the update registrations above
RegisterForSingleUpdate and the TaskletFunctors marks off and on with that period and logs each flip; it starts off, or
on with `WritersABOnFirst=1`.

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
- OffThreadLog: lines still queued when the game crashes or quits are lost (SKSE sends no quit message).

## Build

Visual Studio 2022 with the C++ x64 tools, then:

```
pwsh -NoProfile -File build.ps1
```

The plugin lands in `build/PapyrusImprovementsNG.dll`.

## License

GPL-3.0-or-later (LICENSE.txt).
