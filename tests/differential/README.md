# Differential check

Proves offline that a change to `src/` keeps the plugin's behaviour: the same harness is built against two source
trees and run over the same scenarios, and the two traces must match.

## What it compares

`harness.cpp` includes the plugin's sources (unity build) and gives them a fake game: an image at a fixed address
with every address of the version's table (functions as thunks into the harness, data, the patched code sites as
bytes or as small real functions), a script VM, IFunction objects for every row of the natives table, forms, script
objects, argument arrays and event sources. One run is one scenario, a game version (0 to 4, in `Versions.cpp`'s
order) and a seed. The seed picks the ini switches, what is wrong with the game (a slot or call site that is not
the game's, Papyrus Tweaks' jump, natives that are missing or another plugin's) and every later operation.

A run goes through plugin load, PostPostLoad, Install, then 60 frames of operations inside and outside the VM
update job: the callable test (`Check`) and the native call with the locks it takes, task pushes, argument tests
and pending-work tests, VM state changes (a save freeze, an overlap), the rollover update, the error formatter, a
tampered call site at a load message, a flood that fills the order ledger and the pending set, and the counts
line. It ends with every test and pend bit over every frame and 3,000 directed worlds. Each step prints its
result, the locks taken in order, the patched bytes and slots, every native's callable flag and the counters. A
fault inside the plugin is caught and printed as -1.

- **Trace lines** must be identical between the two builds.
- **Log lines** (the plugin's own, starting with the tick count) may be reworded, so they are counted by
  template into `out/<side>/logs.txt` for a review by eye.
- **Exports**: the names and `SKSEPlugin_Version`'s bytes must match, the plugin name aside (`exports.py`).

Not covered: `SKSEPlugin_Load` and `SKSEPlugin_Query` (they would write the log into the user's Documents), more
than one thread, and real game code.

## Run it

Visual Studio 2022 with the C++ x64 tools, Git and Python on the path. From any folder:

```
pwsh -NoProfile -File tests/differential/run.ps1 -Base <commit> [-New <commit>] [-Seeds 60] [-Mutations]
```

`-Base` and `-New` are commits that have `src/`, `natives.tsv` and `build.ps1`; without `-New` the working tree
is used. Everything is written to `tests/differential/out/` (git-ignored): per side the tree, the built plugin,
`harness.exe`, `runs/` and `logs.txt`. 60 seeds are 300 scenarios per side and take a few minutes.

`-Mutations` then applies each line of `mutations.txt` (`file@from@to`, a deliberate behaviour change) to a copy
of the new tree and expects the comparison to see it. A mutation whose `from` text is gone needs a new line.

`python -I tests/differential/coverage.py tests/differential/out/base/runs` prints how often each test, pend bit
and operation passed, failed or faulted.

## A pass

```
traces: 300 scenarios, 0 differ
log lines by template: ...\out\base\logs.txt, ...\out\new\logs.txt
exports: same ['SKSEPlugin_Load', 'SKSEPlugin_Query', 'SKSEPlugin_Version'] | plugin name ... | version 8 | compatible [...]
mutation seen in 100 runs: Tests.cpp  ...  ->  ...
```

and exit code 0. Exit code 1: a scenario differs (the first five are named; diff the two files under `runs/`), the
exports differ, or a mutation was not seen. A run that hangs is stopped after two minutes and its trace ends with
`HANG`; one that crashes outside a guarded call ends with `CRASH`.

## When the plugin changes

The harness calls the plugin's internals by name (the list is at the top of `harness.cpp`) and writes the ini
under every name the plugin has had. A new address in `At`, a new game call or a renamed internal needs the
matching line in `BuildWorld` or in the list. A deliberate behaviour change shows as differing traces: check that
only the intended lines differ.
