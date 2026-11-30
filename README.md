# Papyrus Improvements NG

An SKSE plugin that makes Skyrim's Papyrus script engine waste less time under heavy script load. It changes how the
engine schedules its own work; it does not change what any script does, and it stores nothing in saves.

## What it does

Three switches, all on by default:

- `NoStackDumps`: the engine never starts a Papyrus stack dump when it is overloaded. A dump stalls the game while it
  writes every running script's stack; measured under a heavy script load, the worst frame went from about 1.5 s to
  17 ms. The patch is written only when the game's bytes are the expected ones, and the log says which.
- `Rollover`: the engine's message slice (latent functions returning to their scripts) also gets the frame time the
  engine's other script work left unused.
- `TaskletNatives`: a few read-only functions (Game.GetPlayer, Utility.GetCurrentRealTime, Weather.GetCurrentWeather,
  ObjectReference.Is3DLoaded, GetDistance, GetPositionX/Y/Z) run straight away instead of waiting for a later slice.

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
```

The log, `PapyrusImprovementsNG.log`, is written beside the DLL: what was installed, then one counts line a minute.

## Known limits

- Rollover was measured against the unmodded game, not beside Papyrus Tweaks NG's fast mode.
- Only 1.6.1170 is supported.

## Build

Visual Studio 2022 with the C++ x64 tools, then:

```
pwsh -NoProfile -File build.ps1
```

The plugin lands in `build/PapyrusImprovementsNG.dll`.

## License

GPL-3.0-or-later (LICENSE.txt).
