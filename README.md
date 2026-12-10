# Script Latency Fix NG

An SKSE plugin that makes Skyrim's Papyrus script engine waste less time under heavy script load. It changes how the
engine schedules its own work; it does not change what any script does, and it stores nothing in saves.

## What it does

Every switch is on by default.

- `NoStackDumps`: the engine never starts a Papyrus stack dump when it is overloaded. A dump stalls the game while it
  writes every running script's stack; measured under a heavy script load, the worst frame went from about 1.5 s to
  17 ms. The patch is written only when the game's bytes are the expected ones, and the log says which. The dump is
  diagnostics only: the engine freezes every script, prints their stacks to the Papyrus log and resumes them; nothing
  else depends on it. Script authors who want the dump while debugging set `NoStackDumps=0`.
- `Rollover`: the engine's message slice (latent functions returning to their scripts) also gets the frame time the
  engine's other script work left unused.
- `FastMode`: game functions a script calls run at once on the script's own thread instead of waiting for the
  engine's next message slice. 491 functions, each decided by a full audit of the game's code and a second independent
  review (`natives.tsv` lists every function with the reason in one line). 187 of them run at once only when their
  own checks pass, else they wait a slice as in the unmodded game; 187 run under a lock (284 have one or both). A
  check may test the arguments (a plain reference, loaded 3D, an item without an equip slot, a bool's value, a wait
  above 0), refuse while the game still has work queued that the function would read (a queued task for the same
  reference, a kill, a spell or perk change, a quest stop, a weather change, the player's teleport), or refuse while a
  mod listens to the game event the function would send. Writers that share data take the plugin's lock, so no two of
  them change the same data at once; some also take the game's own lock around the call. Only a script thread takes
  the plugin's lock, before the function starts and holding no game lock, so a thread holding a game lock never waits
  for it.
- With FastMode, 29 functions always wait a slice, so they never run beside a moved function that changes the same
  data or wait on the main thread: ReferenceAlias.ForceRefTo and Clear, FormList.AddForms, Debug.ToggleAI, SKSE's UI.OpenCustomMenu,
  CloseCustomMenu and Form.SetPlayerKnows, Game.SetGameSettingString, SKSE's leveled-list getters and setters,
  PapyrusUtil's free-camera functions, and others. UnequipAll, UnequipItemSlot, EquipItem, UnequipItem, SetOutfit,
  EquipShout, UnequipShout, RemoveShout, Spell.Unload, Disable/EnablePlayerControls, AdvanceSkill, SetPlayerAIDriven
  and Utility.GameTimeToString stay on the game's route.
- Every function above runs at once only during the engine's script update, never in the two later passes where the
  engine also resumes scripts (beside the render and after it), and never right after the same script changed
  something the game applies later (an item, a spell, a move, a quest stop): then it waits for the next slice as in
  the unmodded game, so a script always sees its own changes. FastMode=0 leaves every function on the game's route;
  Rollover, NoStackDumps and ErrorSkipFormat stay.
- Beside Papyrus Tweaks with its native speed-up on (bSpeedUpNativeCalls), FastMode is off and the log says so.
  Only one of the two fast modes runs at a time. Papyrus Tweaks' default `iStackDumpTimeoutMS=15000` patches the same
  check NoStackDumps does, so NoStackDumps stays off; set it to 0 there to let NoStackDumps run.
- Whatever another mod switches off or limits is logged and, with SKSE Menu Framework, listed on the plugin's menu
  page; the on-screen box says how many such notes there are.
- `ErrorSkipFormat`: a script error's message and stack trace are not built when nothing reads them (Papyrus logging is
  off and no log listener is registered). The error is still counted and posted, with an empty text.


Every patch is written while the plugins load or the data loads, before any game thread runs the patched code.

## Requirements

- Skyrim Special Edition 1.5.97, 1.6.640, 1.6.1170 or 1.7.104, or Skyrim VR 1.4.15. On any other version it writes one
  log line and installs nothing. Each function was checked against each version's own code. On 1.7.104 and VR, SKSE's
  Form.GetWeight and SetWeight stay on the game's route; on VR also Utility.SetINIFloat, SetINIBool, SetINIInt,
  Game.FadeOutGame and QuitToMainMenu (VR adds main-thread work to them).
- SKSE for that version. No Address Library or CommonLib needed.

## In-game menu (optional)

With [SKSE Menu Framework](https://www.nexusmods.com/skyrimspecialedition/mods/120352) installed, its menu has a page
"Script Latency Fix NG / Script lag":

- what is running: FastMode on, paused, off or switched off by itself, and any conflict another mod caused (the same
  lines as the log);
- a FastMode switch for the session, to compare with the unmodded game in place (it is on again at the next start);
- "Measure and show the box on screen": a box over the game with the average script lag (how long a script waits for a
  game call, averaged over every call), the calls waiting, the worst wait in the last second, the game calls run at
  once and queued per second, and a 60 s graph. Measuring runs only while the box is on and costs nothing otherwise;
  `ShowBox=1` in the ini shows it from the start.

Without SKSE Menu Framework the plugin works the same, without the page.

## Install

Install the archive with a mod manager, or copy `ScriptLatencyFixNG.dll` and `ScriptLatencyFixNG.ini` into
`Data/SKSE/Plugins`. The ini is optional (every switch defaults to on); to turn a switch off, set it to 0:

```
[ScriptLatencyFixNG]
NoStackDumps=1
Rollover=1
FastMode=1
ErrorSkipFormat=1
ShowBox=0
```

The log, `ScriptLatencyFixNG.log`, is written to `Documents\My Games\Skyrim Special Edition\SKSE` beside SKSE's own
log (beside the DLL when that folder is missing): what was installed, then one counts line a minute.

## Renamed

The plugin was earlier released as LeanScripts. Delete an older LeanScripts DLL, and rename your old ini file and
section to `ScriptLatencyFixNG.ini` and `[ScriptLatencyFixNG]` to keep your settings.

## Known limits

- Rollover was measured against the unmodded game, not beside Papyrus Tweaks NG's fast mode.
- 1.6.1170 is tested in game under heavy and real script load, 1.5.97 and 1.6.640 with a short in-game run each;
  1.7.104 and VR are checked against their game code only, not in a running game.
- Quest stage and running checks may see another script's SetStage, Start or Stop one frame later; a script always sees its own.
- A game function another plugin has already hooked is skipped, with a log line. No known mod hooks the ones used here.
- Overlap check (with FastMode): every native the plugin marks rests on the game's script update never running beside a
  script thread. If a marked call sees it running, every mark turns off for the session and the log says so
  (overlap); while a save freezes the scripts, that call waits as before (frozen). An update that starts after the
  check is not seen. A save freeze asked and cancelled within one frame while a script thread runs could look like an
  overlap and turn the plugin's marks off for that session (no known instance). If another plugin changed the mark recorder's
  or the check's code, FastMode is off.
- FastMode: an update registration, an activation block, an ini value, a spell removal, a weight or a location's
  keyword data may take effect one frame earlier than before, so its order against another script's queued call may
  change.
- FastMode is off, and the log says which, when the VM update job slot, the native-call site, the task queue's push
  slot, the mark recorder or the callable test is not the game's.
- ErrorSkipFormat also applies to Debug.Trace and TraceStack lines, which take the same route.
- A game or SKSE function another plugin has registered its own code for is left on the game's route, with a log line;
  one re-registered after the game's data has loaded is not seen.
- Another plugin that writes at the native-call site or the callable test after this plugin turns its marks off for
  the session, with the site in the log: a hook there cannot be chained safely. The check runs when a save loads or a new game starts, so a write after that is seen at the next
  load.
- po3 Tweaks' fast RandomInt and RandomFloat mark the same two functions FastMode marks; with both, they follow
  this plugin's rules (at once only in the script update).
- Papyrus Tweaks' `DisableFastMode()` is not read: no mod is known to call it.
- FastMode runs game functions on script threads that the unmodded game runs on the main thread. A function another
  mod replaced, or rewrote at its start (Improved Camera's ForceFirstPerson/ForceThirdPerson, Skyrim Souls RE's
  IsInMenuMode), keeps the game's route, and the log names it. Debug.ToggleAI always keeps it: po3 Tweaks' default
  Toggle Global AI fix rewrites the function it calls. A hook deeper inside such a function is not seen; the ones
  known (True Directional Movement's camera hooks, TrueHUD's cart-mode message) only store single values. Engine
  Fixes, Papyrus Tweaks, po3 Tweaks, both Papyrus Extenders, MPNG, Display Tweaks, Custom Skills Framework, Actor
  Value Generator and its public add-ons were checked. If a crash log shows another plugin's DLL on a thread that is
  not the main thread, try `FastMode=0` and report both plugins.

## Build

Visual Studio 2022 with the C++ x64 tools, then:

```
pwsh -NoProfile -File build.ps1
```

The plugin lands in `build/ScriptLatencyFixNG.dll`.

## License

GPL-3.0-or-later (LICENSE.txt).
