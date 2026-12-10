// The argument tests at the callable test (TestOk): what FastMode reads of a call's arguments and their objects
// before it lets a marked native run inline. Anything not positively identified queues (the vanilla path).
#include "Common.h"

namespace ws {
namespace {
// Arg 0 names an actor value of an actor self (not InventoryWeight 0x1F or DamageResist 0x27): the value, else -1.
int AvArg(uintptr_t args, uintptr_t self) {
    const char* name = Read<uintptr_t>(args) == 2 ? Read<const char*>(args + 8) : nullptr;  // a string Variable
    if (!name || !self || Read<uint8_t>(self + 0x1A) != 0x3E) return -1;
    const int av = reinterpret_cast<int (*)(const char*)>(Addr(aAvByName))(name);  // LookupActorValueByName, 0xA4: none
    return av < 0 || av >= 0xA4 || av == 0x1F || av == 0x27 ? -1 : av;
}
uint32_t AvFlags(int av) { return Read<uint32_t>(Read<uintptr_t>(Read<uintptr_t>(Addr(aAvInfo)) + 8 + av * 8) + 0x60); }
// The actor's cache entries for av are clean or absent, so the getters store nothing.
bool AvClean(uintptr_t self, int av, uint8_t t) {  // t: tAvCur, tAvMax or tAvPct
    const uintptr_t process = Read<uintptr_t>(self + g_ver->off.process);  // the actor's process, as 006B2230 reads it
    const uintptr_t caches = process ? Read<uintptr_t>(process + 0x50) : 0;
    if (!caches) return true;  // no caches: the getters compute and store nothing
    const uint32_t flags = AvFlags(av);
    const auto stale = [&](int bit, uintptr_t index, uintptr_t at) {  // index table, entry array at caches+at
        if (!(flags >> bit & 1)) return false;
        const int32_t i = Read<int32_t>(g_exe + index + av * 4);
        const uintptr_t entries = Read<uintptr_t>(caches + at);
        return i < 0 || !entries || Read<uint8_t>(entries + static_cast<uintptr_t>(i) * 8 + 4) != 0;
    };
    return !(t != tAvMax && stale(18, Rva(aAvIndexCur), 0x30)) && !(t != tAvCur && stale(19, Rva(aAvIndexMax), 0x48));
}

// A BSTEventSource (sinks: data +0, count +0x10; pending registrations +0x18, +0x28; its spinlock +0x48) with a sink
// beyond the engine's own (a vtable outside SkyrimSE.exe: SKSE plugins' sinks, which may assume the main thread).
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
}  // namespace

// A Variable holding an object (raw type an ObjectTypeInfo, not an array): its Object; else 0.
uintptr_t VarObject(uintptr_t var) {
    const uintptr_t t = Read<uintptr_t>(var);
    return t >= 16 && !(t & 1) ? Read<uintptr_t>(var + 8) : 0;
}
// A script object's form: a form's handle holds its form ID in the low 32 bits and 0 in the top 16 (GetObjectForHandle
// 009A20A0); TESDataHandler::GetForm 001E01A0 looks it up under the form map's read lock. 0 for anything else.
uintptr_t ObjectForm(uintptr_t object) {
    if (!object) return 0;
    const uint64_t h = Read<uint64_t>(object + 0x20);  // BSScript::Object handle
    return h >> 48 ? 0 : reinterpret_cast<uintptr_t (*)(uint32_t)>(Addr(aLookupForm))(static_cast<uint32_t>(h));
}
// The arguments come from AttemptFunctionCall's frame at the callable test (rbp as set at 0144E380): the self object at
// rbp-0xC0, the argument array (Variables of 0x10 bytes) at rbp-0x60 with its count at rbp-0x50, as 01461D00 reads
// them next. Anything not positively identified queues. The tests read ShouldUseTaskQueue 006D1EE0 (reads a mode, its own TLS and a mask; a tasklet
// may call it), a plain reference (as GetDistance's), Is3DLoaded's own test (00A2D550: Get3D, vfunc +0x380, non-null), the
// player's form ID 0x14, a bool Variable (type 5, value qword at +8, 009F8180), the owner types NPC_ 0x2B and FACT 0x0B.
bool TestOk(uint8_t t, uintptr_t rbp) {
    const auto queues = [] { return reinterpret_cast<bool (*)()>(Addr(aUseTaskQueue))(); };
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
    const auto holder = [](uint32_t at) { return reinterpret_cast<uintptr_t (*)()>(Addr(aEventHolder))() + at; };
    const auto source = [](uint32_t rva) { return reinterpret_cast<uintptr_t (*)()>(g_exe + rva)(); };
    // BGSEntryPoint 0068CE60: does the actor have a perk entry of this kind (reads; TESTS-2.md)
    const auto perks = [](uintptr_t a, uint8_t e) { return reinterpret_cast<bool (*)(uintptr_t, uint8_t)>(Addr(aPerkEntry))(a, e); };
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
    case tCombat: return npc && Read<uintptr_t>(self + g_ver->off.combat);  // StopCombat's own test (009EB256)
    case t3D: return actor && reinterpret_cast<uintptr_t (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(self) + 0x380))(self);
    case tTrue0: return vt0 == 5 && Read<uint64_t>(args + 8) != 0;
    case tNpc0: return type(arg0()) == 0x2B;
    case tFaction0: return type(arg0()) == 0x0B;
    case tAvSet: {  // no cache flag (bits 18, 19) and no update callback 0319A460[av]
        const int av = n == 2 ? AvArg(args, self) : -1;
        return av >= 0 && !(AvFlags(av) >> 18 & 3) && !Read<uintptr_t>(Addr(aAvDerived) + av * 8);
    }
    case tAlpha:  // an NPC (po3 Tweaks' first-person alpha fix, in some releases, walks the player's first-person 3D in
                  // Actor::SetAlpha 006C1AA5), no refraction extra (0015EBB0 on the list at +0x70), 0x36's cache clean
        return npc && !reinterpret_cast<uintptr_t (*)(uintptr_t)>(Addr(aRefraction))(self + 0x70) && AvClean(self, 0x36, tAvCur);
    case tOutfit: return type(self) == 0x2B && Read<uint32_t>(self + 0x14) >> 24 != 0xFF;  // not a temporary form
    case tShader: return type(self) == 0x55 && !Read<uintptr_t>(self + 0x160);  // no ambient sound (005CFB40)
    case tSky: {  // the Sky exists and has a current weather (+0x48), so SetWeather does not force one (0040E0C0)
        const uintptr_t sky = Read<uintptr_t>(Addr(aSky));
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
        const uintptr_t cell = Read<uintptr_t>(self + 0x60), ld = cell ? Read<uintptr_t>(cell + g_ver->off.cellLoaded) : 0;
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
        return actor && type(arg0()) == 0x3E && !Foreign(source(Rva(aSoulsTrapped))) && !Foreign(holder(0x318)) &&
               !Foreign(holder(0x10D8)) && !Foreign(source(Rva(aInventoryEvents)));
    case tRemoveAll: {  // a non-actor reference; the target None or a non-actor reference
        const bool none = vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && !Read<uintptr_t>(args + 8));
        return type(self) == 0x3D && (none || type(arg0()) == 0x3D) && !Foreign(holder(0x318)) &&
               !Foreign(holder(0x10D8)) && !Foreign(holder(0xD10)) && !Foreign(holder(0x630)) && !Foreign(source(Rva(aInventoryEvents)));
    }
    case tFactionSelf: return type(self) == 0x0B;
    case tThird: {  // ThirdPersonState::Begin walks the player's 3D by name only while +0xA0 is null
        const uintptr_t cam = Read<uintptr_t>(Addr(aCamera)), tps = cam ? Read<uintptr_t>(cam + 0x100) : 0;
        return tps && Read<uintptr_t>(tps + 0xA0);
    }
    case tFavor: return pc && AvClean(pc, 0x11, tAvCur);  // Speechcraft's cache clean (6B2230 rewrites a dirty one)
    case tBribe:
        return actor && pc && !perks(pc, 0x2E) && AvClean(self, 3, tAvCur) && AvClean(self, 0x11, tAvCur) && AvClean(pc, 0x11, tAvCur);
    case tRunning: return npc && !(Read<float>(self + g_ver->off.weight) < 0.0f);  // equipped weight computed (006AB375)
    case tLockBroken: return pc && !perks(pc, 0x10);
    case tTeachWord: {  // no foreign WordLearned sink; every shout holding the word already in the player's base list
        const uintptr_t word = arg0(), dh = Read<uintptr_t>(Addr(aDataHandler));  // TESDataHandler
        const uintptr_t base = pc ? Read<uintptr_t>(pc + 0x40) : 0, sd = base ? Read<uintptr_t>(base + 0xA8) : 0;
        if (!word || !dh || Foreign(source(Rva(aWordLearned)))) return false;
        const uintptr_t shouts = Read<uintptr_t>(dh + 0xB38), known = sd ? Read<uintptr_t>(sd + 0x10) : 0;
        const uint32_t m = known ? Read<uint32_t>(sd + 0x20) : 0;
        for (uint32_t i = 0, c = shouts ? Read<uint32_t>(dh + 0xB48) : 0; i < c; ++i) {
            const uintptr_t sh = Read<uintptr_t>(shouts + i * 8);
            if (!sh || !reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(Addr(aShoutHasWord))(sh, word)) continue;
            uint32_t j = 0;
            while (j < m && Read<uintptr_t>(known + j * 8) != sh) ++j;
            if (j == m) return false;  // AddShout 006C1740 would grow the base's shout array
        }
        return true;
    }
    case tUnlockWord: return arg0() && !Foreign(source(Rva(aWordUnlockA))) && !Foreign(source(Rva(aWordUnlockB)));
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
        if (!actor || (Read<uint32_t>(self + g_ver->off.lifeState) & 0x1E00000) == 0xE00000) return false;
        const uintptr_t process = Read<uintptr_t>(self + g_ver->off.process), mh = process ? Read<uintptr_t>(process + 8) : 0;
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
        return self && Read<uintptr_t>(Read<uintptr_t>(self) + 0x2C0) == Addr(aEmptyDoTrap);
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
        const uintptr_t ld = Read<uintptr_t>(cell + g_ver->off.cellLoaded);  // interior: TESObjectCELL::GetLocation 002B5510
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
    case tQuestSinks: return !Foreign(source(Rva(aObjectiveEvents))) && !Foreign(source(Rva(aQuestEvents)));  // ObjectiveState, QuestStatus
    case tWaitPos: return vt0 == 4 && Read<float>(args + 8) > 0.0f;  // a Float argument above 0
    case tSoundCat: return self && !(Read<uint8_t>(self + 0x38) & 1);  // not "mute when submerged" (main 0051C350)
    case tNotProj0: {  // Find*ReferenceOfType: the base not a Projectile (PROJ 0x33)
        const uintptr_t b = arg0();
        return b && type(b) != 0x33;  // PROJ (001B6C10 l.366)
    }
    case tCellOwner: {  // loadedData +0x130 with its encounter zone +0x160 set (it only goes from null to set)
        const uintptr_t ld = type(self) == 0x3C ? Read<uintptr_t>(self + g_ver->off.cellLoaded) : 0;
        return ld && Read<uintptr_t>(ld + 0x160);
    }
    }
    return false;
}

}  // namespace ws
