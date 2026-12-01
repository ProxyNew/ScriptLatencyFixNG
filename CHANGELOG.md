# Changelog

## Unreleased

- New FastMode (on): one switch over every Tasklet* switch, Papyrus Improvements NG's own fast mode in place of
  Papyrus Tweaks' bSpeedUpNativeCalls; beside that setting it is off.
- New TaskletParity (on, with TaskletActorReads): eleven reads Papyrus Tweaks' fast mode runs at once run at once here
  too (Cell.IsAttached, GetBaseObject, FormList.GetSize, HasForm, Actor.IsEquipped, GetActorValueMax,
  GetEquippedWeapon, HasMagicEffectWithKeyword, Game.FindClosestActor and the two Find...OfAnyTypeInList).
- New ExtraRounds (1, range 0 to 3, under FastMode): while calls wait and the script update stayed within its budget,
  up to that many more rounds of the message slice, the resume share and the tasklets run in the same frame on the VM
  update job's own thread. The counts line adds `rounds extra=`.
- Beside Papyrus Tweaks' native speed-up (its jmp at 0144E98D) the six tasklet switches are off: their marks there
  were no-ops or overrode its exclusions, which made self-paced script loops outrun the VM's budget.
- TaskletNatives also covers Quest.IsStageDone, GetCurrentStageID, IsRunning, IsCompleted and Utility.RandomFloat,
  RandomInt, GetCurrentGameTime (the same bodies on 1.5.97, 1.6.640, 1.6.1170, 1.7.104; VR by name).
- TaskletNatives also covers Actor.IsDead, IsWeaponDrawn, GetCombatTarget and ObjectReference.GetCurrentLocation,
  GetLinkedRef, GetAngleX/Y/Z.
- New TaskletRegistrations (on): RegisterForSingleUpdate on effects and forms registers at once, as on aliases;
  TaskletNatives=0 no longer turns it off.
- New TaskletActorReads (on): ten actor and inventory reads run at once; ForceRefTo, Clear and AddForms then wait a
  slice, so nothing writes that data during a read.
- TaskletNatives also covers Quest.IsStopping.
- New TaskletLatent (on): Utility.Wait, WaitMenuMode, WaitGameTime and RegisterForSingleUpdateGameTime on forms and
  effects start their wait or registration at once instead of a slice later.
- New TaskletFunctors (off): ObjectReference.MoveTo, SetPosition and SetAngle queue their change at once instead of a
  slice later.
- New TaskletCheapReads (on): Location.IsChild, Weather.GetClassification, Actor.IsCommandedActor, GetSleepState,
  ObjectReference.GetParentCell, GetWorldSpace, GetEditorLocation, Package.GetTemplate and Cell.IsInterior run at once.

## 0.4.0

- Renamed from LeanScripts: the plugin is PapyrusImprovementsNG.dll, its settings PapyrusImprovementsNG.ini (section
  [PapyrusImprovementsNG]) and its log PapyrusImprovementsNG.log. Rename your old ini section and file to keep your settings.
- New ErrorSkipFormat: a script error's text and stack trace are not built when Papyrus logging is off and nothing listens.
- New ErrorRepeatCap (default 10 a second): an error site that repeats more often is counted but not logged; 0 turns it off.
- The game's code is patched with a single write, so no thread can run a half-written patch.

## 0.3.1

- First version on GitHub: NoStackDumps, Rollover and TaskletNatives (see README.md).
