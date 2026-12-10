// The argument tests at the callable test (TestOk): what FastMode reads of a call's arguments and their objects
// before it lets a marked native run inline. Anything not positively identified queues (the vanilla path).
#include "Common.h"

namespace ws {
namespace {
uint8_t Type(uintptr_t form) { return form ? Read<uint8_t>(form + 0x1A) : 0; }  // the form type; 0x3E an actor
bool Plain(uintptr_t form) { return Type(form) == 0x3D || Type(form) == 0x3E; }  // a reference or an actor
// Is3DLoaded's own test: Get3D (vfunc +0x380, reads its own TLS and the loaded data) is non-null.
bool Has3D(uintptr_t ref) { return ref && Call<uintptr_t>(Virtual(ref, 0x380), ref) != 0; }

// Arg 0 names an actor value of an actor self (not InventoryWeight 0x1F or DamageResist 0x27, computed on read): the
// value, else -1.
int AvArg(uintptr_t args, uintptr_t self) {
    const char* name = Read<uintptr_t>(args) == 2 ? Read<const char*>(args + 8) : nullptr;  // a string Variable
    if (!name || Type(self) != 0x3E) return -1;
    const int av = Call<int>(Addr(aAvByName), name);  // 0xA4: none
    return av < 0 || av >= 0xA4 || av == 0x1F || av == 0x27 ? -1 : av;
}
uint32_t AvFlags(int av) { return Read<uint32_t>(Read<uintptr_t>(Read<uintptr_t>(Addr(aAvInfo)) + 8 + av * 8) + 0x60); }
// The actor's cache entries for av are clean or absent, so the getters store nothing (they rewrite a dirty one).
bool AvClean(uintptr_t self, int av, uint8_t t) {  // t: tAvCur, tAvMax or tAvPct, the caches the getter reads
    const uintptr_t process = Read<uintptr_t>(self + g_ver->off.process);
    const uintptr_t caches = process ? Read<uintptr_t>(process + 0x50) : 0;
    if (!caches) return true;  // the getters compute and store nothing
    const uint32_t flags = AvFlags(av);
    const auto stale = [&](int bit, At index, uintptr_t at) {  // the cache's flag bit, index table and entry array
        if (!(flags >> bit & 1)) return false;
        const int32_t i = Read<int32_t>(Addr(index) + av * 4);
        const uintptr_t entries = Read<uintptr_t>(caches + at);
        return i < 0 || !entries || Read<uint8_t>(entries + static_cast<uintptr_t>(i) * 8 + 4) != 0;
    };
    return !(t != tAvMax && stale(18, aAvIndexCur, 0x30)) && !(t != tAvCur && stale(19, aAvIndexMax, 0x48));
}

// A BSTEventSource (sinks: data +0, count +0x10; pending registrations +0x18, +0x28; its spinlock +0x48) with a sink
// beyond the engine's own (a vtable outside the game image: SKSE plugins' sinks, which may assume the main thread).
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
// The event sources are statics built at startup: one behind its own getter, or one of ScriptEventSourceHolder's.
bool Sinks(At source) { return Foreign(Call<uintptr_t>(Addr(source))); }
bool HolderSinks(uint32_t at) { return Foreign(Call<uintptr_t>(Addr(aEventHolder)) + at); }
// The cell's loaded data is absent or has its encounter zone (+0x160, which only goes from null to set).
bool ZoneSet(uintptr_t cell) {
    const uintptr_t loaded = Read<uintptr_t>(cell + g_ver->off.cellLoaded);
    return !loaded || Read<uintptr_t>(loaded + 0x160);
}
}  // namespace

// A Variable holding an object (raw type an ObjectTypeInfo, not an array): its Object; else 0.
uintptr_t VarObject(uintptr_t var) {
    const uintptr_t t = Read<uintptr_t>(var);
    return t >= 16 && !(t & 1) ? Read<uintptr_t>(var + 8) : 0;
}
// A script object's form: a form's handle (+0x20) holds its form ID in the low 32 bits and 0 in the top 16; the
// lookup takes the form map's read lock. 0 for anything else.
uintptr_t ObjectForm(uintptr_t object) {
    const uint64_t handle = object ? Read<uint64_t>(object + 0x20) : ~0ull;
    return handle >> 48 ? 0 : Call<uintptr_t>(Addr(aLookupForm), static_cast<uint32_t>(handle));
}

// The arguments come from AttemptFunctionCall's frame at the callable test: the self object at rbp-0xC0, the argument
// array (Variables of 0x10 bytes: raw type, value) at rbp-0x60 with its count at rbp-0x50. Raw types: 2 string, 3
// int, 4 float, 5 bool. Form types: 0x0B faction, 0x2B NPC, 0x33 projectile, 0x35 leveled item, 0x3C cell, 0x3D
// reference, 0x3E actor, 0x4D quest, 0x55 effect shader, 0x68 location.
bool TestOk(uint8_t t, uintptr_t rbp) {
    const auto queues = [] { return Call<bool>(Addr(aUseTaskQueue)); };  // ShouldUseTaskQueue: a tasklet may call it
    if (t == tQueue) return queues();
    const uintptr_t args = Read<uintptr_t>(rbp - 0x60), pc = g_player;
    const uint32_t n = args ? Read<uint32_t>(rbp - 0x50) : 0;
    const uintptr_t self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    const uintptr_t vt0 = n ? Read<uintptr_t>(args) : 1;  // arg 0's raw type; 1: no argument
    const bool none0 = vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && !Read<uintptr_t>(args + 8));  // arg 0 is None
    const auto arg0 = [&] { return n ? ObjectForm(VarObject(args)) : 0; };  // a form lookup under the map's lock
    const auto av = [&](uint32_t count) { return n == count ? AvArg(args, self) : -1; };
    const auto perk = [](uintptr_t a, uint8_t entry) { return Call<bool>(Addr(aPerkEntry), a, entry); };  // has such a perk entry
    const bool actor = Type(self) == 0x3E, npc = actor && Read<uint32_t>(self + 0x14) != 0x14;  // not the player
    switch (t) {
    case tQueueSelf: return Plain(self) && queues();
    case tSelf: return Plain(self);
    case tArg0: return Plain(arg0());
    case tArg0OrNone: return none0 || Plain(arg0());  // None means the player
    case tNotPlayer: return npc;
    case tCombat: return npc && Read<uintptr_t>(self + g_ver->off.combat);  // StopCombat's own test
    case t3D: return actor && Has3D(self);
    case tSelf3D: return Plain(self) && Has3D(self);
    case tArg03D: {
        const uintptr_t a = arg0();
        return Plain(a) && Has3D(a);
    }
    case tTrue0: return vt0 == 5 && Read<uint64_t>(args + 8) != 0;
    case tFalse0: return vt0 == 5 && Read<uint64_t>(args + 8) == 0;
    case tWaitPos: return vt0 == 4 && Read<float>(args + 8) > 0.0f;
    case tNpc0: return Type(arg0()) == 0x2B;
    case tFaction0: return Type(arg0()) == 0x0B;
    case tFactionSelf: return Type(self) == 0x0B;
    case tDistance: return n == 1 && Plain(self) && Plain(arg0());
    case tDependent: return Plain(self) && Type(arg0()) == 0x3D;  // no actor dependent: no ragdoll add
    case tNotProj0: {  // Find*ReferenceOfType: the base not a projectile
        const uintptr_t base = arg0();
        return base && Type(base) != 0x33;
    }
    case tAvSet: {  // no cache flag (bits 18, 19) and no update callback
        const int a = av(2);
        return a >= 0 && !(AvFlags(a) >> 18 & 3) && !Read<uintptr_t>(Addr(aAvDerived) + a * 8);
    }
    case tAvCur:
    case tAvMax:
    case tAvPct: {  // one AV name argument; the actor's cache entry for it clean or absent
        const int a = av(1);
        return a >= 0 && AvClean(self, a, t);
    }
    case tAvBase: return av(1) >= 0;
    case tAvHealth: return actor && AvClean(self, 0x18, tAvCur);  // IsAllowedToFly reads Health's current value
    case tAlpha:  // an NPC (po3 Tweaks' first-person alpha fix, in some releases, walks the player's first-person 3D in
                  // Actor::SetAlpha), no refraction extra on the list at +0x70, AV 0x36's cache clean
        return npc && !Call<uintptr_t>(Addr(aRefraction), self + 0x70) && AvClean(self, 0x36, tAvCur);
    case tOutfit: return Type(self) == 0x2B && Read<uint32_t>(self + 0x14) >> 24 != 0xFF;  // not a temporary form
    case tShader: return Type(self) == 0x55 && !Read<uintptr_t>(self + 0x160);  // no ambient sound
    case tSky: {  // the Sky exists and has a current weather (+0x48), so SetWeather does not force one
        const uintptr_t sky = Read<uintptr_t>(Addr(aSky));
        return sky && Read<uintptr_t>(sky + 0x48);
    }
    case tCellOwner: {  // loaded data with its encounter zone set
        const uintptr_t loaded = Type(self) == 0x3C ? Read<uintptr_t>(self + g_ver->off.cellLoaded) : 0;
        return loaded && Read<uintptr_t>(loaded + 0x160);
    }
    case tRefCell: {  // the player (pTeleport covers its move), or a parent cell (+0x60) whose zone is set
        if (!Plain(self)) return false;
        if (self == pc) return true;
        const uintptr_t cell = Read<uintptr_t>(self + 0x60);
        return cell && ZoneSet(cell);
    }
    case tEditorLoc: {  // an actor reads its own field; a plain reference its parent cell
        if (actor) return true;
        const uintptr_t cell = Type(self) == 0x3D ? Read<uintptr_t>(self + 0x60) : 0;
        if (!cell) return false;
        return !(Read<uint8_t>(cell + 0x40) & 1) || ZoneSet(cell);  // exterior: the position (pSelf covers a posted move)
    }
    case tQuestClean:  // running, not stopping (flags +0xDC bits 0 and 7), no promote task +0x248
        return Type(self) == 0x4D && (Read<uint16_t>(self + 0xDC) & 0x81) == 1 && !Read<uintptr_t>(self + 0x248);
    case tHasSpell: {  // the player, or an NPC whose base has no leveled spells (no spell-cache build)
        if (!npc) return actor;
        const uintptr_t base = Read<uintptr_t>(self + 0x40), spells = Type(base) == 0x2B ? Read<uintptr_t>(base + 0xA8) : 0;
        return Type(base) == 0x2B && (!spells || !Read<uint32_t>(spells + 0x1C));
    }
    case tTrapSoul:
        return actor && Type(arg0()) == 0x3E && !Sinks(aSoulsTrapped) && !HolderSinks(0x318) && !HolderSinks(0x10D8) &&
               !Sinks(aInventoryEvents);
    case tRemoveAll:  // a non-actor reference; the target None or a non-actor reference
        return Type(self) == 0x3D && (none0 || Type(arg0()) == 0x3D) && !HolderSinks(0x318) && !HolderSinks(0x10D8) &&
               !HolderSinks(0xD10) && !HolderSinks(0x630) && !Sinks(aInventoryEvents);
    case tThird: {  // ThirdPersonState::Begin walks the player's 3D by name only while +0xA0 is null
        const uintptr_t camera = Read<uintptr_t>(Addr(aCamera)), third = camera ? Read<uintptr_t>(camera + 0x100) : 0;
        return third && Read<uintptr_t>(third + 0xA0);
    }
    case tFavor: return pc && AvClean(pc, 0x11, tAvCur);  // Speechcraft's cache clean
    case tBribe:
        return actor && pc && !perk(pc, 0x2E) && AvClean(self, 3, tAvCur) && AvClean(self, 0x11, tAvCur) && AvClean(pc, 0x11, tAvCur);
    case tRunning: return npc && !(Read<float>(self + g_ver->off.weight) < 0.0f);  // equipped weight computed
    case tLockBroken: return pc && !perk(pc, 0x10);
    case tTeachWord: {  // no foreign WordLearned sink; every shout holding the word already in the player's base list
        const uintptr_t word = arg0(), data = Read<uintptr_t>(Addr(aDataHandler));
        const uintptr_t base = pc ? Read<uintptr_t>(pc + 0x40) : 0, spells = base ? Read<uintptr_t>(base + 0xA8) : 0;
        if (!word || !data || Sinks(aWordLearned)) return false;
        const uintptr_t shouts = Read<uintptr_t>(data + 0xB38), known = spells ? Read<uintptr_t>(spells + 0x10) : 0;
        const uint32_t knownN = known ? Read<uint32_t>(spells + 0x20) : 0;
        for (uint32_t i = 0, c = shouts ? Read<uint32_t>(data + 0xB48) : 0; i < c; ++i) {
            const uintptr_t shout = Read<uintptr_t>(shouts + i * 8);
            if (!shout || !Call<uintptr_t>(Addr(aShoutHasWord), shout, word)) continue;
            uint32_t j = 0;
            while (j < knownN && Read<uintptr_t>(known + j * 8) != shout) ++j;
            if (j == knownN) return false;  // AddShout would grow the base's shout array
        }
        return true;
    }
    case tUnlockWord: return arg0() && !Sinks(aWordUnlockA) && !Sinks(aWordUnlockB);
    case tQuestSinks: return !Sinks(aObjectiveEvents) && !Sinks(aQuestEvents);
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
        const uintptr_t process = Read<uintptr_t>(self + g_ver->off.process), middle = process ? Read<uintptr_t>(process + 8) : 0;
        return !middle || !Read<uint8_t>(middle + 0x331);
    }
    case tAshPile: {  // AttachAshPile: the base None (the default pile) or not a leveled item (no list walk)
        const uintptr_t base = none0 ? 0 : arg0();
        return actor && n == 1 && (none0 || (base && Type(base) != 0x35));
    }
    case tLock:  // Lock: abAsOwner false, task-queue mode (SetOpenState), no foreign TESLockChangedEvent sink
        return n == 2 && Plain(self) && Read<uintptr_t>(args + 0x10) == 5 && !Read<uint64_t>(args + 0x18) && queues() &&
               !HolderSinks(0x6E0);
    case tLockLevel: return n == 1 && Plain(self) && !HolderSinks(0x6E0);
    case tTrapHit:  // ProcessTrapHit: DoTrap (vfunc +0x2C0) is TESObjectREFR's empty one, not an actor's
        return self && Virtual(self, 0x2C0) == Addr(aEmptyDoTrap);
    case tModReaction: {  // the reaction after the call is not 0, so no entry is freed
        const uintptr_t other = arg0();
        if (n != 2 || Type(self) != 0x0B || Type(other) != 0x0B || Read<uintptr_t>(args + 0x10) != 3) return false;
        int32_t reaction = Read<int32_t>(args + 0x18);
        for (uintptr_t node = self + 0x38; node; node = Read<uintptr_t>(node + 8)) {  // the list at faction+0x30
            const uintptr_t item = Read<uintptr_t>(node);
            if (!item) break;
            if (Read<uintptr_t>(item) == other) { reaction += Read<int32_t>(item + 8); break; }
        }
        return reaction != 0;
    }
    case tSetReaction:  // the new reaction is not 0, so no entry is freed
        return n == 2 && Type(self) == 0x0B && Type(arg0()) == 0x0B && Read<uintptr_t>(args + 0x10) == 3 &&
               Read<int32_t>(args + 0x18) != 0;
    case tKeywordData: {  // the array at +0xD0 does not grow: an entry for the keyword, or the value 0
        const uintptr_t keyword = arg0();
        if (n != 2 || Type(self) != 0x68 || !keyword || Read<uintptr_t>(args + 0x10) != 4) return false;
        if (Read<float>(args + 0x18) == 0.0f) return true;
        const uintptr_t data = Read<uintptr_t>(self + 0xD0);
        for (uint32_t i = 0, c = data ? Read<uint32_t>(self + 0xE0) : 0; i < c; ++i)
            if (Read<uintptr_t>(data + i * 0x10) == keyword) return true;
        return false;
    }
    case tSoundCat: return self && !(Read<uint8_t>(self + 0x38) & 1);  // not "mute when submerged"
    }
    return false;
}

}  // namespace ws
