// FastMode's argument tests (TestOk), run by the callable test (FastMode.cpp's Check) for a marked native whose row
// names one. A test passes only when the native, run now on the tasklet thread, cannot write a cache, grow an array,
// free an entry or reach another plugin's event sink. Anything not positively identified queues. "Av": actor value.
#include "Common.h"

namespace ws {
namespace {
uintptr_t Field(uintptr_t object, uint32_t at) { return object ? Read<uintptr_t>(object + at) : 0; }  // 0 for no object
uint8_t FormType(uintptr_t form) { return form ? Read<uint8_t>(form + 0x1A) : 0; }  // 0 for no form
bool IsOtherType(uintptr_t form, uint8_t type) { return form && FormType(form) != type; }
bool IsReference(uintptr_t form) { return FormType(form) == 0x3D || FormType(form) == 0x3E; }  // a reference or an actor
// Is3DLoaded's own test: Get3D (vfunc +0x380, which reads only its own TLS and the loaded data) is non-null.
bool Has3D(uintptr_t ref) { return ref && Call<uintptr_t>(Virtual(ref, 0x380), ref) != 0; }
bool IsReferenceWith3D(uintptr_t ref) { return IsReference(ref) && Has3D(ref); }

// Arg 0 names an actor value of the actor self: its index, else -1 (also for InventoryWeight 0x1F and DamageResist
// 0x27, which are computed on read).
int AvArg(uintptr_t args, uintptr_t self) {
    const char* name = Read<uintptr_t>(args) == 2 ? Read<const char*>(args + 8) : nullptr;  // a string Variable
    if (!name || FormType(self) != 0x3E) return -1;
    const int av = Call<int>(Addr(aAvByName), name);  // 0xA4: none
    return av < 0 || av >= 0xA4 || av == 0x1F || av == 0x27 ? -1 : av;
}
uint32_t AvFlags(int av) { return Read<uint32_t>(Read<uintptr_t>(Read<uintptr_t>(Addr(aAvInfo)) + 8 + av * 8) + 0x60); }
// The actor's cache entries for av are clean or absent, so the getters (tAvCur, tAvMax, tAvPct) store nothing.
bool AvCacheClean(uintptr_t self, int av, uint8_t test) {
    const uintptr_t caches = Field(Read<uintptr_t>(self + g_ver->off.process), 0x50);
    if (!caches) return true;  // no caches: the getters compute and store nothing
    const uint32_t flags = AvFlags(av);
    // One cache: its flag bit in the AV's flags, its index table and its entry array in caches.
    const auto stale = [&](int bit, At index, uintptr_t at) {
        if (!(flags >> bit & 1)) return false;
        const int32_t i = Read<int32_t>(Addr(index) + av * 4);
        const uintptr_t entries = Read<uintptr_t>(caches + at);
        return i < 0 || !entries || Read<uint8_t>(entries + static_cast<uintptr_t>(i) * 8 + 4) != 0;
    };
    return !(test != tAvMax && stale(18, aAvIndexCur, 0x30)) && !(test != tAvCur && stale(19, aAvIndexMax, 0x48));
}

// A BSTEventSource (sinks: data +0, count +0x10; pending registrations: data +0x18, count +0x28; its spin lock
// +0x48) has a sink beyond the engine's own: a vtable outside the game image, such as an SKSE plugin's sink, which
// may assume the main thread. A missing source counts as foreign.
bool HasForeignSink(uintptr_t source) {
    if (!source) return true;
    Lock(source + 0x48);
    bool foreign = false;
    for (uintptr_t list = 0; list <= 0x18 && !foreign; list += 0x18) {
        const uintptr_t data = Read<uintptr_t>(source + list);
        for (uint32_t i = 0, count = data ? Read<uint32_t>(source + list + 0x10) : 0; i < count && !foreign; ++i) {
            const uintptr_t sink = Read<uintptr_t>(data + i * 8);
            const uintptr_t vtable = sink ? Read<uintptr_t>(sink) : 0;
            foreign = vtable < g_exe || vtable >= g_imageEnd;
        }
    }
    Unlock(source + 0x48);
    return foreign;
}
// The event sources are statics built at startup: one behind its own getter, or one inside ScriptEventSourceHolder.
bool ForeignSinkAt(At getter) { return HasForeignSink(Call<uintptr_t>(Addr(getter))); }
bool ForeignHolderSink(uint32_t offset) { return HasForeignSink(Call<uintptr_t>(Addr(aEventHolder)) + offset); }
// The cell's loaded data is absent or has its encounter zone (+0x160, which only ever goes from null to set).
bool CellZoneSet(uintptr_t cell) {
    const uintptr_t loaded = Read<uintptr_t>(cell + g_ver->off.cellLoaded);
    return !loaded || Read<uintptr_t>(loaded + 0x160);
}
}  // namespace

// A Variable holding an object (raw type an ObjectTypeInfo pointer, not an array): its Object; else 0.
uintptr_t VarObject(uintptr_t var) {
    const uintptr_t type = Read<uintptr_t>(var);
    return type >= 16 && !(type & 1) ? Read<uintptr_t>(var + 8) : 0;
}
// A script object's form: a form's handle (+0x20) holds its form ID in the low 32 bits and 0 in the top 16; the
// lookup takes the form map's read lock. 0 for anything else.
uintptr_t ObjectForm(uintptr_t object) {
    const uint64_t handle = object ? Read<uint64_t>(object + 0x20) : ~0ull;
    return handle >> 48 ? 0 : Call<uintptr_t>(Addr(aLookupForm), static_cast<uint32_t>(handle));
}

// The arguments come from AttemptFunctionCall's frame at the callable test: the self object at rbp-0xC0, the
// argument array (Variables of 0x10 bytes: raw type, value) at rbp-0x60 with its count at rbp-0x50.
// Raw types: 2 string, 3 int, 4 float, 5 bool. Form types: 0x0B faction, 0x2B NPC, 0x33 projectile, 0x35 leveled
// item, 0x3C cell, 0x3D reference, 0x3E actor, 0x4D quest, 0x55 effect shader, 0x68 location.
bool TestOk(uint8_t test, uintptr_t rbp) {
    const auto usesTaskQueue = [] { return Call<bool>(Addr(aUseTaskQueue)); };  // ShouldUseTaskQueue: safe on a tasklet
    if (test == tQueue) return usesTaskQueue();
    const uintptr_t args = Read<uintptr_t>(rbp - 0x60), player = g_player;
    const uint32_t argCount = args ? Read<uint32_t>(rbp - 0x50) : 0;
    const uintptr_t self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    const uintptr_t arg0Type = argCount ? Read<uintptr_t>(args) : 1;  // 1: no argument
    const bool arg0None = arg0Type == 0 || (arg0Type >= 16 && !(arg0Type & 1) && !Read<uintptr_t>(args + 8));
    const auto arg0 = [&] { return argCount ? ObjectForm(VarObject(args)) : 0; };  // a form lookup, under the map's lock
    const auto avArg = [&](uint32_t count) { return argCount == count ? AvArg(args, self) : -1; };
    const auto hasPerkEntry = [](uintptr_t who, uint8_t entry) { return Call<bool>(Addr(aPerkEntry), who, entry); };
    const bool actor = FormType(self) == 0x3E;
    const bool nonPlayer = actor && Read<uint32_t>(self + 0x14) != 0x14;  // an actor that is not the player
    switch (test) {
    case tQueueSelf: return IsReference(self) && usesTaskQueue();
    case tSelf: return IsReference(self);
    case tArg0: return IsReference(arg0());
    case tArg0OrNone: return arg0None || IsReference(arg0());  // None means the player
    case tNotPlayer: return nonPlayer;
    case tCombat: return nonPlayer && Read<uintptr_t>(self + g_ver->off.combat);  // StopCombat's own test
    case t3D: return actor && Has3D(self);
    case tSelf3D: return IsReferenceWith3D(self);
    case tArg03D: return IsReferenceWith3D(arg0());
    case tTrue0: return arg0Type == 5 && Read<uint64_t>(args + 8) != 0;
    case tFalse0: return arg0Type == 5 && Read<uint64_t>(args + 8) == 0;
    case tWaitPos: return arg0Type == 4 && Read<float>(args + 8) > 0.0f;
    case tNpc0: return FormType(arg0()) == 0x2B;
    case tFaction0: return FormType(arg0()) == 0x0B;
    case tFactionSelf: return FormType(self) == 0x0B;
    case tDistance: return argCount == 1 && IsReference(self) && IsReference(arg0());
    case tDependent: return IsReference(self) && FormType(arg0()) == 0x3D;  // not an actor: no ragdoll add
    case tNotProj0: return IsOtherType(arg0(), 0x33);  // Find*ReferenceOfType: the base is not a projectile
    case tAvSet: {  // no cache flag (bits 18, 19) and no update callback
        const int av = avArg(2);
        return av >= 0 && !(AvFlags(av) >> 18 & 3) && !Read<uintptr_t>(Addr(aAvDerived) + av * 8);
    }
    case tAvCur:
    case tAvMax:
    case tAvPct: {  // one AV name argument; the actor's cache entry for it clean or absent
        const int av = avArg(1);
        return av >= 0 && AvCacheClean(self, av, test);
    }
    case tAvBase: return avArg(1) >= 0;
    case tAvHealth: return actor && AvCacheClean(self, 0x18, tAvCur);  // IsAllowedToFly reads Health's current value
    case tAlpha:  // an NPC (some po3 Tweaks releases walk the player's first-person 3D in Actor::SetAlpha), no
                  // refraction extra on the list at +0x70, and AV 0x36's cache clean
        return nonPlayer && !Call<uintptr_t>(Addr(aRefraction), self + 0x70) && AvCacheClean(self, 0x36, tAvCur);
    case tOutfit: return FormType(self) == 0x2B && Read<uint32_t>(self + 0x14) >> 24 != 0xFF;  // not a temporary form
    case tShader: return FormType(self) == 0x55 && !Read<uintptr_t>(self + 0x160);  // no ambient sound
    case tSky: return Field(Read<uintptr_t>(Addr(aSky)), 0x48) != 0;  // a current weather, so SetWeather forces none
    case tCellOwner:  // a cell whose loaded data has its encounter zone
        return FormType(self) == 0x3C && Field(Read<uintptr_t>(self + g_ver->off.cellLoaded), 0x160);
    case tRefCell: {  // the player (pTeleport covers its move), or a parent cell (+0x60) whose zone is set
        if (!IsReference(self)) return false;
        if (self == player) return true;
        const uintptr_t cell = Read<uintptr_t>(self + 0x60);
        return cell && CellZoneSet(cell);
    }
    case tEditorLoc: {  // an actor reads its own field; a plain reference its parent cell
        if (actor) return true;
        const uintptr_t cell = FormType(self) == 0x3D ? Read<uintptr_t>(self + 0x60) : 0;
        if (!cell) return false;
        return !(Read<uint8_t>(cell + 0x40) & 1) || CellZoneSet(cell);  // exterior: the position (pSelf covers a posted move)
    }
    case tQuestClean:  // running, not stopping (flags +0xDC bits 0 and 7), no promote task (+0x248)
        return FormType(self) == 0x4D && (Read<uint16_t>(self + 0xDC) & 0x81) == 1 && !Read<uintptr_t>(self + 0x248);
    case tHasSpell: {  // the player, or an NPC whose base has no leveled spells (no spell-cache build)
        if (!nonPlayer) return actor;
        const uintptr_t base = Read<uintptr_t>(self + 0x40);
        const uintptr_t spells = FormType(base) == 0x2B ? Read<uintptr_t>(base + 0xA8) : 0;
        return FormType(base) == 0x2B && (!spells || !Read<uint32_t>(spells + 0x1C));
    }
    case tTrapSoul:
        return actor && FormType(arg0()) == 0x3E && !ForeignSinkAt(aSoulsTrapped) && !ForeignHolderSink(0x318) &&
               !ForeignHolderSink(0x10D8) && !ForeignSinkAt(aInventoryEvents);
    case tRemoveAll:  // a non-actor reference; the target None or a non-actor reference
        return FormType(self) == 0x3D && (arg0None || FormType(arg0()) == 0x3D) && !ForeignHolderSink(0x318) &&
               !ForeignHolderSink(0x10D8) && !ForeignHolderSink(0xD10) && !ForeignHolderSink(0x630) && !ForeignSinkAt(aInventoryEvents);
    case tThird:  // ThirdPersonState::Begin (the camera's +0x100) walks the player's 3D by name only while its +0xA0 is null
        return Field(Field(Read<uintptr_t>(Addr(aCamera)), 0x100), 0xA0) != 0;
    case tFavor: return player && AvCacheClean(player, 0x11, tAvCur);  // Speechcraft's cache clean
    case tBribe:
        return actor && player && !hasPerkEntry(player, 0x2E) && AvCacheClean(self, 3, tAvCur) &&
               AvCacheClean(self, 0x11, tAvCur) && AvCacheClean(player, 0x11, tAvCur);
    case tRunning: return nonPlayer && !(Read<float>(self + g_ver->off.weight) < 0.0f);  // equipped weight computed
    case tLockBroken: return player && !hasPerkEntry(player, 0x10);
    case tTeachWord: {  // no foreign WordLearned sink; every shout holding the word already in the player's base list
        const uintptr_t word = arg0(), data = Read<uintptr_t>(Addr(aDataHandler));
        const uintptr_t spells = Field(Field(player, 0x40), 0xA8);
        if (!word || !data || ForeignSinkAt(aWordLearned)) return false;
        const uintptr_t shouts = Read<uintptr_t>(data + 0xB38), known = Field(spells, 0x10);
        const uint32_t knownCount = known ? Read<uint32_t>(spells + 0x20) : 0;
        for (uint32_t i = 0, count = shouts ? Read<uint32_t>(data + 0xB48) : 0; i < count; ++i) {
            const uintptr_t shout = Read<uintptr_t>(shouts + i * 8);
            if (!shout || !Call<uintptr_t>(Addr(aShoutHasWord), shout, word)) continue;
            uint32_t j = 0;
            while (j < knownCount && Read<uintptr_t>(known + j * 8) != shout) ++j;
            if (j == knownCount) return false;  // AddShout would grow the base's shout array
        }
        return true;
    }
    case tUnlockWord: return arg0() && !ForeignSinkAt(aWordUnlockA) && !ForeignSinkAt(aWordUnlockB);
    case tQuestSinks: return !ForeignSinkAt(aObjectiveEvents) && !ForeignSinkAt(aQuestEvents);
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
    case tKill: {  // Kill, KillSilent: not bleeding out (life state 7) and no kill already pending (middleHigh +0x331)
        if (!actor || (Read<uint32_t>(self + g_ver->off.lifeState) & 0x1E00000) == 0xE00000) return false;
        const uintptr_t middle = Field(Read<uintptr_t>(self + g_ver->off.process), 8);
        return !middle || !Read<uint8_t>(middle + 0x331);
    }
    case tAshPile:  // AttachAshPile: the base None (the default pile) or not a leveled item (no list walk)
        return actor && argCount == 1 && (arg0None || IsOtherType(arg0(), 0x35));
    case tLock:  // Lock: abAsOwner false, task-queue mode (SetOpenState), no foreign TESLockChangedEvent sink
        return argCount == 2 && IsReference(self) && Read<uintptr_t>(args + 0x10) == 5 && !Read<uint64_t>(args + 0x18) &&
               usesTaskQueue() && !ForeignHolderSink(0x6E0);
    case tLockLevel: return argCount == 1 && IsReference(self) && !ForeignHolderSink(0x6E0);
    case tTrapHit:  // ProcessTrapHit: DoTrap (vfunc +0x2C0) is TESObjectREFR's empty one, not an actor's
        return self && Virtual(self, 0x2C0) == Addr(aEmptyDoTrap);
    case tModReaction: {  // the reaction after the call is not 0, so no entry is freed
        const uintptr_t other = arg0();
        if (argCount != 2 || FormType(self) != 0x0B || FormType(other) != 0x0B || Read<uintptr_t>(args + 0x10) != 3)
            return false;
        int32_t reaction = Read<int32_t>(args + 0x18);
        for (uintptr_t node = self + 0x38; node; node = Read<uintptr_t>(node + 8)) {  // the list at faction+0x30
            const uintptr_t item = Read<uintptr_t>(node);
            if (!item) break;
            if (Read<uintptr_t>(item) == other) { reaction += Read<int32_t>(item + 8); break; }
        }
        return reaction != 0;
    }
    case tSetReaction:  // the new reaction is not 0, so no entry is freed
        return argCount == 2 && FormType(self) == 0x0B && FormType(arg0()) == 0x0B && Read<uintptr_t>(args + 0x10) == 3 &&
               Read<int32_t>(args + 0x18) != 0;
    case tKeywordData: {  // the array at +0xD0 does not grow: an entry for the keyword exists, or the value is 0
        const uintptr_t keyword = arg0();
        if (argCount != 2 || FormType(self) != 0x68 || !keyword || Read<uintptr_t>(args + 0x10) != 4) return false;
        if (Read<float>(args + 0x18) == 0.0f) return true;
        const uintptr_t data = Read<uintptr_t>(self + 0xD0);
        for (uint32_t i = 0, count = data ? Read<uint32_t>(self + 0xE0) : 0; i < count; ++i)
            if (Read<uintptr_t>(data + i * 0x10) == keyword) return true;
        return false;
    }
    case tSoundCat: return self && !(Read<uint8_t>(self + 0x38) & 1);  // not "mute when submerged"
    }
    return false;
}

}  // namespace ws
