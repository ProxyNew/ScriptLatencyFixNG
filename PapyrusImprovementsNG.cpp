// Papyrus Improvements NG 0.8.0: an SKSE plugin for Skyrim SE 1.6.1170 without CommonLib. When the data has loaded and
// the script VM exists it marks the natives of kTasklet callable from tasklets through the VM's slot 25, and with
// Rollover=1 swaps the VM vtable's slot 4 (VM::Update) so the message slice gets the time VM::Update's other shares
// leave unused. Switches: PapyrusImprovementsNG.ini beside the DLL, optional (TaskletNatives, TaskletRegistrations,
// TaskletActorReads, TaskletLatent, TaskletWriters, TaskletCheapReads, TaskletParity, TaskletAudited,
// Rollover, NoStackDumps, ErrorSkipFormat, ErrorRepeatCap, OffThreadLog, LogQueueKB, DumpStackCap, WritersAB,
// WritersABOnFirst; FastMode gates every Tasklet* switch, and needs the overlap check, the native-call hook and the
// VM update job swap). PIN's marks are honoured only in the VM update job's tasklet pass and only while the calling stack
// has no write pending (the order ledger). Log:
// PapyrusImprovementsNG.log in Documents\My Games\<game>\SKSE. Beside Papyrus Tweaks' native speed-up (its jmp at
// 0144E98D) FastMode is off.
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <intrin.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace {
HANDLE g_log = INVALID_HANDLE_VALUE;
uintptr_t g_exe = 0, g_vm = 0;
bool g_dataLoaded = false, g_installed = false;
char g_dir[MAX_PATH];                              // the DLL's folder, with the trailing backslash
double g_msPerTick = 0;                            // QueryPerformanceCounter's
volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // the rollover's extra slices and their time
int g_marks = 0;                                   // the tasklet natives marked
int g_unmarks = 0;                                 // the natives unmarked (TaskletActorReads' writers)
volatile LONG64 g_unformatted = 0, g_dropped = 0;  // script errors left unformatted (nothing reads them), dropped (cap)
volatile LONG64 g_queued = 0, g_written = 0, g_logDropped = 0, g_maxUsed = 0;  // OffThreadLog's entries, ring bytes
volatile LONG64 g_dumps = 0, g_dumpStacks = 0, g_dumpSkipped = 0;              // DumpStackCap's
volatile double g_dumpMsMax = 0;                                                 // written by the dumping thread only
volatile LONG64 g_overlap = 0, g_frozen = 0;  // the overlap check: overlaps seen (the first stops PIN's marks), and
// PIN-marked calls queued while a save froze the VM
// An argument test at the callable test (TestOk): the guarded reads' (tAvCur..tDistance) and batch 2d's; a refusal
// queues the call (counted by test).
enum Test : uint8_t { tNone, tQueue, tQueueSelf, tSelf, tArg0, tArg0OrNone, tNotPlayer, tCombat, t3D, tTrue0, tNpc0,
                      tFaction0, tAvSet, tAlpha, tOutfit, tShader, tSky, tCellOwner, tAvCur, tAvMax, tAvPct, tDistance,
                      tFalse0, tAvBase, tAvHealth, tRefCell, tQuestClean, tHasSpell, tTrapSoul, tRemoveAll, tFactionSelf, tThird, tFavor, tBribe, tRunning,
                      tLockBroken, tTeachWord, tUnlockWord, tMessage, tKill, tAshPile, tLock, tLockLevel,
                      tTrapHit, tDependent, tSelf3D, tArg03D, tEditorLoc, tModReaction, tSetReaction, tKeywordData,
                      tQuestSinks, tSoundCat, tNotProj0, tWaitPos, kTests };
volatile LONG64 g_refused[kTests] = {};
volatile LONG64 g_ordered = 0;  // PIN-marked calls the order ledger queued (their stack had a write pending)
volatile LONG64 g_pended = 0;  // calls queued for work pending on the main thread (PendOk)

// One line, prefixed with the tick count in milliseconds, in one WriteFile (no lock).
void Line(const char* fmt, ...) {
    char b[1024];
    int n = snprintf(b, sizeof b, "%llu ", GetTickCount64());
    va_list a;
    va_start(a, fmt);
    const int m = vsnprintf(b + n, sizeof b - n - 1, fmt, a);
    va_end(a);
    if (m < 0) return;
    n = n + m > static_cast<int>(sizeof b) - 2 ? static_cast<int>(sizeof b) - 2 : n + m;
    b[n++] = '\n';
    DWORD w = 0;
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, b, static_cast<DWORD>(n), &w, nullptr);
}

template <class T> T Read(uintptr_t p) { return *reinterpret_cast<volatile T*>(p); }

// A switch from PapyrusImprovementsNG.ini beside the DLL, d when it is missing.
UINT Ini(const char* k, int d) {
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%sPapyrusImprovementsNG.ini", g_dir);
    return GetPrivateProfileIntA("PapyrusImprovementsNG", k, d, ini);
}

// Once a minute: the rollover's extra slices, the extra rounds, the error levers', the log queue's and the stack
// dumps' counts.
DWORD WINAPI CountsLoop(void*) {
    for (;;) {
        Sleep(60000);
        Line("slices rollover=%lld us=%.0f; errors unformatted=%lld dropped=%lld; log "
             "queued=%lld written=%lld dropped=%lld max_kb=%u; dumps=%lld stacks=%lld skipped=%lld dump_ms_max=%.1f; "
             "overlap=%lld frozen=%lld ordered=%lld pended=%lld guarded=%lld",
             g_rollCalls, g_rollTicks * g_msPerTick * 1000,
             g_unformatted, g_dropped, g_queued, g_written, g_logDropped, static_cast<unsigned>(g_maxUsed / 1024),
             g_dumps, g_dumpStacks, g_dumpSkipped, g_dumpMsMax, g_overlap, g_frozen, g_ordered, g_pended,
             g_refused[tAvCur] + g_refused[tAvMax] + g_refused[tAvPct] + g_refused[tDistance]);
        char b[512];
        int at = 0;
        for (int t = 1; t < kTests; ++t) at += _snprintf_s(b + at, sizeof b - at, _TRUNCATE, " %lld", g_refused[t]);
        Line("2d refused (by test, TestOk order):%s", b);
    }
}

// --- installing -----------------------------------------------------------------------------------------------------
// Readers marked callable from tasklets, so a call runs inline instead of in a later frame's message slice: each
// writes nothing shared and reads state no tasklet writes; a value read one or more
// frames sooner counts as exact. A member native on an object whose lock another stack holds
// is still queued to the message slice (AttemptCall 0144E370), mark or not. GetPositionX/Y/Z read one aligned float
// each. GetDistance is a guarded read (kFinal). Actor reads: kActorReads, behind
// TaskletActorReads, which first unmarks their only inline writers (kSerial).
// Quest stage/flag reads and game time see another stack's queued write one frame later; RandomFloat/RandomInt share
// the engine's unlocked generator (a race repeats a number, never crashes).
constexpr const char* kTasklet[][2] = {
    {"Game", "GetPlayer"}, {"Utility", "GetCurrentRealTime"}, {"ObjectReference", "Is3DLoaded"},
    {"Utility", "RandomFloat"}, {"Utility", "RandomInt"}, {"Actor", "IsWeaponDrawn"},
    {"ObjectReference", "GetLinkedRef"}};
// The body of Alias.RegisterForSingleUpdate, which the game itself marks: 009C1950 inserts under vm+0x714.
// Not RegisterForAnimationEvent: 00997B30 finds and inserts in the reference's callback hash map (00999DF0, 00999010,
// 00999A30) after releasing the registry lock, so two inline calls on one reference would race one unlocked insert.
// The repeating and removing twins on forms (00A1F0B0, 00A1F110, 00A1F4A0, 00A1F4F0) and effects (009E3DA0, 009E3E00,
// 009E4260, 009E42B0) reach only 009C1950, 009C1D50, 009C1C60 or 009C2040 after the handle lookup, each under the same
// vm+0x714 over the lists vm+0x720 and vm+0x738; the game marks the four Alias twins (009FBAA0, 009FBB00, 009FBEA0,
// 009FBEF0). Rows from kRegisterAB on join WritersAB.
constexpr const char* kRegister[][2] = {
    {"ActiveMagicEffect", "RegisterForSingleUpdate"}, {"Form", "RegisterForSingleUpdate"},
    {"Form", "RegisterForUpdate"}, {"Form", "RegisterForUpdateGameTime"}, {"Form", "UnregisterForUpdate"},
    {"Form", "UnregisterForUpdateGameTime"}, {"ActiveMagicEffect", "RegisterForUpdate"},
    {"ActiveMagicEffect", "RegisterForUpdateGameTime"}, {"ActiveMagicEffect", "UnregisterForUpdate"},
    {"ActiveMagicEffect", "UnregisterForUpdateGameTime"}};
constexpr size_t kRegisterAB = 2;
// Latent waits and game-time registrations, built as the game's own marked Enable is (NativeLatentFunction1, shared Call
// 0143DC00, +0x42 set): Wait, WaitMenuMode and WaitGameTime (009C14F0, 009C1660, 009C17D0) insert the stack under the
// VM's spinlock vm+0x69C, a wait <= 0 returning at once; RegisterForSingleUpdateGameTime (009C1D50) inserts under
// vm+0x714 as the marked RegisterForSingleUpdate (009C1950) does.
// A wait of t <= 0 queues (tWaitPos): inline it would return at once and a Wait(0) loop would not yield its frame.
constexpr const char* kWaits[][2] = {{"Utility", "Wait"}, {"Utility", "WaitMenuMode"}, {"Utility", "WaitGameTime"}};
constexpr const char* kLatent[][2] = {
    {"Form", "RegisterForSingleUpdateGameTime"}, {"ActiveMagicEffect", "RegisterForSingleUpdateGameTime"}};
// Natives kept queued whatever their registration. The only inline writers of what kActorReads reads, unmarked first,
// so no tasklet writes that data; SKSE's UI.OpenCustomMenu
// and CloseCustomMenu post to the UI message queue's unlocked pool (UIMessageQueue::AddMessage 001AF260, count +0x378)
// from tasklets, as the UI rows under PIN's lock (kLockWrites) now do: queued, they post only in the message slice.
// SKSE's Form.SetPlayerKnows changes a form's flags +0x10 without a lock, as k2d's Delete, IgnoreFriendlyHits,
// SetDestroyed and PlayGamebryoAnimation do under PIN's lock.
constexpr const char* kSerial[][2] = {{"ReferenceAlias", "ForceRefTo"}, {"ReferenceAlias", "Clear"}, {"FormList", "AddForms"},
                                      {"UI", "OpenCustomMenu"}, {"UI", "CloseCustomMenu"}, {"Form", "SetPlayerKnows"},
    {"MiscUtil", "ToggleFreeCamera"},
    {"MiscUtil", "SetFreeCameraState"},
    {"Game", "SetGameSettingString"},
    {"LeveledActor", "GetNthCount"},
    {"LeveledActor", "GetNthForm"},
    {"LeveledActor", "GetNthLevel"},
    {"LeveledActor", "GetNumForms"},
    {"LeveledActor", "SetNthCount"},
    {"LeveledActor", "SetNthLevel"},
    {"LeveledItem", "GetNthCount"},
    {"LeveledItem", "GetNthForm"},
    {"LeveledItem", "GetNthLevel"},
    {"LeveledItem", "GetNumForms"},
    {"LeveledItem", "SetNthCount"},
    {"LeveledItem", "SetNthLevel"}};
// GetActorValue, GetActorValuePercentage and GetActorValueMax are guarded reads (kAvReads).
// Writers that only check the reference and hand the change on, as the game's own marked AddItem and Enable do: MoveTo,
// SetPosition and SetAngle queue their functor through QueuePostRenderCall and return latent; so do RemoveItem
// (00A2F890: two handle lookups and the item's form ID +0x14 first, never ExtraContainerChanges) and
// MoveToMyEditorLocation (00A2DEB0: CanBeMoved 002E0E30 reads base +0x40 and the player's dead flag, as the marked
// GetBaseObject and IsDead do; the editor-location walk is inside the functor). RemoveSpell queues a
// task, not a functor: kWriters. Not MoveToNode: it walks the target's 3D (vfunc +0x380, then +0x150 by name) holding
// no reference, which a tasklet could read while the 3D is released.
// Writers whose change goes through an engine lock or queue (TaskletWriters): two tasklets serialize there, and the
// main thread's readers take the same lock or run the queued task where they ran it before. A race changes order only.
constexpr const char* kWriters[][2] = {
    {"ObjectReference", "BlockActivation"}, {"Utility", "SetINIFloat"}, {"Actor", "RemoveSpell"},
    {"Form", "SetWeight"}};
// With TaskletWriters, under PIN's lock (kPX): Location.SetKeywordData (009FF8A0) tail-jumps to 00294F80, which
// grows the array at Location+0xD0 with no lock. One form can carry two Location script objects (Bind 01449150 does
// not check for one of the same type) and run locks are per object, so two tasklets could grow it at once. Its
// reader GetKeywordData runs under the lock shared (TaskletAudited and TaskletActorReads), conditions outside the tasklet pass, and the
// message slice never overlaps a tasklet (probe overlap=0, pvm-09). Not proven [l]: conditions on the loader threads
// (00DFE5F0, 0018F810) reading +0xD0 beside it, a race the queued call already had.
// Reads of one aligned field, a parent chain or a getter of the same kind (a value being changed is read whole, at
// worst a frame old), writing nothing: Location.IsChild (+0x48 chain), Weather.GetClassification (+0x66F),
// Actor.IsCommandedActor (+0x206), GetSleepState (+0xC8), ObjectReference.GetParentCell (+0x60), Package.GetTemplate,
// Cell.IsInterior (+0x40). GetWorldSpace (may call GetSaveParentCell 002ED8B0) and GetEditorLocation (vfunc +0x1E0; on a
// non-actor 002ED660 walks the parent cell, its location and the worldspace location map with a locked extra-data read)
// are not one stored value: they walk as the marked GetCurrentLocation does, so they add no new exposure.
constexpr const char* kCheapReads[][2] = {
    {"Location", "IsChild"}, {"Weather", "GetClassification"}, {"Form", "GetWeight"}, {"Actor", "IsCommandedActor"},
    {"Actor", "GetSleepState"}, {"ObjectReference", "GetWorldSpace"}, {"Package", "GetTemplate"},
    {"Cell", "IsInterior"}};
// Reads Papyrus Tweaks' fast mode runs inline, audited as kActorReads was; none writes shared data. A[c]:
// Cell.IsAttached 00A274E0 (byte +0x44), ObjectReference.GetBaseObject 00A2D060 (extra data under the list's read lock
// 00179250, then base +0x40). Behind kActorReads' guard (ForceRefTo, Clear, AddForms unmarked): FormList.GetSize
// 00A16B50 and HasForm 00A17650 > 00319AE0 (GetAt's arrays +0x38, +0x20/+0x30); Actor.IsEquipped 009E8D20 > 0022EA00
// (GetItemCount's unlocked inventory walk, no SetWorn: arg 0); GetEquippedWeapon 006B76C0 > 0070DB20 (middleHigh +0x220/+0x260); HasMagicEffectWithKeyword
// 005C2C10 (the effect list ForceRefTo's AddSpell writes); Game.FindClosestActor 007783A0 (high-actor handles resolved
// as GetCombatTarget, positions as GetDistance); FindClosest/FindRandomReferenceOfAnyTypeInList 00A0C090/00A0C340
// (the list copied as GetAt reads it, each cell's refs under its spinlock +0x120 in 001A6AB0/001A6980, RandomInt's
// generator).
constexpr const char* kParity[][2] = {
    {"ObjectReference", "GetBaseObject"}};
// Not Game.GetGameSettingString: SKSE's Game.SetGameSettingString runs on tasklets and frees the old string.
// TaskletAudited: natives the precise native audit (9 Dec) rated MOVE with no guard and found to dispatch no engine
// event inline (static reach of direct calls; for the writes the finding is rated certain): each reads or writes
// only data no thread beside the section changes unordered, by the single-word rule or under the lock its writers
// take, or only posts its work (task queue, functor, save request). Reads first; writes are kWrite for the order ledger.
// Not here: rows with a guard, writes whose no-dispatch finding is only likely (a vtable call not followed), and
// Actor.SetSubGraphFloatVariable (the graph's variable set is created on loader threads, published before filled).
constexpr const char* kAuditReads[][2] = {
    {"ActiveMagicEffect", "GetBaseObject"}, {"ActiveMagicEffect", "GetCasterActor"},
    {"ActiveMagicEffect", "GetTargetActor"}, {"Actor", "GetCrimeFaction"}, {"Actor", "GetDialogueTarget"},
    {"Actor", "GetFlyingState"}, {"Actor", "GetLevel"}, {"Actor", "GetLeveledActorBase"},
    {"Actor", "GetNoBleedoutRecovery"}, {"Actor", "GetPlayerControls"}, {"Actor", "GetRace"},
    {"Actor", "GetVoiceRecoveryTime"}, {"Actor", "HasAssociation"}, {"Actor", "HasFamilyRelationship"},
    {"Actor", "HasParentRelationship"}, {"Actor", "IsAlerted"}, {"Actor", "IsArrested"}, {"Actor", "IsChild"},
    {"Actor", "IsDetectedBy"}, {"Actor", "IsDoingFavor"}, {"Actor", "IsFlying"}, {"Actor", "IsGhost"},
    {"Actor", "IsGuard"}, {"Actor", "IsPlayerTeammate"}, {"Actor", "IsPlayersLastRiddenHorse"},
    {"Actor", "IsSprinting"}, {"Actor", "IsTrespassing"}, {"ActorBase", "GetClass"}, {"ActorBase", "GetDeadCount"},
    {"ActorBase", "GetGiftFilter"}, {"ActorBase", "GetRace"}, {"ActorBase", "GetSex"}, {"ActorBase", "IsEssential"},
    {"ActorBase", "IsInvulnerable"}, {"ActorBase", "IsProtected"}, {"ActorBase", "IsUnique"},
    {"Armor", "GetWarmthRating"}, {"Debug", "GetConfigName"}, {"Debug", "GetPlatformName"},
    {"Debug", "GetVersionNumber"}, {"Enchantment", "IsHostile"}, {"Faction", "GetReaction"},
    {"Faction", "GetStolenItemValueCrime"}, {"Faction", "GetStolenItemValueNoCrime"},
    {"Faction", "IsPlayerExpelled"}, {"Form", "GetFormID"}, {"Form", "GetGoldValue"},
    {"Game", "GetGameSettingFloat"}, {"Game", "GetGameSettingInt"}, {"Game", "GetPlayerGrabbedRef"},
    {"Game", "GetPlayersLastRiddenHorse"}, {"Game", "GetSunPositionY"}, {"Game", "GetSunPositionZ"},
    {"Game", "IsActivateControlsEnabled"}, {"Game", "IsCamSwitchControlsEnabled"},
    {"Game", "IsFastTravelControlsEnabled"}, {"Game", "IsFightingControlsEnabled"},
    {"Game", "IsJournalControlsEnabled"}, {"Game", "IsLookingControlsEnabled"}, {"Game", "IsMenuControlsEnabled"},
    {"Game", "IsMovementControlsEnabled"}, {"Game", "IsPlayerSungazing"}, {"Game", "IsSneakingControlsEnabled"},
    {"Game", "IsWordUnlocked"}, {"Ingredient", "IsHostile"}, {"Light", "GetWarmthRating"},
    {"Location", "HasCommonParent"}, {"Location", "IsCleared"}, {"MagicEffect", "GetAssociatedSkill"},
    {"ObjectReference", "CanFastTravelToMarker"}, {"ObjectReference", "GetActorOwner"},
    {"ObjectReference", "GetCurrentDestructionStage"}, {"ObjectReference", "GetFactionOwner"},
    {"ObjectReference", "GetKey"}, {"ObjectReference", "GetNthLinkedRef"}, {"ObjectReference", "GetScale"},
    {"ObjectReference", "GetVoiceType"}, {"ObjectReference", "HasRefType"},
    {"ObjectReference", "IsActivationBlocked"}, {"ObjectReference", "IsDeleted"},
    {"ObjectReference", "IsFurnitureInUse"}, {"ObjectReference", "IsIgnoringFriendlyHits"},
    {"ObjectReference", "IsInDialogueWithPlayer"}, {"ObjectReference", "IsMapMarkerVisible"},
    {"Package", "GetOwningQuest"}, {"Potion", "IsHostile"}, {"Scene", "GetOwningQuest"},
    {"Scene", "IsActionComplete"}, {"Scene", "IsPlaying"}, {"Spell", "IsHostile"}, {"TopicInfo", "GetOwningQuest"},
    {"Utility", "IsInMenuMode"}};
constexpr const char* kAuditWrites[][2] = {
    {"Actor", "AllowPCDialogue"}, {"Actor", "DispelSpell"}, {"Actor", "SetAlert"}, {"Actor", "SetVoiceRecoveryTime"},
    {"Cell", "SetFogColor"}, {"Cell", "SetFogPlanes"}, {"Cell", "SetFogPower"}, {"Debug", "QuitGame"},
    {"Debug", "SetFootIK"}, {"Debug", "SetGodMode"}, {"Game", "RequestAutosave"}, {"Game", "RequestSave"},
    {"Game", "SetAllowFlyingMountLandingRequests"}, {"Game", "SetCameraTarget"}, {"Game", "SetInChargen"},
    {"Game", "SetSittingRotation"}, {"Game", "SetSunGazeImageSpaceModifier"}, {"Game", "ShakeController"},
    {"Topic", "Add"}, {"Weather", "ForceActive"}};
// Batch 1b: writes whose code was read through every vtable and function-pointer call for the object types a script
// can pass (no inline event): QueuePostRenderCall functors, task-queue and story-event posts, the audio message queue,
// and LOS, sleep and tracked-stats registrations (handle policy and the VM's registration sets). Not
// Debug.PlayerMoveToAndWait (writes the player's move request field by field unlocked), Game.RequestModel (two
// resource vfuncs unresolved), RemoveDependentAnimatedObjectReference (can add a ragdoll to the Havok world inline).
constexpr const char* kAuditWrites1b[][2] = {
    {"ActiveMagicEffect", "RegisterForLOS"}, {"ActiveMagicEffect", "RegisterForSingleLOSGain"},
    {"ActiveMagicEffect", "RegisterForSingleLOSLost"}, {"ActiveMagicEffect", "RegisterForSleep"},
    {"ActiveMagicEffect", "RegisterForTrackedStatsEvent"}, {"ActiveMagicEffect", "UnregisterForLOS"},
    {"ActiveMagicEffect", "UnregisterForSleep"}, {"ActiveMagicEffect", "UnregisterForTrackedStatsEvent"},
    {"Actor", "MoveToPackageLocation"}, {"Actor", "RemovePerk"}, {"Actor", "Resurrect"},
    {"Actor", "SetForcedLandingMarker"}, {"Cell", "Reset"}, {"Debug", "DebugChannelNotify"},
    {"Faction", "SendPlayerToJail"}, {"Form", "PlayerKnows"}, {"Form", "RegisterForLOS"},
    {"Form", "RegisterForSingleLOSGain"}, {"Form", "RegisterForSingleLOSLost"}, {"Form", "RegisterForSleep"},
    {"Form", "RegisterForTrackedStatsEvent"}, {"Form", "UnregisterForLOS"}, {"Form", "UnregisterForSleep"},
    {"Form", "UnregisterForTrackedStatsEvent"}, {"Game", "AddHavokBallAndSocketConstraint"}, {"Game", "QueryStat"},
    {"Game", "RemoveHavokConstraints"}, {"Game", "UsingGamepad"}, {"Keyword", "SendStoryEvent"},
    {"Keyword", "SendStoryEventAndWait"}, {"ObjectReference", "AddDependentAnimatedObjectReference"},
    {"ObjectReference", "ApplyHavokImpulse"}, {"ObjectReference", "DamageObject"}, {"ObjectReference", "DropObject"},
    {"ObjectReference", "ForceAddRagdollToWorld"}, {"ObjectReference", "ForceRemoveRagdollFromWorld"},
    {"ObjectReference", "Reset"}, {"ObjectReference", "SetScale"}, {"ObjectReference", "TetherToHorse"},
    {"Sound", "SetInstanceVolume"}, {"Sound", "StopInstance"}, {"Utility", "SetINIBool"}, {"Utility", "SetINIInt"}};
// Batch 2a: rows the audit rated MOVE+GUARD whose guard is the order ledger (TaskletAudited) or PIN's lock (also
// TaskletActorReads, whose kSerial keeps ReferenceAlias.ForceRefTo and Clear queued). Ledger rows: the guard is "queue while
// a task this stack posted is pending" (RemoveSpell, DispelSpell, Delete, ForceActive's weather task), which the
// ledger already gives each stack; another script's pending task is the order vanilla also gives two scripts.
constexpr const char* kLedgerReads[][2] = {
    {"Actor", "GetSitState"}, {"Actor", "IsBleedingOut"}, {"Actor", "IsEssential"}, {"Actor", "IsInKillMove"},
    {"Actor", "IsUnconscious"}, {"ObjectReference", "IsDisabled"}, {"ObjectReference", "IsFurnitureMarkerInUse"}};
constexpr const char* kLedgerWrites[][2] = {
    {"VisualEffect", "Stop"}};
// Lock rows: every other accessor of their data is one of these natives (or runs outside the section), so PIN's lock
// around each call (NativeCall, on every path) serialises them: writers exclusive (kPX), readers shared (kPS). The
// deferred-kill pair and the +0x204 bribe/intimidate group, the actor base's +0x38 flags, the player-teammate,
// ghost, expression, stealth-meter, attack-on-sight and bleedout-dialogue flags, the location's cleared flag and
// keyword data, the debug toggles, and the actor-cause list. Batch 2b: the player's perk points and fast-travel bit, the
// char-gen precache arrays, the image-space modifier list (TES+0x108), ingredients' known-effect bits, the scripted
// music arrays, a quest's +0xDC flags and instance text, a spell's queued file, the sky's override release, actor
// state +0xCC; readers: the crime gold map. Not FormList's and the leveled lists' writers: SKSE's FormList.ToArray
// and leveled-list getters run on tasklets and walk the arrays those grow and free. Batch 2c: the natives that post to
// the UI message queue, whose slot pool AddMessage (001AF260) fills without a lock; the main thread posts none during
// the section, and every other game poster stays queued (Debug.Notification, Message.Show, the quest objective rows).
constexpr const char* kLockWrites[][2] = {
    {"Actor", "AllowBleedoutDialogue"}, {"Actor", "EndDeferredKill"}, {"Actor", "SetAttackActorOnSight"},
    {"Actor", "SetBribed"}, {"Actor", "SetExpressionOverride"}, {"Actor", "SetIntimidated"},
    {"Actor", "SetNotShowOnStealthMeter"}, {"Actor", "SetPlayerTeammate"}, {"Actor", "StartDeferredKill"},
    {"ActorBase", "SetEssential"}, {"ActorBase", "SetInvulnerable"}, {"ActorBase", "SetProtected"},
    {"Debug", "ToggleCollisions"}, {"Debug", "ToggleMenus"}, {"Location", "SetCleared"},
    {"ObjectReference", "SetActorCause"}, {"Actor", "SetHeadTracking"}, {"Game", "AddPerkPoints"},
    {"Game", "EnableFastTravel"}, {"Game", "PrecacheCharGen"}, {"Game", "PrecacheCharGenClear"},
    {"ImageSpaceModifier", "Apply"}, {"ImageSpaceModifier", "ApplyCrossFade"}, {"ImageSpaceModifier", "PopTo"},
    {"ImageSpaceModifier", "Remove"}, {"ImageSpaceModifier", "RemoveCrossFade"}, {"Ingredient", "LearnAllEffects"},
    {"Ingredient", "LearnEffect"}, {"Ingredient", "LearnNextEffect"}, {"MusicType", "Add"}, {"MusicType", "Remove"},
    {"Quest", "SetActive"}, {"Spell", "Preload"}, {"Actor", "OpenInventory"}, {"Actor", "ShowBarterMenu"},
    {"Actor", "ShowGiftMenu"}, {"Debug", "MessageBox"}, {"Game", "FadeOutGame"}, {"Game", "HideTitleSequenceMenu"},
    {"Game", "QuitToMainMenu"}, {"Game", "SetHudCartMode"}, {"Game", "ShowLimitedRaceMenu"},
    {"Game", "ShowRaceMenu"}, {"Game", "ShowTrainingMenu"}, {"Game", "StartTitleSequence"},
    {"Message", "ResetHelpMessage"}, {"Message", "ShowAsHelpMessage"}, {"ObjectReference", "AddToMap"},
    {"ObjectReference", "EnableFastTravel"}};
constexpr const char* kLockReads[][2] = {
    {"Actor", "IsIntimidated"}, {"Location", "GetKeywordData"}};
// Natives the game itself marks callable that change no game state, so calling one leaves no write pending for the
// order ledger (below). The game's other marks (AddItem, Enable, Disable, Spell.Cast, GlobalVariable.SetValue, alias
// and registration writers) count as writes, as does every native not listed here or in PIN's read tables.
// Guarded reads (TestOk's tAvCur..tDistance): inline only when the call's arguments show none of the exposure below; else queued.
// Actor values: a cached value's getter refreshes a stale cache entry (float, then a dirty byte cleared) unlocked
// (006B2230 > 007261D0 for AVs with info flag bit 18; 006B23A0 > 00726260, bit 19), and 007261A0 reads the float
// before the byte, so a reader beside a refresh can take the stale float as current. Their invalidators 007260E0 and
// 00726140 run with the modifier writers (006B37D0, 006B2DE0, 006B31C0); a cell loader's Enable (0029BA80 > 006637F0 >
// 002EC2B0 > 006B31C0) can run them during the section, as beside the game's own queued getter (the message slice runs
// in the same window, 009BFB00 l.292; AVRACE.md). PIN's own writers on other tasklets are held off by its lock (the
// reads take it shared, the writers exclusive), so a stale entry queues and PIN adds no race the game lacks. DamageResist (0x27, CalcArmorRating 00726940 stores 0 before the sum) and
// InventoryWeight (0x1F, an unlocked inventory walk storing a float) always queue, as does an unknown name.
// GetDistance (00A2D0A0 > 002EDB90) combines both references' six position floats; during the section the main thread
// moves pending projectiles (007EE3E0 > SetPosition 002EA960), so it runs inline only between plain references and
// actors (form types 0x3D, 0x3E). Their posted moves are the order ledger's (the calling stack's) or another script's,
// an order vanilla also gives two scripts.
constexpr const char* kPure[][2] = {
    {"Math", "abs"}, {"Math", "acos"}, {"Math", "asin"}, {"Math", "atan"}, {"Math", "Ceiling"}, {"Math", "cos"},
    {"Math", "DegreesToRadians"}, {"Math", "Floor"}, {"Math", "pow"}, {"Math", "RadiansToDegrees"}, {"Math", "sin"},
    {"Math", "sqrt"}, {"Math", "tan"}, {"GlobalVariable", "GetValue"}, {"Game", "GetForm"},
    {"Game", "GetFormFromFile"}, {"Alias", "GetOwningQuest"}, {"LocationAlias", "GetLocation"},
    {"ReferenceAlias", "GetReference"}, {"Debug", "Trace"}, {"Debug", "TraceStack"}};

// A BSSpinLock (the VM's typeInfoLock vm+0xC0, its freeze lock vm+0x9384), recursive per thread: Lock 001AF7D0; the
// unlock is inline in its users (01446280): owner thread id at +0, count at +4.
void Lock(uintptr_t at) { reinterpret_cast<void (*)(uintptr_t, const char*)>(g_exe + 0x1AF7D0)(at, nullptr); }
void Unlock(uintptr_t at) {
    auto* l = reinterpret_cast<volatile LONG*>(at);
    if (l[0] != static_cast<LONG>(GetCurrentThreadId())) return;
    if (l[1] != 1) return void(InterlockedDecrement(&l[1]));
    l[0] = 0;
    MemoryBarrier();
    InterlockedCompareExchange(&l[1], 0, 1);
}

// Takes a spin flag: pause-spins, then yields the core, so a holder preempted on it gets to run and let go.
void Acquire(volatile LONG* flag) {
    for (int n = 0; InterlockedExchange(flag, 1); ++n)
        if (n < 64) YieldProcessor();
        else if (!SwitchToThread()) Sleep(0);
}

// Swaps pointer slot s (of a VM vtable, the job table) for fn; prev gets what it held. False: it changed while swapping.
bool Swap(uintptr_t* vt, int s, void* fn, uintptr_t& prev) {
    prev = vt[s];
    DWORD old;
    VirtualProtect(&vt[s], 8, PAGE_READWRITE, &old);
    const bool ok = InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&vt[s]), fn,
                                                      reinterpret_cast<void*>(prev)) == reinterpret_cast<void*>(prev);
    VirtualProtect(&vt[s], 8, old, &old);
    return ok;
}

// --- the message-slice rollover (Rollover) ---------------------------------------------------------
// VM::Update (slot 4, 01444210) splits its budget in ms into fixed shares (45% the message queue 0144F620, 40% resume,
// 5% each resets, arrays, cleanup); time a share leaves unused is lost. After it, when messages wait (vm+0x8278) and
// at least the caller's floor (0.1 ms, 01AD282C) of the budget is left, the slice runs once more with the rest, under
// the freeze lock vm+0x9384 and only while the VM runs (state vm+0x939C 0), as VM::Update runs it. Same FIFO, lock and
// handlers in the same frame: each order is one vanilla gives with a larger share, within vanilla's budget.
using Update = uint64_t (*)(uintptr_t, float);
using Slice = void (*)(uintptr_t, float, uint32_t*, uint32_t*);
Update g_update = nullptr;

uint64_t RolloverUpdate(uintptr_t vm, float ms) {
    LARGE_INTEGER t0, t1, t2;
    QueryPerformanceCounter(&t0);
    const uint64_t r = g_update(vm, ms);
    QueryPerformanceCounter(&t1);
    const float left = ms - static_cast<float>((t1.QuadPart - t0.QuadPart) * g_msPerTick);
    if (Read<int32_t>(vm + 0x8278) <= 0 || left < Read<float>(g_exe + 0x1AD282C)) return r;
    Lock(vm + 0x9384);
    if (Read<int32_t>(vm + 0x939C) == 0) {
        uint32_t waiting = 0, queued = 0;  // the slice's stats out-params, unused
        reinterpret_cast<Slice>(g_exe + 0x144F620)(vm, left, &waiting, &queued);
        QueryPerformanceCounter(&t2);
        InterlockedIncrement64(&g_rollCalls);
        InterlockedAdd64(&g_rollTicks, t2.QuadPart - t1.QuadPart);
    }
    Unlock(vm + 0x9384);
    return r;
}

// --- the VM update job ----------------------------------------------------------------------------------------------
// Job_VM_update 006D2CD0 runs once a frame from the job table slot 02011A90, which WinMain 0063E970 copies into its job
// list (00640120 > 005FADD0 > 005FC5C0) after SKSE loads plugins: ProcessRegisteredUpdates 009BFB00 (VM::Update),
// then the tasklet jobs of job list 0 (03177150): the VM's slot 18 (+0x90) queues them, JobList Finish 00CF6810 waits.
// (ExtraRounds, more rounds of the slice and tasklets after that, is gone: its slice ran a call queued after a write in
// the write's own frame, before Job_Post_process applied the write, a script-visible order vanilla never gives.)
using Job = void (*)(void*, void*, void*, void*);
Job g_job = nullptr;

// The section: list 3's VM update job, the only tasklet pass in which PIN honours its marks. Vanilla also resumes
// stacks as tasklets in list 4 (VM render-safe 006D2DA0, beside IO finish and the render) and list 6 (Job_Post_process
// 006D34B0); there a PIN-marked call queues as in vanilla. The serving thread runs list 3, 4 and 6 in that order, and
// JobList Finish waits for the section's tasklets, so the flag is never seen set by a list-4 or list-6 tasklet. Each
// frame's job also starts a new epoch for the order ledger: Job_Post_process applied the previous frame's tasks.
volatile LONG g_epoch = 1;
volatile bool g_inSection = false;
void Stop(const char* why);
// The patches PIN's marks rely on (the native-call site, the callable test, the task-queue push), as written. Another
// plugin that writes there after PIN (no known instance) would bypass the locks, the checks or the pending set while
// the marks stay: when a save loads or a new game starts (plugins hook at load), the bytes are compared, and a change
// turns PIN's marks off for the session.
struct Ours { uintptr_t at; size_t n; uint8_t b[16]; };
Ours g_ours[3];
volatile LONG g_oursN = 0;  // published after the entry is whole: RoundsJob may already run
void Own(uintptr_t at, size_t n) {
    const LONG i = g_oursN;
    if (i >= 3) return;
    g_ours[i].at = at, g_ours[i].n = n, memcpy(g_ours[i].b, reinterpret_cast<void*>(at), n);
    InterlockedExchange(&g_oursN, i + 1);
}
void CheckOurs() {
    for (LONG i = 0; i < g_oursN; ++i)
        if (memcmp(reinterpret_cast<void*>(g_ours[i].at), g_ours[i].b, g_ours[i].n)) {
            char why[96];
            _snprintf_s(why, sizeof why, _TRUNCATE, "%08llX was changed by another plugin",
                        static_cast<unsigned long long>(g_ours[i].at - g_exe));
            Stop(why);
            InterlockedExchange(&g_oursN, 0);
        }
}
void RoundsJob(void* a, void* b, void* c, void* d) {
    InterlockedIncrement(&g_epoch);
    g_inSection = true;
    g_job(a, b, c, d);
    g_inSection = false;
}

// --- the stack-dump disable (NoStackDumps) ------------------------------------------------------------
// BSTEventSink_BSScript::StatsEvent_::Handle: 009C90E1..009C9101 (33 bytes) is the overstress check that sets the dump flag r14b
// (xor 009C90C7, mov r14b,1 at 009C90F9). NOPs there leave r14b 0, so no stack dump starts; both entries (the jne at
// 009C90D7, the jmp at 009C90DF) land on 009C90E1 or 009C9102, and the other paths are not touched. The same bytes
// Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; written only when they are still the game's.
void NoStackDumps() {
    static const uint8_t kOrig[33] = {0x05, 0x88, 0x13, 0, 0, 0x3B, 0xC5, 0x73, 0x18, 0x8B, 0x86, 0xA4, 0x87, 0, 0, 0x05, 0x60,
                                      0xEA, 0, 0, 0x3B, 0xC5, 0x73, 0x09, 0x41, 0xB6, 0x01, 0x89, 0xAE, 0xA4, 0x87, 0, 0};
    auto* at = reinterpret_cast<uint8_t*>(g_exe + 0x9C90E1);
    size_t nops = 0;
    while (nops < sizeof kOrig && at[nops] == 0x90) ++nops;
    if (nops == sizeof kOrig) return void(Line("NoStackDumps: already off (Papyrus Tweaks iStackDumpTimeoutMS=0)"));
    if (memcmp(at, kOrig, sizeof kOrig) != 0) return void(Line("NoStackDumps: bytes at 009C90E1 are not the game's (patched by another mod?), left"));
    DWORD old;
    if (!VirtualProtect(at, sizeof kOrig, PAGE_EXECUTE_READWRITE, &old)) return void(Line("NoStackDumps: VirtualProtect failed"));
    memset(at, 0x90, sizeof kOrig);
    VirtualProtect(at, sizeof kOrig, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof kOrig);
    Line("NoStackDumps: 33 bytes at 009C90E1 set to NOP");
}

// --- script errors (ErrorSkipFormat, ErrorRepeatCap) -------------------------------------------------------------------
// Every VM error is built by the formatter 0142EB00 (stack, message, severity, out, size: "%s: %s\nstack:" and a line
// per frame into out) and then posted by 0142DD80 (logger, out, severity). Each of the formatter's 65 calls in its 40
// callers passes out straight to that post and to nothing else (read from the decompile). The post counts the
// error per thread (hash table logger+0x70 under the lock logger+0x60, read only by CompiledScriptLoader::GetClass
// 014382B0 through 0142E1E0 and 0142E2C0), writes the text to the Papyrus log when bEnableLogging (byte 02019438) is set
// (logger vfunc +8, 009A43D0), then sends a LogEvent to the sinks of the source at logger+8 (sinks' count at
// logger+0x18, pending adds' at logger+0x30). The logger is the VM's (vm+0x80). Neither lever touches the script.
using FormatFn = uintptr_t (*)(uintptr_t, const char*, uint32_t, char*, uint32_t);
using PostFn = uintptr_t (*)(uintptr_t, const char*, uint32_t);
FormatFn g_format = nullptr;
PostFn g_post = nullptr;
bool g_skipFormat = false;         // ErrorSkipFormat
uint32_t g_cap = 0;                // ErrorRepeatCap: errors formatted and posted per site and second, 0 off
thread_local bool t_drop = false;  // the formatter dropped this thread's error: its post only counts it

// ErrorRepeatCap's sites, direct-mapped by key (a new key evicts the slot's site), each under its own spin flag.
struct Site { volatile LONG lock; uint32_t second, posted, dropped; uintptr_t key; };
Site g_sites[256];

// The post's per-thread count without the post: 0142DD80's lookup, then its insert-or-assign 0142F2C0.
void CountOnly(uintptr_t logger, uint32_t sev) {
    if (sev - 1 > 2) return;
    uintptr_t held;
    reinterpret_cast<void (*)(uintptr_t*, uintptr_t)>(g_exe + 0x1949B0)(&held, logger + 0x60);  // Mutex::Lock1
    uint32_t tid = GetCurrentThreadId(), h = 0;
    reinterpret_cast<void (*)(uint32_t*, uint32_t)>(g_exe + 0xCC83E0)(&h, tid);  // the table's hash
    struct alignas(8) { uint32_t fatal, error, warning; } c = {};             // an entry's +4, +8, +0xC
    if (const uintptr_t base = Read<uintptr_t>(logger + 0x90)) {
        uintptr_t e = base + ((Read<uint32_t>(logger + 0x74) - 1) & h) * 0x18;
        if (Read<uintptr_t>(e + 0x10))
            for (;;) {
                if (Read<uint32_t>(e) == tid) { memcpy(&c, reinterpret_cast<void*>(e + 4), 12); break; }
                e = Read<uintptr_t>(e + 0x10);
                if (e == Read<uintptr_t>(logger + 0x80)) break;
            }
    }
    ++(sev == 1 ? c.warning : sev == 2 ? c.error : c.fatal);
    reinterpret_cast<void (*)(uintptr_t, uint32_t*, void*)>(g_exe + 0x142F2C0)(logger + 0x70, &tid, &c);
    Unlock(logger + 0x60);
}

// True: the error at this site is formatted and posted (up to g_cap a second); the first one of a later second first
// posts how many the site dropped before.
bool Admit(uintptr_t key, uintptr_t site, uintptr_t logger) {
    Site& s = g_sites[(key * 0x9E3779B97F4A7C15ull) >> 56];
    const uint32_t now = static_cast<uint32_t>(GetTickCount64() / 1000);
    Acquire(&s.lock);
    if (s.key != key) s.key = key, s.second = now, s.posted = s.dropped = 0;
    uint32_t dropped = 0;
    if (s.second != now) dropped = s.dropped, s.second = now, s.posted = s.dropped = 0;
    const bool ok = s.posted < g_cap;
    ++(ok ? s.posted : s.dropped);
    InterlockedExchange(&s.lock, 0);
    if (dropped) {
        char b[128];
        snprintf(b, sizeof b, "Papyrus Improvements NG: suppressed %u repeats of the last error at exe+%llX", dropped,
                 static_cast<unsigned long long>(site - g_exe));
        g_post(logger, b, 1);  // a warning: the error count GetClass reads stays as it was
    }
    return ok;
}

// The formatter's detour. ErrorSkipFormat: an empty text when the log is off and no sink is registered (both read every
// call). ErrorRepeatCap: per site (the call's return address and the erroring frame's function) at most g_cap a second.
uintptr_t Format(uintptr_t stack, const char* msg, uint32_t sev, char* out, uint32_t size) {
    if (!out || !size) return g_format(stack, msg, sev, out, size);
    const uintptr_t logger = Read<uintptr_t>(g_vm + 0x80);
    if (g_skipFormat && !Read<uint8_t>(g_exe + 0x2019438) && !Read<uint32_t>(logger + 0x18) &&
        !Read<uint32_t>(logger + 0x30)) {
        out[0] = 0;
        InterlockedIncrement64(&g_unformatted);
        return 0;
    }
    if (g_cap) {
        const uintptr_t site = reinterpret_cast<uintptr_t>(_ReturnAddress());
        const uintptr_t top = stack ? Read<uintptr_t>(stack + 0x60) : 0;  // the stack's top frame, its function at +0x10
        if (!Admit(site ^ (top ? Read<uintptr_t>(top + 0x10) : 0), site, logger)) {
            out[0] = 0;
            t_drop = true;
            InterlockedIncrement64(&g_dropped);
            return 0;
        }
    }
    return g_format(stack, msg, sev, out, size);
}

// The post's detour: a dropped error is only counted.
uintptr_t Post(uintptr_t logger, const char* text, uint32_t sev) {
    if (!t_drop) return g_post(logger, text, sev);
    t_drop = false;
    CountOnly(logger, sev);
    return 0;
}

// 48 bytes of the stub page near the image (rel32 reach), nullptr when no page could be had.
uint8_t* Stub() {
    static uint8_t* stubs = nullptr;
    for (uintptr_t a = (g_exe - 0x10000000) & ~static_cast<uintptr_t>(0xFFFF); !stubs && a > g_exe - 0x70000000; a -= 0x10000)
        stubs = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    return stubs ? (stubs += 48) - 48 : nullptr;
}
void AbsJump(uint8_t* at, uintptr_t to) { at[0] = 0xFF, at[1] = 0x25, memset(at + 2, 0, 4), memcpy(at + 6, &to, 8); }

// Stores the 8 bytes at exe+rva (8-aligned) in one write, so no thread runs a half-written patch.
void Store8(uint32_t rva, const uint8_t* bytes) {
    void* f = reinterpret_cast<void*>(g_exe + rva);
    DWORD old;
    VirtualProtect(f, 8, PAGE_EXECUTE_READWRITE, &old);
    InterlockedExchange64(static_cast<volatile LONG64*>(f), *reinterpret_cast<const LONG64*>(bytes));
    VirtualProtect(f, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 8);
}

// Sends exe+rva to fn through a stub near the image, *orig the trampoline: the first len bytes (whole instructions,
// position independent, len 5..8) must be check and move to the trampoline. Else nullptr, with the first bytes in why.
void* Detour(uint32_t rva, const char* check, size_t len, void* fn, void** orig, char (&why)[48]) {
    uint8_t* f = reinterpret_cast<uint8_t*>(g_exe + rva);
    if (memcmp(f, check, len) != 0) {
        for (size_t i = 0; i < len; ++i) snprintf(why + i * 3, 4, " %02X", f[i]);
        return nullptr;
    }
    uint8_t* jump = Stub();
    if (!jump) return strcpy_s(why, " (no stub page)"), nullptr;
    uint8_t* tramp = jump + 16;
    AbsJump(jump, reinterpret_cast<uintptr_t>(fn));
    memcpy(tramp, f, len);
    AbsJump(tramp + len, g_exe + rva + len);
    *orig = tramp;  // before the jump is written: a thread entering at once finds it
    const int32_t rel = static_cast<int32_t>(jump - (f + 5));
    uint8_t patch[8];  // function entries are 16-aligned: one 8-byte store, so no thread sees a half-written jump
    memcpy(patch, f, 8);
    patch[0] = 0xE9;
    memcpy(patch + 1, &rel, 4);
    memset(patch + 5, 0x90, len - 5);
    Store8(rva, patch);
    why[0] = 0;
    return tramp;
}

// The formatter's prologue 48 8B C4 55 41 54 (mov rax,rsp; push rbp; push r12) moves whole to the trampoline: the
// detour reaches it by a call, so mov rax,rsp there sees the rsp of a direct call.
void InstallErrorLevers(bool skip, uint32_t cap) {
    char why[48] = "";
    auto o = [](auto& p) { return reinterpret_cast<void**>(&p); };
    if (cap && !Detour(0x142DD80, "\x40\x53\x55\x56\x57", 5, reinterpret_cast<void*>(&Post), o(g_post), why)) {
        Line("ErrorRepeatCap=%u: skipped, the post 0142DD80 starts%s", cap, why);
        cap = 0;
    } else if (cap) Line("ErrorRepeatCap=%u: installed (post 0142DD80 hooked%s)", cap, why);
    else Line("ErrorRepeatCap=0: left");
    if (!skip && !cap) return void(Line("ErrorSkipFormat=0: left"));
    if (!Detour(0x142EB00, "\x48\x8B\xC4\x55\x41\x54", 6, reinterpret_cast<void*>(&Format), o(g_format), why)) {
        Line("ErrorSkipFormat=%d: skipped, and the cap with it: the formatter 0142EB00 starts%s", skip, why);
        return;  // the post's detour, if any, passes everything on: t_drop stays false
    }
    g_skipFormat = skip;
    g_cap = cap;
    Line(skip ? "ErrorSkipFormat=1: installed (formatter 0142EB00 hooked%s)" : "ErrorSkipFormat=0: left (formatter 0142EB00 hooked%s for the cap)", why);
}

// --- the Papyrus log off the script threads (OffThreadLog) ----------------------------------------------------------
// The post's write, SkyrimScript::Logger::PostErrorImpl 009A43D0 (logger, text; ID 53551), stamps, formats and writes
// the line under the log's mutex. Its detour copies the line into one byte ring and returns; one PIN thread writes the
// entries in order through the game's own PostErrorImpl. The count and the LogEvent fan-out stay on the caller's thread.
// No producer waits: a full ring drops the line, and the next one with space first queues a line saying how many.
// Queued entries are lost on a crash or quit (SKSE64 sends no quit message, so nothing drains them).
using WriteFn = void (*)(uintptr_t, const char*);
WriteFn g_write = nullptr;
struct Entry { uintptr_t logger; uint32_t len; };  // then the text with its NUL; len a multiple of 8. logger 0: the
                                                   // ring's tail from here is unused, the next entry is at 0
uint8_t* g_ring = nullptr;
uint32_t g_ringSize = 0;
volatile LONG g_ringLock = 0;
volatile LONG64 g_head = 0, g_tail = 0;  // bytes ever queued (under the lock) and freed (by the log thread)
LONG64 g_dropsNoted = 0;                 // under the lock: the drops a queued line has reported

// Under the lock: one entry, or false when it does not fit.
bool Put(uintptr_t logger, const char* text, size_t n) {
    const uint32_t len = static_cast<uint32_t>(sizeof(Entry) + n + 8) & ~7u;
    const uint64_t head = g_head, pos = head % g_ringSize, pad = pos + len > g_ringSize ? g_ringSize - pos : 0;
    const uint64_t used = head - g_tail + pad + len;
    if (used > g_ringSize) return false;
    if (pad) *reinterpret_cast<uintptr_t*>(g_ring + pos) = 0;  // pos and pad are multiples of 8: room for logger
    auto* e = reinterpret_cast<Entry*>(g_ring + (pad ? 0 : pos));
    *e = {logger, len};
    memcpy(e + 1, text, n + 1);
    if (static_cast<LONG64>(used) > g_maxUsed) g_maxUsed = used;
    InterlockedExchange64(&g_head, static_cast<LONG64>(head + pad + len));  // publishes the entry
    InterlockedIncrement64(&g_queued);
    return true;
}

void Enqueue(uintptr_t logger, const char* text) {
    if (!Read<uint8_t>(g_exe + 0x2019438)) return;  // bEnableLogging off: as the game
    const size_t n = strlen(text);
    Acquire(&g_ringLock);
    bool ok = true;
    if (const LONG64 lost = g_logDropped - g_dropsNoted) {
        char b[160];
        const int m = snprintf(b, sizeof b, "Papyrus Improvements NG: %lld log lines dropped (log queue full, LogQueueKB=%u)",
                               lost, g_ringSize / 1024);
        if ((ok = Put(logger, b, static_cast<size_t>(m)))) g_dropsNoted += lost;
    }
    if (!ok || !Put(logger, text, n)) InterlockedIncrement64(&g_logDropped);
    InterlockedExchange(&g_ringLock, 0);
}

DWORD WINAPI LogLoop(void*) {
    for (;;) {
        const uint64_t head = g_head;
        uint64_t tail = g_tail;
        if (tail == head) Sleep(10);
        for (; tail != head; InterlockedExchange64(&g_tail, static_cast<LONG64>(tail))) {
            const auto* e = reinterpret_cast<const Entry*>(g_ring + tail % g_ringSize);
            if (e->logger) g_write(e->logger, reinterpret_cast<const char*>(e + 1)), InterlockedIncrement64(&g_written);
            tail += e->logger ? e->len : g_ringSize - tail % g_ringSize;
        }
    }
}

// PostErrorImpl's prologue 40 57 48 83 EC 40 (push rdi; sub rsp,0x40) moves whole to the trampoline.
void InstallOffThreadLog(uint32_t kb) {
    if (!Read<uint8_t>(g_exe + 0x2019438)) return void(Line("OffThreadLog: bEnableLogging=0, left"));
    kb = kb < 64 ? 64 : kb > 16384 ? 16384 : kb;
    g_ringSize = kb * 1024;
    g_ring = static_cast<uint8_t*>(VirtualAlloc(nullptr, g_ringSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    const HANDLE t = g_ring ? CreateThread(nullptr, 0, &LogLoop, nullptr, 0, nullptr) : nullptr;  // idle until queued
    if (!t) return void(Line("OffThreadLog: no memory or thread for LogQueueKB=%u, left", kb));
    char why[48] = "";
    // An entry hook: PostErrorImpl 009A43D0 has no direct caller and is reached through two pointers (the logger's
    // vtable 035F11D0 and the global 02019438); one 5-byte E9 others chain through covers both.
    if (!Detour(0x9A43D0, "\x40\x57\x48\x83\xEC\x40", 6, reinterpret_cast<void*>(&Enqueue), reinterpret_cast<void**>(&g_write), why))
        Line("OffThreadLog: skipped, PostErrorImpl 009A43D0 starts%s", why);
    else Line("OffThreadLog: installed (PostErrorImpl 009A43D0 hooked, LogQueueKB=%u)", kb);
    CloseHandle(t);
}

// --- the stack dump, bounded (DumpStackCap) -------------------------------------------------------------------------
// The overstress dump calls the debug interface's slot 1, 0144CF90 (this; ID 104844), which walks every stack and calls
// 01434160 (stack, frame list, logger; ID 104492) or 01433C60 (stack, logger; ID 104491) per stack. After the cap the
// per-stack calls return without writing; no caller reads their rax (0144CF90 and its 01457060, read from the disasm).
// Both are called only from inside 0144CF90, so its count per thread restarts there.
using DumpFn = void (*)(uintptr_t);
using StackFn = void (*)(uintptr_t, uintptr_t, uintptr_t);
using StackVarsFn = void (*)(uintptr_t, uintptr_t);
DumpFn g_dump = nullptr;
StackFn g_stack = nullptr;
StackVarsFn g_stackVars = nullptr;
uint32_t g_dumpCap = 0;
thread_local uint32_t t_stacks = 0, t_skipped = 0;

bool StackAdmit() {
    if (t_stacks < g_dumpCap) return ++t_stacks, true;
    return ++t_skipped, false;
}
void Stack(uintptr_t s, uintptr_t f, uintptr_t l) { if (StackAdmit()) g_stack(s, f, l); }
void StackVars(uintptr_t s, uintptr_t l) { if (StackAdmit()) g_stackVars(s, l); }

void Dump(uintptr_t self) {
    t_stacks = t_skipped = 0;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    g_dump(self);
    QueryPerformanceCounter(&t1);
    const double ms = (t1.QuadPart - t0.QuadPart) * g_msPerTick;
    InterlockedIncrement64(&g_dumps);
    InterlockedAdd64(&g_dumpStacks, t_stacks);
    InterlockedAdd64(&g_dumpSkipped, t_skipped);
    if (ms > g_dumpMsMax) g_dumpMsMax = ms;
    char b[160];
    snprintf(b, sizeof b, "Papyrus Improvements NG: stack dump wrote %u stacks, skipped %u (DumpStackCap=%u) in %.1f ms",
             t_stacks, t_skipped, g_dumpCap, ms);
    reinterpret_cast<PostFn>(g_exe + 0x142DD80)(Read<uintptr_t>(self + 0x60), b, 0);  // the logger the dump writes to
}

// Entry hooks (5-byte E9, others chain): 0144CF90 is reached only through the VM's vtable at +0x20 (vfunc_1, no
// direct caller), so its entry serves exactly the slot's callers; 01434160 (four calls in the dump, one in 01457060)
// and 01433C60 (one call, in the dump) are not widely called, and one entry hook each replaces five call-site patches.
// Prologues: 0144CF90 40 55 53 56 57 (push rbp/rbx/rsi/rdi), 01434160 48 8B C4 55 57 (mov rax,rsp moves whole, as for
// the formatter), 01433C60 48 89 54 24 10 (mov [rsp+10],rdx). A per-stack hook that fails leaves that kind uncapped.
void InstallDumpCap(uint32_t cap) {
    g_dumpCap = cap < 1 ? 1 : cap > 5000 ? 5000 : cap;
    char why[48] = "";
    auto o = [](auto& p) { return reinterpret_cast<void**>(&p); };
    if (!Detour(0x144CF90, "\x40\x55\x53\x56\x57", 5, reinterpret_cast<void*>(&Dump), o(g_dump), why))
        return void(Line("DumpStackCap=%u: skipped, the dump 0144CF90 starts%s", g_dumpCap, why));
    if (!Detour(0x1434160, "\x48\x8B\xC4\x55\x57", 5, reinterpret_cast<void*>(&Stack), o(g_stack), why))
        Line("DumpStackCap: 01434160 starts%s, its stacks uncapped", why);
    if (!Detour(0x1433C60, "\x48\x89\x54\x24\x10", 5, reinterpret_cast<void*>(&StackVars), o(g_stackVars), why))
        Line("DumpStackCap: 01433C60 starts%s, its stacks uncapped", why);
    Line("DumpStackCap=%u: installed (dump 0144CF90 hooked)", g_dumpCap);
}

// --- the overlap check and the order ledger, at the tasklet call's callable test --------------------------------
volatile LONG g_stopped = 0;  // the check saw an overlap, or the ledger was full: PIN's marks off for the session
volatile bool g_ready = false;  // the kinds below are recorded
// Every IFunction PIN marks callable, recorded at 01446483 while Install marks (Capture), with its kind.
// kNeutral: registrations and waits
enum Kind : uint8_t { kOther, kRead, kNeutral, kWrite, kPureKind };
// Locks around the call (NativeCall), on every path: PIN's lock exclusive or shared (kPX, kPS; taken only here, by a
// thread that holds no engine lock, so no engine-lock holder ever waits for it: no wait cycle through it), then the
// engine's own: the high-actor list's
// BSReadWriteLock 0319C2B0 for read (kHigh), the animation-event registry's mutex [031AFBA8]+0x10 (kReg),
// ProcessLists' spinlocks +0x100 and +0x120 (kProc), and self's extra-data list lock +0x18 for read (kExtra; only for
// the inline call Check passed, whose self it knows: a queued call runs in the message slice as vanilla does).
enum Guard : uint8_t { kPX = 1, kPS = 2, kHigh = 4, kReg = 8, kProc = 16, kExtra = 32 };
// Work posted to the main thread and not yet applied (refused at the callable test while it is pending): a task-queue
// entry whose packet names self or arg 0 (pSelf, pArg0), any task of a type (pKill 10, pSpell 0x5D/0x5E, pPerk
// 0x58/0x5F, pCombat 0x2A, pKnock 0x0C, pWeather 0x40, pModel 0x55), a Quest.Stop/Reset whose story-teller clean-up has
// not run (pQuest), a NoWait enable/disable functor (pFunctor), the player's teleport request (pTeleport), a
// task-queue entry naming the player (pPlayer), an effect-shader or visual-effect Play task 0x4E (pEffect).
enum Pend : uint16_t { pSelf = 1, pArg0 = 2, pKill = 4, pSpell = 8, pPerk = 16, pCombat = 32, pKnock = 64,
                       pWeather = 128, pModel = 256, pQuest = 512, pFunctor = 1024, pTeleport = 2048, pPlayer = 4096, pEffect = 8192 };
enum Post : uint8_t { oQuest = 1, oFunctor = 2, oVanilla = 128 };  // what a native leaves pending (NativeCall);
// oVanilla: a kOther row the game marks callable
struct KindSlot { uintptr_t fn; uint8_t kind, guard, test, post; uint16_t pend; };
// Batch 2d rows (PLAN-2d.md): each with its argument test and, where it shares data with another moved row, PIN's lock.
// Marked with kLockWrites (TaskletAudited and TaskletActorReads). Not moved: SetSubGraphFloatVariable and
// SetAnimationVariableInt (their graph-variable write AB32B0 was seen once on a loader thread, caller unknown),
// ProcessTrapHit (other callers of its hit path not enumerated), ForceFirstPerson (PapyrusUtil switches the camera's
// state on tasklets), AddPerk and StartCannibal (the test passes only where the native does nothing).
struct Row { const char* script; const char* name; uint8_t kind, guard, test; uint16_t pend; uint8_t post; };
// The final table's rows (FINAL.tsv, 10 Dec 2026, with the second review): each with its locks, argument test and
// pending refusals. One PIN lock serves every set the audit named: writers exclusive, so no two guarded writers run
// at once. The main thread's work in the section (sound conditions included) runs beside the game's own message slice
// too (Job_VM_update 006D2CD0 runs ProcessRegisteredUpdates on a job worker), so it is not held off (SAFEGUARD.md).
constexpr Row kFinal[] = {
    {"ActiveMagicEffect", "RegisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"Actor", "AddPerk", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "AddShout", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "AttachAshPile", kWrite, 0, tAshPile, 0, 0},
    {"Actor", "CanFlyHere", kRead, 0, 0, pTeleport, 0},
    {"Actor", "ClearArrested", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "ClearExpressionOverride", kWrite, 0, t3D, 0, 0},
    {"Actor", "ClearExtraArrows", kWrite, 0, tQueue, 0, 0},
    {"Actor", "ClearKeepOffsetFromActor", kWrite, kPX, 0, 0, 0},
    {"Actor", "ClearLookAt", kWrite, kPX, 0, 0, 0},
    {"Actor", "EnableAI", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "EvaluatePackage", kWrite, kPX, 0, 0, 0},
    {"Actor", "GetActorValue", kRead, kPS, tAvCur, pSpell, 0},
    {"Actor", "GetActorValueMax", kRead, kPS, tAvMax, pSpell, 0},
    {"Actor", "GetActorValuePercentage", kRead, kPS, tAvPct, pSpell, 0},
    {"Actor", "GetBaseActorValue", kRead, 0, tAvBase, 0, 0},
    {"Actor", "GetBribeAmount", kRead, kPS, tBribe, pPerk|pPlayer, 0},
    {"Actor", "GetCombatState", kRead, 0, 0, pSelf|pKill|pCombat, 0},
    {"Actor", "GetCombatTarget", kRead, 0, 0, pSelf|pCombat, 0},
    {"Actor", "GetCurrentPackage", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedArmorInSlot", kRead, kPS, 0, 0, 0},
    {"Actor", "GetEquippedItemType", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedShield", kRead, 0, t3D, pSelf|pModel|pKill, 0},
    {"Actor", "GetEquippedShout", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedSpell", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedWeapon", kRead, 0, t3D, pSelf|pModel|pKill, 0},
    {"Actor", "GetFactionRank", kRead, kPS, 0, pQuest, 0},
    {"Actor", "GetFactionReaction", kRead, kPX, 0, 0, 0},
    {"Actor", "GetForcedLandingMarker", kRead, kExtra, 0, 0, 0},
    {"Actor", "GetGoldAmount", kRead, kPS, 0, pSelf|pKill, 0},
    {"Actor", "GetHighestRelationshipRank", kRead, 0, 0, pKill, 0},
    {"Actor", "GetKiller", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetLightLevel", kRead, 0, 0, pTeleport, 0},
    {"Actor", "GetLowestRelationshipRank", kRead, 0, 0, pKill, 0},
    {"Actor", "GetRelationshipRank", kRead, 0, 0, pKill, 0},
    {"Actor", "GetWarmthRating", kRead, kPS, 0, 0, 0},
    {"Actor", "HasLOS", kRead, kPX, tNotPlayer, 0, 0},
    {"Actor", "HasMagicEffect", kRead, 0, 0, pSpell|pQuest, 0},
    {"Actor", "HasMagicEffectWithKeyword", kRead, 0, t3D, pSpell|pQuest, 0},
    {"Actor", "HasPerk", kRead, 0, 0, pPerk, 0},
    {"Actor", "HasSpell", kRead, kPS, tHasSpell, pSpell|pQuest, 0},
    {"Actor", "IsAlarmed", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "IsAllowedToFly", kRead, kPS, tAvHealth, 0, 0},
    {"Actor", "IsArrestingTarget", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "IsBeingRidden", kRead, 0, 0, pKill|pKnock|pFunctor, 0},
    {"Actor", "IsBribed", kRead, kPX, 0, 0, 0},
    {"Actor", "IsDead", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "IsEquipped", kRead, kPS, 0, 0, 0},
    {"Actor", "IsInCombat", kRead, 0, 0, pSelf|pCombat, 0},
    {"Actor", "IsInFaction", kRead, kPS, 0, pQuest, 0},
    {"Actor", "IsOnMount", kRead, 0, 0, pSelf|pKill|pKnock|pFunctor, 0},
    {"Actor", "IsRunning", kRead, 0, tRunning, pSelf, 0},
    {"Actor", "IsSneaking", kRead, 0, 0, pSelf, 0},
    {"Actor", "KeepOffsetFromActor", kWrite, kPX, 0, 0, 0},
    {"Actor", "Kill", kWrite, kPX, tKill, 0, 0},
    {"Actor", "KillSilent", kWrite, kPX, tKill, 0, 0},
    {"Actor", "ModFactionRank", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "RemoveFromAllFactions", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "RemoveFromFaction", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "SendLycanthropyStateChanged", kWrite, 0, t3D, pSpell|pQuest, 0},
    {"Actor", "SendVampirismStateChanged", kWrite, 0, t3D, pSpell|pQuest, 0},
    {"Actor", "SetActorValue", kWrite, 0, tAvSet, 0, 0},
    {"Actor", "SetAllowFlying", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "SetAllowFlyingEx", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "SetAlpha", kWrite, kPS, tAlpha, 0, 0},
    {"Actor", "SetCrimeFaction", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "SetCriticalStage", kWrite, kPX, tQueue, 0, 0},
    {"Actor", "SetDontMove", kWrite, kPX, tFalse0, 0, 0},
    {"Actor", "SetFactionRank", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "SetGhost", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "SetLookAt", kWrite, kPX, tArg0, 0, 0},
    {"Actor", "SetNoBleedoutRecovery", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "SetPlayerControls", kWrite, kPX, tFalse0, 0, 0},
    {"Actor", "SetRestrained", kWrite, kPX, tFalse0, 0, 0},
    {"Actor", "SetSubGraphFloatVariable", kWrite, 0, 0, 0, 0},
    {"Actor", "StartCannibal", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "StartCombat", kWrite, 0, 0, pKill|pCombat, 0},
    {"Actor", "StopCombat", kWrite, kPX, tCombat, 0, 0},
    {"Actor", "TrapSoul", kWrite, kPX, tTrapSoul, 0, 0},
    {"Actor", "WornHasKeyword", kRead, kPS, 0, 0, 0},
    {"ActorBase", "SetOutfit", kWrite, 0, tOutfit, 0, 0},
    {"Alias", "RegisterForAnimationEvent", kOther, kReg, 0, 0, oVanilla},
    {"Alias", "UnregisterForAnimationEvent", kOther, kReg, 0, 0, oVanilla},
    {"Cell", "GetActorOwner", kRead, kExtra, tCellOwner, 0, 0},
    {"Cell", "GetFactionOwner", kRead, kExtra, tCellOwner, 0, 0},
    {"Cell", "IsAttached", kRead, 0, 0, pTeleport, 0},
    {"Cell", "SetActorOwner", kWrite, kPX, tNpc0, 0, 0},
    {"Cell", "SetFactionOwner", kWrite, kPX, tFaction0, 0, 0},
    {"Cell", "SetPublic", kWrite, 0, 0, 0, 0},
    {"Debug", "Notification", kWrite, kPX, 0, 0, 0},
    {"Debug", "PlayerMoveToAndWait", kWrite, kPX, 0, pTeleport, 0},
    {"Debug", "ToggleAI", kWrite, kPX|kHigh, 0, 0, 0},
    {"EffectShader", "Play", kWrite, 0, tShader, 0, 0},
    {"EffectShader", "Stop", kWrite, 0, tArg0, pEffect, 0},
    {"Faction", "CanPayCrimeGold", kRead, kPS, tFactionSelf, pCombat, 0},
    {"Faction", "GetCrimeGold", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetCrimeGoldNonViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetCrimeGoldViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetInfamy", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetInfamyNonViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetInfamyViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "IsFactionInCrimeGroup", kRead, kPS, 0, 0, 0},
    {"Faction", "ModReaction", kWrite, kPX, tModReaction, 0, 0},
    {"Faction", "SetAlly", kWrite, kPX|kHigh, 0, 0, 0},
    {"Faction", "SetEnemy", kWrite, kPX|kHigh, 0, 0, 0},
    {"Faction", "SetPlayerEnemy", kWrite, kPX|kHigh, 0, 0, 0},
    {"Faction", "SetPlayerExpelled", kWrite, kPX, 0, 0, 0},
    {"Faction", "SetReaction", kWrite, kPX, tSetReaction, 0, 0},
    {"Form", "HasKeyword", kRead, 0, 0, pQuest, 0},
    {"Form", "RegisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"Form", "UnregisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"FormList", "AddForm", kWrite, kPX, 0, 0, 0},
    {"FormList", "Find", kRead, kPS, 0, 0, 0},
    {"FormList", "GetAt", kRead, kPS, 0, 0, 0},
    {"FormList", "GetSize", kRead, kPS, 0, 0, 0},
    {"FormList", "HasForm", kRead, kPS, 0, 0, 0},
    {"FormList", "RemoveAddedForm", kWrite, kPX, 0, 0, 0},
    {"FormList", "Revert", kWrite, kPX, 0, 0, 0},
    {"Game", "CalculateFavorCost", kRead, kPS, tFavor, pPlayer, 0},
    {"Game", "ClearTempEffects", kWrite, 0, tQueue, 0, 0},
    {"Game", "FastTravel", kWrite, kPX, tArg0, pTeleport, 0},
    {"Game", "FindClosestActor", kRead, kHigh, 0, pFunctor|pTeleport, 0},
    {"Game", "FindClosestReferenceOfAnyTypeInList", kRead, 0, 0, pFunctor, 0},
    {"Game", "FindClosestReferenceOfType", kRead, 0, tNotProj0, pFunctor, 0},
    {"Game", "FindRandomActor", kRead, kHigh, 0, pFunctor|pTeleport, 0},
    {"Game", "FindRandomReferenceOfAnyTypeInList", kRead, 0, 0, pFunctor, 0},
    {"Game", "FindRandomReferenceOfType", kRead, 0, tNotProj0, pFunctor, 0},
    {"Game", "ForceFirstPerson", kWrite, kPX, tQueue, 0, 0},
    {"Game", "ForceThirdPerson", kWrite, kPX, tThird, 0, 0},
    {"Game", "GetGameSettingString", kRead, 0, 0, 0, 0},
    {"Game", "GetRealHoursPassed", kWrite, kPX, 0, 0, 0},
    {"Game", "GetSunPositionX", kRead, 0, 0, 0, 0},
    {"Game", "IncrementStat", kWrite, kPX, 0, 0, 0},
    {"Game", "RequestModel", kWrite, 0, 0, 0, 0},
    {"Game", "SendWereWolfTransformation", kWrite, kPX|kHigh, 0, 0, 0},
    {"Game", "SetBeastForm", kWrite, kPX, 0, 0, 0},
    {"Game", "SetPlayerReportCrime", kWrite, kPX, 0, 0, 0},
    {"Game", "ShakeCamera", kWrite, kPX, tArg0OrNone, pTeleport, 0},
    {"Game", "ShowTitleSequenceMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "TeachWord", kWrite, kPX, tTeachWord, 0, 0},
    {"Game", "UnlockWord", kWrite, kPX, tUnlockWord, 0, 0},
    {"LeveledActor", "AddForm", kWrite, kPX, 0, 0, 0},
    {"LeveledActor", "Revert", kWrite, kPX, 0, 0, 0},
    {"LeveledItem", "AddForm", kWrite, kPX, 0, 0, 0},
    {"LeveledItem", "Revert", kWrite, kPX, 0, 0, 0},
    {"Location", "GetRefTypeAliveCount", kRead, 0, 0, pKill|pFunctor, 0},
    {"Location", "GetRefTypeDeadCount", kRead, 0, 0, pKill|pFunctor, 0},
    {"Location", "HasRefType", kRead, kPS, 0, pKill|pFunctor|pQuest, 0},
    {"Location", "IsLoaded", kRead, 0, 0, pTeleport, 0},
    {"Location", "SetKeywordData", kWrite, kPX, tKeywordData, 0, 0},
    {"LocationAlias", "Clear", kOther, kPX, 0, 0, oVanilla},
    {"LocationAlias", "ForceLocationTo", kOther, kPX, 0, 0, oVanilla},
    {"Message", "Show", kWrite, kPX, tMessage, 0, 0},
    {"ObjectReference", "CalculateEncounterLevel", kRead, 0, 0, 0, 0},
    {"ObjectReference", "CreateDetectionEvent", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "Delete", kWrite, kPX, tQueueSelf, 0, oFunctor},
    {"ObjectReference", "DisableNoWait", kOther, 0, 0, 0, oFunctor|oVanilla},
    {"ObjectReference", "EnableNoWait", kOther, 0, 0, 0, oFunctor|oVanilla},
    {"ObjectReference", "GetAllItemsCount", kRead, kPS, 0, pKill, 0},
    {"ObjectReference", "GetAngleX", kRead, 0, 0, pTeleport, 0},
    {"ObjectReference", "GetAngleY", kRead, 0, 0, pTeleport, 0},
    {"ObjectReference", "GetAngleZ", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetAnimationVariableBool", kRead, 0, tSelf3D, 0, 0},
    {"ObjectReference", "GetAnimationVariableFloat", kRead, 0, tSelf3D, 0, 0},
    {"ObjectReference", "GetAnimationVariableInt", kRead, 0, tSelf3D, 0, 0},
    {"ObjectReference", "GetCurrentLocation", kRead, 0, tRefCell, pTeleport, 0},
    {"ObjectReference", "GetCurrentScene", kRead, kExtra, 0, pKill|pQuest, 0},
    {"ObjectReference", "GetDistance", kRead, 0, tDistance, pSelf|pArg0|pTeleport, 0},
    {"ObjectReference", "GetEditorLocation", kRead, 0, tEditorLoc, pSelf, 0},
    {"ObjectReference", "GetHeadingAngle", kRead, 0, tDistance, pSelf|pArg0|pTeleport, 0},
    {"ObjectReference", "GetItemCount", kRead, kPS, 0, 0, 0},
    {"ObjectReference", "GetItemHealthPercent", kRead, kExtra, 0, 0, 0},
    {"ObjectReference", "GetLockLevel", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetOpenState", kRead, 0, tSelf, pSelf, 0},
    {"ObjectReference", "GetParentCell", kRead, 0, 0, pTeleport, 0},
    {"ObjectReference", "GetPositionX", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetPositionY", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetPositionZ", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetTriggerObjectCount", kRead, 0, 0, 0, 0},
    {"ObjectReference", "HasEffectKeyword", kRead, 0, 0, pSpell, 0},
    {"ObjectReference", "HasNode", kRead, kProc, tSelf3D, pSelf, 0},
    {"ObjectReference", "IgnoreFriendlyHits", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "IsActivateChild", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsContainerEmpty", kRead, kPS, 0, pKill, 0},
    {"ObjectReference", "IsLockBroken", kRead, 0, tLockBroken, pPerk|pPlayer, 0},
    {"ObjectReference", "IsLocked", kRead, 0, 0, 0, 0},
    {"ObjectReference", "Lock", kWrite, kPX, tLock, 0, 0},
    {"ObjectReference", "MoveTo", kWrite, 0, 0, pSelf|pArg0|pTeleport, 0},
    {"ObjectReference", "MoveToInteractionLocation", kWrite, 0, tArg03D, pArg0|pTeleport, 0},
    {"ObjectReference", "MoveToMyEditorLocation", kWrite, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "MoveToNode", kWrite, kProc, tArg03D, pArg0, 0},
    {"ObjectReference", "PlayGamebryoAnimation", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "PlayTerrainEffect", kWrite, 0, tQueueSelf, 0, 0},
    {"ObjectReference", "ProcessTrapHit", kWrite, kPX, tTrapHit, 0, 0},
    {"ObjectReference", "PushActorAway", kWrite, 0, tQueueSelf, 0, 0},
    {"ObjectReference", "RemoveAllItems", kWrite, kPX, tRemoveAll, 0, 0},
    {"ObjectReference", "RemoveAllStolenItems", kWrite, kPX, tRemoveAll, 0, 0},
    {"ObjectReference", "RemoveDependentAnimatedObjectReference", kWrite, 0, tDependent, 0, 0},
    {"ObjectReference", "RemoveItem", kWrite, 0, 0, pSelf, 0},
    {"ObjectReference", "SetActorOwner", kWrite, kPX, tNpc0, 0, 0},
    {"ObjectReference", "SetAngle", kWrite, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "SetAnimationVariableBool", kWrite, 0, tSelf, 0, 0},
    {"ObjectReference", "SetAnimationVariableFloat", kWrite, 0, tSelf3D, 0, 0},
    {"ObjectReference", "SetAnimationVariableInt", kWrite, 0, tSelf, 0, 0},
    {"ObjectReference", "SetDestroyed", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "SetFactionOwner", kWrite, kPX, tFaction0, 0, 0},
    {"ObjectReference", "SetLockLevel", kWrite, kPX, tLockLevel, 0, 0},
    {"ObjectReference", "SetMotionType", kWrite, 0, 0, pSelf, 0},
    {"ObjectReference", "SetNoFavorAllowed", kWrite, kPX, tNone, 0, 0},
    {"ObjectReference", "SetPosition", kWrite, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "WaitForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"Quest", "CompleteAllObjectives", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "CompleteQuest", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "FailAllObjectives", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "GetAlias", kRead, 0, 0, 0, 0},
    {"Quest", "GetCurrentStageID", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsActive", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsCompleted", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsObjectiveCompleted", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsObjectiveDisplayed", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsObjectiveFailed", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsRunning", kRead, 0, tQuestClean, pQuest, 0},
    {"Quest", "IsStageDone", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsStarting", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsStopped", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsStopping", kRead, 0, tQuestClean, pQuest, 0},
    {"Quest", "Reset", kOther, 0, 0, 0, oQuest},
    {"Quest", "SetObjectiveCompleted", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "SetObjectiveDisplayed", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "SetObjectiveFailed", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "Stop", kWrite, kPX, 0, 0, oQuest},
    {"Quest", "UpdateCurrentInstanceGlobal", kWrite, kPX, 0, pQuest, 0},
    {"Scene", "Start", kWrite, 0, 0, pQuest, 0},
    {"ShaderParticleGeometry", "Remove", kWrite, kProc, 0, 0, 0},
    {"SoundCategory", "Mute", kWrite, kPX, tSoundCat, 0, 0},
    {"SoundCategory", "Pause", kWrite, kPX, tSoundCat, 0, 0},
    {"SoundCategory", "SetFrequency", kWrite, kPX, 0, 0, 0},
    {"SoundCategory", "SetVolume", kWrite, kPX, 0, 0, 0},
    {"SoundCategory", "UnMute", kWrite, kPX, tSoundCat, 0, 0},
    {"SoundCategory", "UnPause", kWrite, kPX, tSoundCat, 0, 0},
    {"Utility", "GetCurrentGameTime", kRead, 0, 0, 0, 0},
    {"Weapon", "Fire", kWrite, 0, tQueue, 0, 0},
    {"Weather", "FindWeather", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetCurrentWeather", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetCurrentWeatherTransition", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetOutgoingWeather", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetSkyMode", kRead, 0, 0, pTeleport, 0},
    {"Weather", "ReleaseOverride", kWrite, kPX, 0, pWeather, 0},
    {"Weather", "SetActive", kWrite, kPX, tSky, 0, 0}};
// Open addressing, written only before g_ready; about 540 natives marked (every table, 10 Dec), so 2048 slots keep the
// probe short and never full (a full table would loop for ever in AddKind: the pvm-23 startup hang at 512 slots).
KindSlot g_kinds[2048];
size_t KindHash(uintptr_t fn) { return (fn >> 4) * 0x9E3779B97F4A7C15ull >> 53; }
void AddKind(const KindSlot& k) {
    for (size_t i = KindHash(k.fn);; i = (i + 1) & 2047)
        if (!g_kinds[i].fn || g_kinds[i].fn == k.fn) return void(g_kinds[i] = k);
}
KindSlot KindOf(uintptr_t fn) {
    for (size_t i = KindHash(fn); g_kinds[i].fn; i = (i + 1) & 2047)
        if (g_kinds[i].fn == fn) return g_kinds[i];
    return {fn, kOther, 0, 0, 0, 0};
}
// VM::Update (01444210) holds the freeze lock vm+0x9384 across its message and resume slices, which run only while the
// VM runs (vm+0x939C 0) and no freeze is asked (vm+0xA0's slot 1), the two tests IsCompletelyFrozen 01444A20 also
// makes. 0: not held by another thread. 1: held while a save freezes or thaws the VM (freeze bookkeeping and stack
// freezes 0144DDB0, no natives). 2: the update runs on another thread beside this tasklet call (overlap).
int UpdateBeside() {
    const LONG owner = Read<LONG>(g_vm + 0x9384);
    if (!owner || owner == static_cast<LONG>(GetCurrentThreadId())) return 0;
    const uintptr_t freeze = Read<uintptr_t>(g_vm + 0xA0);
    return Read<int32_t>(g_vm + 0x939C) != 0 ||
                   reinterpret_cast<bool (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(freeze) + 8))(freeze)
               ? 1
               : 2;
}
void Unmark() {
    for (const KindSlot& k : g_kinds)
        if (k.fn && k.kind != kPureKind && k.kind != kOther) *reinterpret_cast<volatile uint8_t*>(k.fn + 0x41) = 0;
}
void Stop(const char* why) {
    if (InterlockedExchange(&g_stopped, 1)) return;
    Unmark();
    Line("%s; PIN marks off for the session", why);
}

// The order ledger: a script's own read must see its own earlier write. Many writers only post their work (the task
// queue 006595D0, functors, the story teller, the player's teleport request), which the main thread applies after
// the section; in vanilla the script's next call waits for the next frame's message slice and sees it. So once a
// stack runs a native that may write (any native but PIN's reads, waits and registrations and kPure) it is marked
// until the posted work is applied, and its PIN-marked reads and writes queue meanwhile, as in vanilla. NativeCall
// marks it when the native runs, whichever way it got there (inline, queued for the object's lock or the callable
// test, suspended in the slice, a loaded save's re-queued stack).
// Entries are keyed by Stack* (rbx at 0144E988); a slot whose mark expired is free. A reused Stack* meets at most an
// old mark: one extra queued call. Reads of another script's pending write stay one frame early, as an order vanilla
// also gives two scripts.
struct LedgerMark { uintptr_t stack; LONG until; };
LedgerMark g_ledger[16384];
SRWLOCK g_ledgerLock = SRWLOCK_INIT;
// The stack's mark is raised to until (0: only read); returns whether it was marked before. A full probe window
// stops PIN's marks (fail safe: every call queues as in vanilla).
bool Ledger(uintptr_t stack, LONG until) {
    const LONG epoch = g_epoch;
    const size_t h = static_cast<size_t>((stack >> 4) * 0x9E3779B97F4A7C15ull >> 50);
    AcquireSRWLockExclusive(&g_ledgerLock);
    LedgerMark* at = nullptr;
    LedgerMark* free = nullptr;
    for (size_t i = 0; i < 16 && !at; ++i) {
        LedgerMark& m = g_ledger[(h + i) & 16383];
        if (m.stack == stack) at = &m;
        else if (!free && (!m.stack || m.until < epoch)) free = &m;
    }
    const bool marked = at && at->until >= epoch;
    if (at && until > at->until) at->until = until;
    else if (!at && until && free) *free = {stack, until};
    ReleaseSRWLockExclusive(&g_ledgerLock);
    if (until && !at && !free) return Stop("order ledger full"), true;
    return marked;
}

// AttemptFunctionCall's call of the function itself (0144EAF6, call [rax+0x78], IFunction::Call), on every path a
// native runs: inline on a tasklet, the message slice, and a call the slice suspended and the resume share runs later
// (0144F8A0). A native that may write marks its stack: inline in the section for this epoch (Job_Post_process applies
// it before the next), anywhere else through the next epoch. A kPX or kPS native runs under PIN's lock, on every path;
// the lock is outermost (taken before any engine lock the native takes) and a thread already holding it does not take
// it again, so it cannot deadlock.
// --- work pending for the main thread ---------------------------------------------------------------------------
// The epoch through which work posted now stays unapplied: posted in the section, Job_Post_process applies it this
// frame; anywhere else, by the next section's end at the latest.
// g_inSection first: RoundsJob raises g_epoch before it sets g_inSection, so a read at the section's start gets the new
// epoch (late, safe), never the old one with the section's 0.
LONG Until() {
    const bool in = g_inSection;
    return g_epoch + !in;
}
void Raise(volatile LONG* at, LONG until) {
    for (LONG v = *at; v < until && InterlockedCompareExchange(at, until, v) != v; v = *at) {}
}
volatile LONG g_typeUntil[128] = {}, g_postUntil[2] = {}, g_pendFull = 0;  // by task type, by Post bit, set overflow
// The objects task-queue packets name (the qword at +8 or +0x10: the reference or actor most tasks carry; a handle
// there is a small number and never matches), with the epoch through which their task is pending.
struct PendMark { uintptr_t p; LONG until; };
PendMark g_pend[4096];
SRWLOCK g_pendLock = SRWLOCK_INIT;
size_t PendHash(uintptr_t p) { return static_cast<size_t>((p >> 4) * 0x9E3779B97F4A7C15ull >> 52); }
void PendAdd(uintptr_t p, LONG until) {
    const LONG epoch = g_epoch;
    AcquireSRWLockExclusive(&g_pendLock);
    PendMark* at = nullptr;
    PendMark* free = nullptr;
    for (size_t i = 0; i < 16 && !at; ++i) {
        PendMark& m = g_pend[(PendHash(p) + i) & 4095];
        if (m.p == p) at = &m;
        else if (!free && (!m.p || m.until < epoch)) free = &m;
    }
    if (at) at->until = until > at->until ? until : at->until;
    else if (free) *free = {p, until};
    ReleaseSRWLockExclusive(&g_pendLock);
    if (!at && !free) Raise(&g_pendFull, until);  // fail safe: every object counts as pending
}
bool Pending(uintptr_t p) {
    const LONG epoch = g_epoch;
    if (!p || g_pendFull >= epoch) return p != 0;
    AcquireSRWLockShared(&g_pendLock);
    bool r = false;
    for (size_t i = 0; i < 16 && !r; ++i) {
        const PendMark& m = g_pend[(PendHash(p) + i) & 4095];
        r = m.p == p && m.until >= epoch;
    }
    ReleaseSRWLockShared(&g_pendLock);
    return r;
}
// TaskQueueInterface's push of every queued task (006595D0 > 00659699: mov rax,[rcx]; mov rdx,rsi; call [rax+8]); a
// call site inside the shared push, so another plugin's hook of 006595D0's entry still chains.
bool g_pushHooked = false;
char Push(uintptr_t q, uintptr_t packet) {
    if (g_ready) {
        const LONG until = Until();
        Raise(&g_typeUntil[Read<uint32_t>(packet) & 127], until);
        for (uintptr_t at = 8; at <= 0x10; at += 8)
            if (const uintptr_t p = Read<uintptr_t>(packet + at); p > 0xFFFFFFFF && !(p & 7)) PendAdd(p, until);
    }
    return reinterpret_cast<char (*)(uintptr_t, uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(q) + 8))(q, packet);
}

using Call = int (*)(uintptr_t, uintptr_t*, void*, void*, uint8_t);
SRWLOCK g_pinLock = SRWLOCK_INIT;
thread_local bool t_pinLock = false;
thread_local uintptr_t t_selfFn = 0, t_selfStack = 0, t_self = 0;  // the inline call Check passed, its self (kExtra)
void ReadLock(uintptr_t l) { reinterpret_cast<void (*)(uintptr_t)>(g_exe + 0xCC90C0)(l); }  // BSReadWriteLock, re-entrant
void ReadUnlock(uintptr_t l) { reinterpret_cast<void (*)(uintptr_t)>(g_exe + 0xCC9380)(l); }
int NativeCall(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet) {
    const Call call = reinterpret_cast<Call>(Read<uintptr_t>(Read<uintptr_t>(fn) + 0x78));
    uint8_t guard = 0;
    uintptr_t self = 0;
    if (g_ready && Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98) != g_exe + 0x14796D0) {  // not a script function
        const KindSlot k = KindOf(fn);
        if (k.kind == kOther || k.kind == kWrite) Ledger(*stack, Until());
        for (int b = 0; b < 2; ++b)
            if (k.post >> b & 1) Raise(&g_postUntil[b], Until());
        guard = t_pinLock ? k.guard & ~(kPX | kPS) : k.guard;
        if (t_selfFn == fn && t_selfStack == *stack) self = t_self;
        t_selfFn = 0;
    }
    if (!guard) return call(fn, stack, logger, vm, tasklet);
    const bool pin = guard & (kPX | kPS);
    if (pin) t_pinLock = true, guard & kPX ? AcquireSRWLockExclusive(&g_pinLock) : AcquireSRWLockShared(&g_pinLock);
    const uintptr_t reg = guard & kReg ? Read<uintptr_t>(g_exe + 0x31AFBA8) : 0,
                    proc = guard & kProc ? Read<uintptr_t>(g_exe + 0x20F69B0) : 0,
                    extra = guard & kExtra && self ? self + (Read<uint8_t>(self + 0x1A) == 0x3C ? 0x48 : 0x70) + 0x18 : 0;
    if (guard & kHigh) ReadLock(g_exe + 0x319C2B0);
    if (reg) Lock(reg + 0x10);
    if (proc) Lock(proc + 0x100), Lock(proc + 0x120);
    if (extra) ReadLock(extra);
    const int r = call(fn, stack, logger, vm, tasklet);
    if (extra) ReadUnlock(extra);
    if (proc) Unlock(proc + 0x120), Unlock(proc + 0x100);
    if (reg) Unlock(reg + 0x10);
    if (guard & kHigh) ReadUnlock(g_exe + 0x319C2B0);
    if (pin) guard & kPX ? ReleaseSRWLockExclusive(&g_pinLock) : ReleaseSRWLockShared(&g_pinLock), t_pinLock = false;
    return r;
}
// 0144EAF2 lea rdx,[rbp-0x80] (the stack's smart pointer) and 0144EAF6 call [rax+0x78] become a call to a stub that
// repeats the lea and jumps to NativeCall (the fifth argument stays at [rsp+0x28]); two nops pad to 0144EAF9.
// Patched at plugin load, before any script runs (the 7 bytes span two qwords).
// A call site's n game bytes (from rva) become a call to a stub that runs the pre bytes and jumps to fn, then nops.
// Patched at plugin load, before any game thread runs them (the bytes may span two qwords).
bool CallSite(uint32_t rva, const char* game, size_t n, const char* pre, size_t preN, void* fn) {
    uint8_t* c = reinterpret_cast<uint8_t*>(g_exe + rva);
    uint8_t* stub;
    if (memcmp(c, game, n) || !(stub = Stub())) return false;
    memcpy(stub, pre, preN);
    AbsJump(stub + preN, reinterpret_cast<uintptr_t>(fn));
    uint8_t p[16];
    memset(p, 0x90, n);
    p[0] = 0xE8;
    const int32_t rel = static_cast<int32_t>(stub - (c + 5));
    memcpy(p + 1, &rel, 4);
    DWORD old;
    VirtualProtect(c, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(c, p, n);
    VirtualProtect(c, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), c, n);
    Own(reinterpret_cast<uintptr_t>(c), n);
    return true;
}
bool HookNativeCall() {
    return CallSite(0x144EAF2, "\x48\x8D\x55\x80\xFF\x50\x78", 7, "\x48\x8D\x55\x80", 4, reinterpret_cast<void*>(&NativeCall));
}
bool g_callHooked = false;

// A script object's form: a form's handle holds its form ID in the low 32 bits and 0 in the top 16 (GetObjectForHandle
// 009A20A0); TESDataHandler::GetForm 001E01A0 looks it up under the form map's read lock. 0 for anything else.
uintptr_t ObjectForm(uintptr_t object) {
    if (!object) return 0;
    const uint64_t h = Read<uint64_t>(object + 0x20);  // BSScript::Object handle
    return h >> 48 ? 0 : reinterpret_cast<uintptr_t (*)(uint32_t)>(g_exe + 0x1E01A0)(static_cast<uint32_t>(h));
}
// A Variable holding an object (raw type an ObjectTypeInfo, not an array): its Object; else 0.
uintptr_t VarObject(uintptr_t var) {
    const uintptr_t t = Read<uintptr_t>(var);
    return t >= 16 && !(t & 1) ? Read<uintptr_t>(var + 8) : 0;
}
// Arg 0 names an actor value of an actor self (not InventoryWeight 0x1F or DamageResist 0x27): the value, else -1.
int AvArg(uintptr_t args, uintptr_t self) {
    const char* name = Read<uintptr_t>(args) == 2 ? Read<const char*>(args + 8) : nullptr;  // a string Variable
    if (!name || !self || Read<uint8_t>(self + 0x1A) != 0x3E) return -1;
    const int av = reinterpret_cast<int (*)(const char*)>(g_exe + 0x43BEA0)(name);  // LookupActorValueByName, 0xA4: none
    return av < 0 || av >= 0xA4 || av == 0x1F || av == 0x27 ? -1 : av;
}
uint32_t AvFlags(int av) { return Read<uint32_t>(Read<uintptr_t>(Read<uintptr_t>(g_exe + 0x20F6310) + 8 + av * 8) + 0x60); }
// The actor's cache entries for av are clean or absent, so the getters store nothing.
bool AvClean(uintptr_t self, int av, uint8_t t) {  // t: tAvCur, tAvMax or tAvPct
    const uintptr_t process = Read<uintptr_t>(self + 0xB8 + 0x40);  // the actor's ActorValueOwner +0x40, as 006B2230
    const uintptr_t caches = process ? Read<uintptr_t>(process + 0x50) : 0;
    if (!caches) return true;  // no caches: the getters compute and store nothing
    const uint32_t flags = AvFlags(av);
    const auto stale = [&](int bit, uintptr_t index, uintptr_t at) {  // index table, entry array at caches+at
        if (!(flags >> bit & 1)) return false;
        const int32_t i = Read<int32_t>(g_exe + index + av * 4);
        const uintptr_t entries = Read<uintptr_t>(caches + at);
        return i < 0 || !entries || Read<uint8_t>(entries + static_cast<uintptr_t>(i) * 8 + 4) != 0;
    };
    return !(t != tAvMax && stale(18, 0x319B0E0, 0x30)) && !(t != tAvCur && stale(19, 0x319B370, 0x48));
}

// A BSTEventSource (sinks: data +0, count +0x10; pending registrations +0x18, +0x28; its spinlock +0x48) with a sink
// beyond the engine's own (a vtable outside SkyrimSE.exe: SKSE plugins' sinks, which may assume the main thread).
uintptr_t g_imageEnd = 0;
bool Foreign(uintptr_t src) {
    if (!src) return true;
    Lock(src + 0x48);
    bool f = false;
    for (uintptr_t a = 0; a <= 0x18 && !f; a += 0x18) {
        const uintptr_t d = Read<uintptr_t>(src + a);
        for (uint32_t i = 0, n = d ? Read<uint32_t>(src + a + 0x10) : 0; i < n && !f; ++i) {
            const uintptr_t sink = Read<uintptr_t>(d + i * 8), vt = sink ? Read<uintptr_t>(sink) : 0;
            f = vt < g_exe || vt >= g_imageEnd;
        }
    }
    Unlock(src + 0x48);
    return f;
}

// The arguments come from AttemptFunctionCall's frame at the callable test (rbp as set at 0144E380): the self object at
// rbp-0xC0, the argument array (Variables of 0x10 bytes) at rbp-0x60 with its count at rbp-0x50, as 01461D00 reads
// them next. Anything not positively identified queues. Batch 2d's tests (PLAN-2d.md cites each): ShouldUseTaskQueue 006D1EE0 (reads a mode, its own TLS and a mask; a tasklet
// may call it), a plain reference (as GetDistance's), Is3DLoaded's own test (00A2D550: Get3D, vfunc +0x380, non-null), the
// player's form ID 0x14, a bool Variable (type 5, value qword at +8, 009F8180), the owner types NPC_ 0x2B and FACT 0x0B.
uintptr_t g_player = 0;  // PlayerCharacter, looked up once at install
bool TestOk(uint8_t t, uintptr_t rbp) {
    const auto queues = [] { return reinterpret_cast<bool (*)()>(g_exe + 0x6D1EE0)(); };
    if (t == tQueue) return queues();
    const uintptr_t args = Read<uintptr_t>(rbp - 0x60);
    const uint32_t n = args ? Read<uint32_t>(rbp - 0x50) : 0;
    const uintptr_t self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    const auto type = [](uintptr_t f) { return f ? Read<uint8_t>(f + 0x1A) : uint8_t(0); };
    const auto plain = [&](uintptr_t f) { return type(f) == 0x3D || type(f) == 0x3E; };
    const uintptr_t vt0 = n ? Read<uintptr_t>(args) : 1;  // arg 0's raw type; 1: no argument
    const auto arg0 = [&] { return n ? ObjectForm(VarObject(args)) : 0; };  // a form lookup under the map's lock
    const bool actor = type(self) == 0x3E, npc = actor && Read<uint32_t>(self + 0x14) != 0x14;
    // Event sources (TESTS-1.md): ScriptEventSourceHolder 001D5230 (+0x478 equip, +0x318 container changed, +0x10D8
    // unique ID, +0xD10, +0x630), Inventory 0023C2D0, SoulsTrapped 006C8AF0; each a magic static built at startup.
    const auto holder = [](uint32_t at) { return reinterpret_cast<uintptr_t (*)()>(g_exe + 0x1D5230)() + at; };
    const auto source = [](uint32_t rva) { return reinterpret_cast<uintptr_t (*)()>(g_exe + rva)(); };
    // BGSEntryPoint 0068CE60: does the actor have a perk entry of this kind (reads; TESTS-2.md)
    const auto perks = [](uintptr_t a, uint8_t e) { return reinterpret_cast<bool (*)(uintptr_t, uint8_t)>(g_exe + 0x68CE60)(a, e); };
    const uintptr_t pc = g_player;
    const auto get3D = [](uintptr_t r) {  // TESObjectREFR::Get3D2 002E5770 (vt+0x380): reads its own TLS and loadedData +0x68 > +0x68
        return r && reinterpret_cast<uintptr_t (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(r) + 0x380))(r) != 0;
    };
    switch (t) {
    case tQueueSelf: return plain(self) && queues();
    case tSelf: return plain(self);
    case tArg0: return plain(arg0());
    case tArg0OrNone:  // None (type 0, or an object type with no object) means the player
        return vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && (!Read<uintptr_t>(args + 8) || plain(arg0())));
    case tNotPlayer: return npc;
    case tCombat: return npc && Read<uintptr_t>(self + 0x160);  // StopCombat's own test (009EB256)
    case t3D: return actor && reinterpret_cast<uintptr_t (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(self) + 0x380))(self);
    case tTrue0: return vt0 == 5 && Read<uint64_t>(args + 8) != 0;
    case tNpc0: return type(arg0()) == 0x2B;
    case tFaction0: return type(arg0()) == 0x0B;
    case tAvSet: {  // no cache flag (bits 18, 19) and no update callback 0319A460[av]
        const int av = n == 2 ? AvArg(args, self) : -1;
        return av >= 0 && !(AvFlags(av) >> 18 & 3) && !Read<uintptr_t>(g_exe + 0x319A460 + av * 8);
    }
    case tAlpha:  // an NPC (po3 Tweaks' first-person alpha fix, in some releases, walks the player's first-person 3D in
                  // Actor::SetAlpha 006C1AA5), no refraction extra (0015EBB0 on the list at +0x70), 0x36's cache clean
        return npc && !reinterpret_cast<uintptr_t (*)(uintptr_t)>(g_exe + 0x15EBB0)(self + 0x70) && AvClean(self, 0x36, tAvCur);
    case tOutfit: return type(self) == 0x2B && Read<uint32_t>(self + 0x14) >> 24 != 0xFF;  // not a temporary form
    case tShader: return type(self) == 0x55 && !Read<uintptr_t>(self + 0x160);  // no ambient sound (005CFB40)
    case tSky: {  // the Sky exists and has a current weather (+0x48), so SetWeather does not force one (0040E0C0)
        const uintptr_t sky = Read<uintptr_t>(g_exe + 0x31390E0);
        return sky && Read<uintptr_t>(sky + 0x48);
    }
    case tAvCur:
    case tAvMax:
    case tAvPct: {  // one AV name argument; the actor's cache entry for it clean or absent
        const int av = n == 1 ? AvArg(args, self) : -1;
        return av >= 0 && AvClean(self, av, t);
    }
    case tDistance: return n == 1 && plain(self) && plain(arg0());
    case tFalse0: return vt0 == 5 && Read<uint64_t>(args + 8) == 0;
    case tAvBase: return n == 1 && AvArg(args, self) >= 0;  // not DamageResist or InventoryWeight (computed on read)
    case tAvHealth: return actor && AvClean(self, 0x18, tAvCur);  // IsAllowedToFly reads Health's current value
    case tRefCell: {  // the player (pTeleport covers its move), or a cell whose loadedData has its encounter zone
        if (!plain(self)) return false;
        if (self == g_player) return true;
        const uintptr_t cell = Read<uintptr_t>(self + 0x60), ld = cell ? Read<uintptr_t>(cell + 0x130) : 0;
        return cell && (!ld || Read<uintptr_t>(ld + 0x160));
    }
    case tQuestClean:  // running, not stopping (flags +0xDC bits 0 and 7, 00A49A70), no promote task +0x248
        return type(self) == 0x4D && (Read<uint16_t>(self + 0xDC) & 0x81) == 1 && !Read<uintptr_t>(self + 0x248);
    case tHasSpell: {  // the player, or an NPC whose base has no leveled spells (no spell-cache build, 006EAF20)
        if (!npc) return actor;
        const uintptr_t base = Read<uintptr_t>(self + 0x40), sd = type(base) == 0x2B ? Read<uintptr_t>(base + 0xA8) : 0;
        return type(base) == 0x2B && (!sd || !Read<uint32_t>(sd + 0x1C));
    }
    case tTrapSoul:
        return actor && type(arg0()) == 0x3E && !Foreign(source(0x6C8AF0)) && !Foreign(holder(0x318)) &&
               !Foreign(holder(0x10D8)) && !Foreign(source(0x23C2D0));
    case tRemoveAll: {  // a non-actor reference; the target None or a non-actor reference
        const bool none = vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && !Read<uintptr_t>(args + 8));
        return type(self) == 0x3D && (none || type(arg0()) == 0x3D) && !Foreign(holder(0x318)) &&
               !Foreign(holder(0x10D8)) && !Foreign(holder(0xD10)) && !Foreign(holder(0x630)) && !Foreign(source(0x23C2D0));
    }
    case tFactionSelf: return type(self) == 0x0B;
    case tThird: {  // ThirdPersonState::Begin walks the player's 3D by name only while +0xA0 is null
        const uintptr_t cam = Read<uintptr_t>(g_exe + 0x30FD7F8), tps = cam ? Read<uintptr_t>(cam + 0x100) : 0;
        return tps && Read<uintptr_t>(tps + 0xA0);
    }
    case tFavor: return pc && AvClean(pc, 0x11, tAvCur);  // Speechcraft's cache clean (6B2230 rewrites a dirty one)
    case tBribe:
        return actor && pc && !perks(pc, 0x2E) && AvClean(self, 3, tAvCur) && AvClean(self, 0x11, tAvCur) && AvClean(pc, 0x11, tAvCur);
    case tRunning: return npc && !(Read<float>(self + 0x200) < 0.0f);  // equipped weight computed (006AB375)
    case tLockBroken: return pc && !perks(pc, 0x10);
    case tTeachWord: {  // no foreign WordLearned sink; every shout holding the word already in the player's base list
        const uintptr_t word = arg0(), dh = Read<uintptr_t>(g_exe + 0x20F6320);  // TESDataHandler
        const uintptr_t base = pc ? Read<uintptr_t>(pc + 0x40) : 0, sd = base ? Read<uintptr_t>(base + 0xA8) : 0;
        if (!word || !dh || Foreign(source(0x75C880))) return false;
        const uintptr_t shouts = Read<uintptr_t>(dh + 0xB38), known = sd ? Read<uintptr_t>(sd + 0x10) : 0;
        const uint32_t m = known ? Read<uint32_t>(sd + 0x20) : 0;
        for (uint32_t i = 0, c = shouts ? Read<uint32_t>(dh + 0xB48) : 0; i < c; ++i) {
            const uintptr_t sh = Read<uintptr_t>(shouts + i * 8);
            if (!sh || !reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(g_exe + 0x380F00)(sh, word)) continue;
            uint32_t j = 0;
            while (j < m && Read<uintptr_t>(known + j * 8) != sh) ++j;
            if (j == m) return false;  // AddShout 006C1740 would grow the base's shout array
        }
        return true;
    }
    case tUnlockWord: return arg0() && !Foreign(source(0x75C970)) && !Foreign(source(0x75C6A0));
    case tMessage: {  // a message box with a button condition queues (its conditions run on the player)
        if (!self) return false;
        if (!(Read<uint8_t>(self + 0x60) & 1)) return true;  // a notification: no buttons
        for (uintptr_t node = self + 0x50; node; node = Read<uintptr_t>(node + 8)) {
            const uintptr_t button = Read<uintptr_t>(node);
            if (!button) break;
            if (Read<uintptr_t>(button + 8)) return false;  // its TESCondition head
        }
        return true;
    }
    case tKill: {  // Kill, KillSilent: not bleeding out (lifeState 7) and no kill already pending (middleHigh +0x331)
        if (!actor || (Read<uint32_t>(self + 0xC8) & 0x1E00000) == 0xE00000) return false;
        const uintptr_t process = Read<uintptr_t>(self + 0xF8), mh = process ? Read<uintptr_t>(process + 8) : 0;
        return !mh || !Read<uint8_t>(mh + 0x331);
    }
    case tAshPile: {  // AttachAshPile: the base None (the default pile) or not a LeveledItem (no list walk, 009E7920)
        const bool none = vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && !Read<uintptr_t>(args + 8));
        const uintptr_t base = none ? 0 : arg0();
        return actor && n == 1 && (none || (base && type(base) != 0x35));
    }
    case tLock:  // Lock: abAsOwner false, task-queue mode (SetOpenState), no foreign TESLockChangedEvent sink
        return n == 2 && plain(self) && Read<uintptr_t>(args + 0x10) == 5 && !Read<uint64_t>(args + 0x18) && queues() &&
               !Foreign(holder(0x6E0));
    case tLockLevel: return n == 1 && plain(self) && !Foreign(holder(0x6E0));
    case tTrapHit:  // ProcessTrapHit: DoTrap (vt+0x2C0) is TESObjectREFR's empty 002E1E30, not Actor::DoTrap1 00677B70
        return self && Read<uintptr_t>(Read<uintptr_t>(self) + 0x2C0) == g_exe + 0x2E1E30;
    case tDependent: return plain(self) && type(arg0()) == 0x3D;  // no actor dependent: no ragdoll add (BA63C0)
    case tSelf3D: return plain(self) && get3D(self);
    case tArg03D: {
        const uintptr_t a = arg0();
        return plain(a) && get3D(a);
    }
    case tEditorLoc: {  // Actor: 006AB310 reads +0x140. A plain reference: 002ED660 on its parent cell +0x60
        if (actor) return true;
        const uintptr_t cell = type(self) == 0x3D ? Read<uintptr_t>(self + 0x60) : 0;
        if (!cell) return false;                              // the vt+0x4B8 path
        if (!(Read<uint8_t>(cell + 0x40) & 1)) return true;   // exterior: the position (pSelf covers a posted move)
        const uintptr_t ld = Read<uintptr_t>(cell + 0x130);   // interior: TESObjectCELL::GetLocation 002B5510
        return !ld || Read<uintptr_t>(ld + 0x160);
    }
    case tModReaction: {  // the reaction after the call is not 0, so 001EAA70 frees no entry
        const uintptr_t other = arg0();
        if (n != 2 || type(self) != 0x0B || type(other) != 0x0B || Read<uintptr_t>(args + 0x10) != 3) return false;
        int32_t r = Read<int32_t>(args + 0x18);
        for (uintptr_t node = self + 0x38; node; node = Read<uintptr_t>(node + 8)) {  // BSSimpleList at faction+0x30
            const uintptr_t item = Read<uintptr_t>(node);
            if (!item) break;
            if (Read<uintptr_t>(item) == other) { r += Read<int32_t>(item + 8); break; }
        }
        return r != 0;
    }
    case tSetReaction:  // the new reaction is not 0, so 001EA7D0 frees no entry
        return n == 2 && type(self) == 0x0B && type(arg0()) == 0x0B && Read<uintptr_t>(args + 0x10) == 3 &&
               Read<int32_t>(args + 0x18) != 0;
    case tKeywordData: {  // 00294F80 does not grow the array at +0xD0: an entry for the keyword, or the value 0
        const uintptr_t kw = arg0();
        if (n != 2 || type(self) != 0x68 || !kw || Read<uintptr_t>(args + 0x10) != 4) return false;
        if (Read<float>(args + 0x18) == 0.0f) return true;
        const uintptr_t d = Read<uintptr_t>(self + 0xD0);
        for (uint32_t i = 0, c = d ? Read<uint32_t>(self + 0xE0) : 0; i < c; ++i)
            if (Read<uintptr_t>(d + i * 0x10) == kw) return true;
        return false;
    }
    case tQuestSinks: return !Foreign(source(0x395280)) && !Foreign(source(0x3D8E00));  // ObjectiveState, QuestStatus
    case tWaitPos: return vt0 == 4 && Read<float>(args + 8) > 0.0f;  // a Float argument above 0
    case tSoundCat: return self && !(Read<uint8_t>(self + 0x38) & 1);  // not "mute when submerged" (main 0051C350)
    case tNotProj0: {  // Find*ReferenceOfType: the base not a Projectile (PROJ 0x33)
        const uintptr_t b = arg0();
        return b && type(b) != 0x33;  // PROJ (001B6C10 l.366)
    }
    case tCellOwner: {  // loadedData +0x130 with its encounter zone +0x160 set (it only goes from null to set)
        const uintptr_t ld = type(self) == 0x3C ? Read<uintptr_t>(self + 0x130) : 0;
        return ld && Read<uintptr_t>(ld + 0x160);
    }
    }
    return false;
}

// Pend's refusals (each fails safe: the call queues as in vanilla).
bool PendOk(uint16_t p, uintptr_t rbp) {
    const LONG e = g_epoch;
    const auto type = [e](int t) { return g_typeUntil[t] >= e; };
    if ((p & pKill && type(10)) || (p & pSpell && (type(0x5D) || type(0x5E))) || (p & pPerk && (type(0x58) || type(0x5F))) ||
        (p & pCombat && type(0x2A)) || (p & pKnock && type(0x0C)) || (p & pWeather && type(0x40)) ||
        (p & pModel && type(0x55)) || (p & pEffect && type(0x4E)) || (p & pQuest && g_postUntil[0] >= e) || (p & pFunctor && g_postUntil[1] >= e) ||
        (p & pTeleport && (!g_player || Read<uint8_t>(g_player + 0x68A))))  // the request's pending byte (00731331; 007304F0 tests it)
        return false;
    if ((p & pSelf && Pending(ObjectForm(Read<uintptr_t>(rbp - 0xC0)))) || (p & pPlayer && (!g_player || Pending(g_player))))
        return false;
    return !(p & pArg0 && Read<uintptr_t>(rbp - 0x60) && Read<uint32_t>(rbp - 0x50) &&
             Pending(ObjectForm(VarObject(Read<uintptr_t>(rbp - 0x60)))));
}

// At the tasklet call's callable test 0144E990 (IFunction slot 0x98, CanBeCalledFromTasklets), for every native or
// script function a tasklet calls. A PIN-marked native runs inline only in the section, while the update does not
// hold vm+0x9384 on another thread (an overlap also turns every PIN mark off for the session), and while its stack has
// no write pending; else it queues (the vanilla path). NativeCall records the writes.
bool Check(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    const bool r = reinterpret_cast<bool (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98))(fn);
    if (!g_ready || !r) return r;
    // ScriptFunction::CanBeCalledFromTasklets 014796D0 (mov al,1): a script function, whose natives are checked
    // one by one.
    if (Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98) == g_exe + 0x14796D0) return true;
    const KindSlot slot = KindOf(fn);
    const uint8_t kind = slot.kind;
    if (kind == kPureKind) return true;
    if (kind == kOther) return true;
    if (g_stopped) return false;  // a Stop (overlap, full ledger): PIN's marks are refused before Unmark clears them
    // The game's task posts run inline while 020130B8 is 0 (a data reload, 001B9AB0 l.79-479; exit, 00641C60 l.26):
    // then nothing runs inline here.
    if (!g_inSection || !Read<uint8_t>(g_exe + 0x20130B8)) return false;
    if (const int v = UpdateBeside()) {
        if (v == 1) InterlockedIncrement64(&g_frozen);
        else InterlockedIncrement64(&g_overlap), Stop("overlap: the VM update ran beside a tasklet call");
        return false;
    }
    if (kind == kNeutral)
        return !slot.test || TestOk(slot.test, rbp) || (InterlockedIncrement64(&g_refused[slot.test]), false);
    if (Ledger(stack, 0)) return InterlockedIncrement64(&g_ordered), false;
    if (slot.test && !TestOk(slot.test, rbp)) return InterlockedIncrement64(&g_refused[slot.test]), false;
    if (slot.pend && !PendOk(slot.pend, rbp)) return InterlockedIncrement64(&g_pended), false;
    if (slot.guard & kExtra) t_selfFn = fn, t_selfStack = stack, t_self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    return true;
}

// The call 0144E990 goes to Check through a stub that also passes the stack (rbx, AttemptCall's second parameter,
// kept from 0144E3A8) in rdx and AttemptCall's frame (rbp) in r8; the nop after the call keeps its 6 bytes.
bool InstallCheck() {
    static const uint8_t b0[8] = {0x48, 0x8B, 0x4C, 0x24, 0x50, 0x48, 0x8B, 0x01},  // 0144E988: rcx = fn, rax = vtable
        b[8] = {0xFF, 0x90, 0x98, 0x00, 0x00, 0x00, 0x84, 0xC0};                      // 0144E990: call [rax+0x98]
    uint8_t* sb = nullptr;
    if (memcmp(reinterpret_cast<void*>(g_exe + 0x144E988), b0, 8) || memcmp(reinterpret_cast<void*>(g_exe + 0x144E990), b, 8) ||
        !(sb = Stub()))
        return false;
    memcpy(sb, "\x48\x8B\xD3\x49\x89\xE8", 6);  // mov rdx,rbx; mov r8,rbp
    AbsJump(sb + 6, reinterpret_cast<uintptr_t>(&Check));
    uint8_t pb[8] = {0xE8, 0, 0, 0, 0, 0x90, 0x84, 0xC0};
    const int32_t rb = static_cast<int32_t>(reinterpret_cast<intptr_t>(sb) - static_cast<intptr_t>(g_exe + 0x144E995));
    memcpy(pb + 1, &rb, 4);
    Store8(0x144E990, pb);
    Own(g_exe + 0x144E990, 8);
    Line("overlap check and order ledger installed (0144E990)");
    return true;
}

// --- the mark recorder; WritersAB (measuring): the new marks flipped in one launch -----------------------------------
// While Install marks, a stub at 01446280's call of the IFunction's slot +0xA0 (01446483, call [rax+0xA0]; a call site
// only slot 25 uses, and it also sees SKSE's natives, whose own slot +0xA0 never reaches the game's 0143DBF0) records
// each IFunction marked: all go to g_kinds (the check), and with WritersAB kWriters and kRegister from kRegisterAB
// also to g_abFns. Then the game's
// bytes return and a thread stores those functions' callable byte +0x41 (read at 0144E990) every s seconds, logging
// writers=<0|1> qpc= time=. A store races one call's choice between inline and queued, both safe; slot 25 is never
// called again. The first arm is WritersABOnFirst's.
volatile uintptr_t g_setFn = 0;
HMODULE g_skseModule = nullptr;
// The IFunction's code is the game's or SKSE's, the code the audit read; another plugin's replacement is not marked.
bool Audited(uintptr_t fn) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(Read<uintptr_t>(fn)), &m);
    return m && (reinterpret_cast<uintptr_t>(m) == g_exe || m == g_skseModule);
}
uintptr_t g_abFns[64];
int g_abCount = 0;
volatile LONG g_writers = 1;
void SetWriters(LONG on) {
    if (g_stopped) on = 0;
    InterlockedExchange(&g_writers, on);
    for (int i = 0; i < g_abCount; ++i)
        *reinterpret_cast<volatile uint8_t*>(g_abFns[i] + 0x41) = static_cast<uint8_t>(on);
    if (on && g_stopped) Unmark();  // a stop during the stores above
}
DWORD WINAPI WritersLoop(void* s) {
    for (;;) {
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        SYSTEMTIME t;
        GetLocalTime(&t);
        Line("writers=%ld qpc=%lld time=%02u:%02u:%02u", g_writers, q.QuadPart, t.wHour, t.wMinute, t.wSecond);
        Sleep(static_cast<DWORD>(reinterpret_cast<uintptr_t>(s)) * 1000);
        SetWriters(!g_writers);
    }
}
// on: the stub in place (false when 01446483 is not the game's call or no stub page); else the game's bytes back. The
// 6-byte call spans two qwords; only Install's thread runs 01446280 while the stub is in, so two stores serve.
bool Capture(bool on) {
    static const uint8_t game[16] = {0x07, 0x00, 0x00, 0xFF, 0x90, 0xA0, 0x00, 0x00,   // 01446480: ..., call [rax+0xA0]
                                     0x00, 0xEB, 0x5E, 0x48, 0x8B, 0x05, 0x16, 0x3C};  // 01446488: ..., jmp, mov rax,[rip+]
    if (!on) return Store8(0x1446480, game), Store8(0x1446488, game + 8), true;
    uint8_t* s = nullptr;
    if (memcmp(reinterpret_cast<void*>(g_exe + 0x1446480), game, 16) || !(s = Stub())) return false;
    const uintptr_t at = reinterpret_cast<uintptr_t>(&g_setFn);
    memcpy(s, "\x49\xBB", 2);  // mov r11,&g_setFn (r11 is free at a call)
    memcpy(s + 2, &at, 8);
    memcpy(s + 10, "\x49\x89\x0B\xFF\xA0\xA0\x00\x00\x00", 9);  // mov [r11],rcx; jmp [rax+0xA0]
    uint8_t p[16];
    memcpy(p, game, 16);
    const int32_t r = static_cast<int32_t>(reinterpret_cast<intptr_t>(s) - static_cast<intptr_t>(g_exe + 0x1446488));
    p[3] = 0xE8;  // call stub; the callee returns to the nop at 01446488
    memcpy(p + 4, &r, 4);
    p[8] = 0x90;
    Store8(0x1446480, p);
    Store8(0x1446488, p + 8);
    return true;
}

// Runs once both the VM (SKSE's Papyrus callback) and kDataLoaded have been seen, on the thread of the later one.
void Install() {
    if (!g_vm || !g_dataLoaded || g_installed) return;
    g_installed = true;
    uintptr_t* vt = reinterpret_cast<uintptr_t*>(g_exe + 0x1AA0B48);  // VM vtable, ID 252631
    if (Read<uintptr_t>(g_vm) != reinterpret_cast<uintptr_t>(vt)) {
        Line("the script VM's vtable is not exe+1AA0B48: nothing installed");
        return;
    }
    const auto on = [](const char* k, int d) { return Ini(k, d) != 0; };
    // Papyrus Tweaks' bSpeedUpNativeCalls jumps from 0144E98D (AttemptCall's CanBeCalledFromTasklets call, 48 8B 01) to its check, which
    // passes any callable native past its exclusions: beside it a mark is a no-op or overrides them, and the overrides pace
    // self-paced loops past the VM's budget (job 1055). PT hooks at SKSEPluginLoad (PT main.cpp:56), before this runs.
    const bool pt = Read<uint8_t>(g_exe + 0x144E98D) == 0xE9;
    if (pt) Line("Papyrus Tweaks' native speed-up at 0144E98D: FastMode off, tasklet marks left to it");
    // FastMode: PIN's own fast mode, every Tasklet* switch; off beside Papyrus Tweaks' (one fast mode at a time).
    // Marks only with the recorder (Capture) and the overlap check (InstallCheck) in place.
    // Marks also need the section flag (RoundsJob in the job slot, swapped at load).
    const bool job = Read<uintptr_t>(g_exe + 0x2011A90) == reinterpret_cast<uintptr_t>(&RoundsJob);
    const bool asked = !pt && on("FastMode", 1), recorder = asked && job && g_callHooked && Capture(true),
               fast = recorder && InstallCheck();
    if (recorder && !fast) Capture(false);
    if (asked && !fast)
        Line("FastMode: off, no VM update job, call hook, mark recorder or overlap check (02011A90, 0144EAF2, 01446483 "
             "or 0144E988/0144E990 is not the game's, or no stub page)");
    const bool tasklets = fast && on("TaskletNatives", 1), registrations = fast && on("TaskletRegistrations", 1),
               actorReads = fast && on("TaskletActorReads", 1), latent = fast && on("TaskletLatent", 1),
               writers = fast && on("TaskletWriters", 1),
               cheapReads = fast && on("TaskletCheapReads", 1),
               parity = actorReads && on("TaskletParity", 1), audited = fast && on("TaskletAudited", 1),
               final = audited && actorReads && g_pushHooked,  // kFinal: the pending set
               rollover = on("Rollover", 1);  // parity needs the guard
    Line("FastMode=%d TaskletNatives=%d TaskletRegistrations=%d TaskletActorReads=%d TaskletLatent=%d "
         "TaskletWriters=%d TaskletCheapReads=%d TaskletParity=%d TaskletAudited=%d (rows with guards %d) Rollover=%d", fast,
         tasklets, registrations, actorReads, latent, writers, cheapReads, parity, audited, final, rollover);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_exe + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_exe)->e_lfanew);
    g_imageEnd = g_exe + nt->OptionalHeader.SizeOfImage;
    g_player = reinterpret_cast<uintptr_t (*)(uint32_t)>(g_exe + 0x1E01A0)(0x14);
    const bool noDumps = on("NoStackDumps", 1);
    if (noDumps) NoStackDumps();
    else Line("NoStackDumps=0: left");
    InstallErrorLevers(on("ErrorSkipFormat", 1), Ini("ErrorRepeatCap", 10));
    if (on("OffThreadLog", 1)) InstallOffThreadLog(Ini("LogQueueKB", 2048));
    else Line("OffThreadLog=0: left");
    if (const UINT cap = Ini("DumpStackCap", 500); !noDumps && cap) InstallDumpCap(cap);  // 0: the game's own dump
    using Mark = void (*)(uintptr_t, const char*, const char*, const char*, bool);  // 01446280, ID 104790
    const UINT ab = Ini("WritersAB", 0);
    // Two passes: the first records each row's function and kind with the row marked false (queued, the safe state;
    // kPure rows stay true), so the check knows every kind before the second pass marks a row callable.
    // abFrom: the rows WritersAB flips; guard: PIN's lock around the call (kPX, kPS)
    // A kOther row from kFinal only records its function's posts: marked as the game marks it (oVanilla: callable).
    const auto mark = [&](const auto& table, uint8_t kind, bool callable, size_t abFrom = SIZE_MAX, uint8_t guard = 0,
                          uint8_t test = 0, uint16_t pend = 0, uint8_t post = 0) {
        for (size_t i = 0; i < std::size(table); ++i) {
            g_setFn = 0;
            const bool on = kind == kOther && post ? callable && post & oVanilla : callable || kind == kPureKind;
            reinterpret_cast<Mark>(vt[25])(g_vm, table[i][0], "", table[i][1], on);
            if (g_setFn && !Audited(g_setFn)) {  // queued, as the first pass set it
                if (on) reinterpret_cast<Mark>(vt[25])(g_vm, table[i][0], "", table[i][1], false),
                    Line("mark: %s.%s is another plugin's code: it queues", table[i][0], table[i][1]);
                continue;
            }
            if (!callable && !g_setFn) Line("mark: %s.%s not found", table[i][0], table[i][1]);
            if (callable || !g_setFn || (kind == kOther && !post)) continue;  // kOther: kSerial, unmarked for good
            AddKind({g_setFn, kind, guard, test, static_cast<uint8_t>(post & ~oVanilla), pend});
            if (ab && i >= abFrom && g_abCount < static_cast<int>(std::size(g_abFns))) g_abFns[g_abCount++] = g_setFn;
        }
        if (callable) g_marks += static_cast<int>(std::size(table));
    };
    // kSerial also keeps SKSE's FormList.AddForms (callable from tasklets) off FormList.Find's tasklet (TaskletAudited).
    if (actorReads || audited) mark(kSerial, kOther, false), g_unmarks += static_cast<int>(std::size(kSerial));
    const auto each = [&](bool callable) {
        if (fast) mark(kPure, kPureKind, callable);
        if (tasklets) mark(kTasklet, kRead, callable);
        if (registrations) mark(kRegister, kNeutral, callable, kRegisterAB);
        if (latent) mark(kWaits, kNeutral, callable, SIZE_MAX, 0, tWaitPos), mark(kLatent, kNeutral, callable);
        if (writers) mark(kWriters, kWrite, callable, 0);
        if (cheapReads) mark(kCheapReads, kRead, callable);
        if (parity) mark(kParity, kRead, callable);
        if (audited)
            mark(kAuditReads, kRead, callable), mark(kAuditWrites, kWrite, callable), mark(kAuditWrites1b, kWrite, callable),
                mark(kLedgerReads, kRead, callable), mark(kLedgerWrites, kWrite, callable);
        if (audited && actorReads)
            mark(kLockWrites, kWrite, callable, SIZE_MAX, kPX), mark(kLockReads, kRead, callable, SIZE_MAX, kPS);
        if (final)
            for (const Row* r = std::begin(kFinal); r != std::end(kFinal); ++r) {
                const char* row[1][2] = {{r->script, r->name}};
                mark(row, r->kind, callable, SIZE_MAX, r->guard, r->test, r->pend, r->post);
            }
    };
    each(false);
    g_ready = fast;  // off: the call and push hooks pass straight through (no ledger lock, no pending set)
    each(true);
    if (fast) g_marks -= static_cast<int>(std::size(kPure));
    Line("tasklet natives marked=%d unmarked=%d", g_marks, g_unmarks);
    if (fast) Capture(false);
    if (ab && !fast) Line("WritersAB: skipped with FastMode off");
    if (ab && fast) {
        SetWriters(Ini("WritersABOnFirst", 0) ? 1 : 0);
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        Line("WritersAB=%u: %d functions flipped qpf=%lld", ab, g_abCount, f.QuadPart);
        const auto period = reinterpret_cast<void*>(static_cast<uintptr_t>(ab));
        if (const HANDLE t = CreateThread(nullptr, 0, &WritersLoop, period, 0, nullptr))
            CloseHandle(t);
    }
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_msPerTick = 1000.0 / static_cast<double>(f.QuadPart);
    uintptr_t prev = 0;
    g_update = reinterpret_cast<Update>(vt[4]);
    if (!rollover) Line("Rollover=0: slot 4 left as it is");
    else if (vt[4] != g_exe + 0x1444210) Line("rollover off: slot 4 is not the game's VM::Update (an earlier swap)");
    else Line("rollover: slot 4 %s", Swap(vt, 4, reinterpret_cast<void*>(&RolloverUpdate), prev)
                                         ? "swapped" : "changed while swapping, not swapped");
    if (const HANDLE t = CreateThread(nullptr, 0, &CountsLoop, nullptr, 0, nullptr)) CloseHandle(t);
}

bool OnVm(uintptr_t vm) {
    g_vm = vm;
    Install();
    return true;
}

struct Message { const char* sender; uint32_t type, dataLen; void* data; };
void OnMessage(Message* m) {
    if (m && m->type == 8) {  // kDataLoaded
        g_dataLoaded = true;
        Install();
    }
    if (m && (m->type == 3 || m->type == 7)) CheckOurs();  // kPostLoadGame, kNewGame
}
}  // namespace

extern "C" {
struct VersionData {
    uint32_t dataVersion, pluginVersion;
    char name[256], author[256], supportEmail[252];
    uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
__declspec(dllexport) VersionData SKSEPlugin_Version = {
    1, 8u << 16, "PapyrusImprovementsNG", "", "", 1, 0, {(1u << 24) | (6u << 16) | (1170u << 4)}, 0};

struct SKSEInterface {
    uint32_t skseVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t);
    uint32_t (*GetPluginHandle)();
};
struct PapyrusInterface { uint32_t version; bool (*Register)(bool (*)(uintptr_t)); };
struct MessagingInterface { uint32_t version; bool (*RegisterListener)(uint32_t, const char*, void (*)(Message*)); };

__declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(skse->QueryInterface), &g_skseModule);
    char path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&Line), &self);
    const DWORD n = GetModuleFileNameA(self, path, MAX_PATH);
    if (n > 4 && n < MAX_PATH - 8) {
        memcpy(g_dir, path, n);
        *(strrchr(g_dir, '\\') + 1) = 0;
        strcpy_s(path + n - 4, MAX_PATH - n + 4, ".log");
    }
    // The log goes to Documents\My Games\<game>\SKSE with SKSE's own log, the folder names as CommonLib's log_directory
    // gives them; beside the DLL when that folder is missing.
    wchar_t* docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &docs))) {
        wchar_t exe[MAX_PATH], log[MAX_PATH];
        const bool vr = GetModuleFileNameW(nullptr, exe, MAX_PATH) && wcsstr(exe, L"SkyrimVR.exe");
        const wchar_t* game = vr ? L"Skyrim VR"
                            : GetFileAttributesW(L"steam_api64.dll") == INVALID_FILE_ATTRIBUTES ? L"Skyrim Special Edition GOG"
                                                                                                 : L"Skyrim Special Edition";
        if (_snwprintf_s(log, _TRUNCATE, L"%s\\My Games\\%s\\SKSE\\PapyrusImprovementsNG.log", docs, game) > 0)
            g_log = CreateFileW(log, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    CoTaskMemFree(docs);
    if (g_log == INVALID_HANDLE_VALUE)
        g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (skse->runtimeVersion != SKSEPlugin_Version.compatibleVersions[0]) {
        Line("Papyrus Improvements NG 0.8.0: runtime %08X is not 1.6.1170, nothing installed", skse->runtimeVersion);
        return false;
    }
    Line("Papyrus Improvements NG 0.8.0 for Skyrim SE 1.6.1170");
    auto* pap = static_cast<PapyrusInterface*>(skse->QueryInterface(2));
    auto* msg = static_cast<MessagingInterface*>(skse->QueryInterface(5));
    if (!pap || !msg || !pap->Register(&OnVm) || !msg->RegisterListener(skse->GetPluginHandle(), "SKSE", &OnMessage)) {
        Line("SKSE's Papyrus or messaging interface is missing: nothing installed");
        return false;
    }
    // The VM update job: swapped here, before WinMain copies the job table slot into its job list, for the section
    // flag.
    auto* slot = reinterpret_cast<uintptr_t*>(g_exe + 0x2011A90);
    uintptr_t prev = 0;
    g_job = reinterpret_cast<Job>(g_exe + 0x6D2CD0);
    if (!Ini("FastMode", 1)) Line("FastMode=0: the VM update job, the native-call hook and the push hook stay the game's");
    else if (*slot != g_exe + 0x6D2CD0) Line("the job slot 02011A90 is not the game's VM update job: FastMode off");
    else if (!Swap(slot, 0, reinterpret_cast<void*>(&RoundsJob), prev)) Line("the job slot changed: FastMode off");
    if (Ini("FastMode", 1) && !(g_callHooked = HookNativeCall())) Line("0144EAF2 is not AttemptFunctionCall's native call: FastMode off");
    // The guarded rows' hook only when their switches are on: off, the game's code stays as it is.
    if (Ini("FastMode", 1) && Ini("TaskletAudited", 1) && Ini("TaskletActorReads", 1)) {
        g_pushHooked = CallSite(0x659699, "\x48\x8B\x01\x48\x8B\xD6\xFF\x50\x08", 9, "\x48\x8B\xD6", 3, reinterpret_cast<void*>(&Push));
        if (!g_pushHooked) Line("00659699 is not the game's task-queue push: the guarded rows off");
    }
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
