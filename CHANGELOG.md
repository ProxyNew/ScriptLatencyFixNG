# Changelog

## 0.4.0

- Renamed from LeanScripts: the plugin is PapyrusImprovementsNG.dll, its settings PapyrusImprovementsNG.ini (section
  [PapyrusImprovementsNG]) and its log PapyrusImprovementsNG.log. Rename your old ini section and file to keep your settings.
- New ErrorSkipFormat: a script error's text and stack trace are not built when Papyrus logging is off and nothing listens.
- New ErrorRepeatCap (default 10 a second): an error site that repeats more often is counted but not logged; 0 turns it off.
- The game's code is patched with a single write, so no thread can run a half-written patch.

## 0.3.1

- First version on GitHub: NoStackDumps, Rollover and TaskletNatives (see README.md).
