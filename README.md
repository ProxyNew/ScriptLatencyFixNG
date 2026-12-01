# Papyrus Improvements NG

An SKSE plugin that makes Skyrim's Papyrus script engine waste less time under heavy script load. It changes how the
engine schedules its own work; it does not change what any script does, and it stores nothing in saves.

## What it does

Eight switches, all on by default (ErrorRepeatCap defaults to 10), and two sizes:

- `NoStackDumps`: the engine never starts a Papyrus stack dump when it is overloaded. A dump stalls the game while it
  writes every running script's stack; measured under a heavy script load, the worst frame went from about 1.5 s to
  17 ms. The patch is written only when the game's bytes are the expected ones, and the log says which.
- `Rollover`: the engine's message slice (latent functions returning to their scripts) also gets the frame time the
  engine's other script work left unused.
- `TaskletNatives`: a few read-only functions (Game.GetPlayer, Utility.GetCurrentRealTime, Weather.GetCurrentWeather,
  ObjectReference.Is3DLoaded, GetDistance, GetPositionX/Y/Z, Quest.IsStageDone, GetCurrentStageID, IsRunning,
  IsCompleted, Utility.RandomFloat, RandomInt, GetCurrentGameTime, Actor.IsDead, IsWeaponDrawn, GetCombatTarget,
  ObjectReference.GetCurrentLocation, GetLinkedRef, GetAngleX/Y/Z) run straight away instead of waiting for a later slice.
- `TaskletRegistrations`: RegisterForSingleUpdate on effects and forms registers at once, as on aliases. It has its own
  switch: TaskletNatives=0, which in 0.4.0 left every function waiting, no longer turns this off.
- `TaskletActorReads`: ten actor and inventory reads (Actor.IsInCombat, GetActorValue, GetActorValuePercentage,
  IsInFaction, GetFactionRank, IsHostileToActor, IsSneaking, ObjectReference.GetItemCount, Form.HasKeyword,
  FormList.GetAt) run at once; ReferenceAlias.ForceRefTo, Clear and FormList.AddForms then wait a slice, so nothing
  writes that data during a read.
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
TaskletNatives=1
TaskletRegistrations=1
TaskletActorReads=1
ErrorSkipFormat=1
ErrorRepeatCap=10
OffThreadLog=1
LogQueueKB=2048
DumpStackCap=500
```

The log, `PapyrusImprovementsNG.log`, is written beside the DLL: what was installed, then one counts line a minute.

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
- OffThreadLog: lines still queued when the game crashes or quits are lost (SKSE sends no quit message).

## Build

Visual Studio 2022 with the C++ x64 tools, then:

```
pwsh -NoProfile -File build.ps1
```

The plugin lands in `build/PapyrusImprovementsNG.dll`.

## License

GPL-3.0-or-later (LICENSE.txt).
