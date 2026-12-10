using Mutagen.Bethesda;
using Mutagen.Bethesda.Plugins;
using Mutagen.Bethesda.Plugins.Binary.Parameters;
using Mutagen.Bethesda.Skyrim;

// Writes ScriptLatencyFixNG_Tester.esp (ESL, master Skyrim.esm): a lesser power the player gets at start, whose menu
// starts or stops the latency test quest. usage: slft_writer <Skyrim.esm> <out esp>
if (args.Length != 2) { Console.Error.WriteLine("usage: slft_writer <Skyrim.esm> <out esp>"); return 2; }
var sky = SkyrimMod.CreateFromBinaryOverlay(args[0], SkyrimRelease.SkyrimSE);
var cache = sky.ToImmutableLinkCache();
var mod = new SkyrimMod(ModKey.FromFileName(Path.GetFileName(args[1])), SkyrimRelease.SkyrimSE);
uint next = 0x800;
FormKey Id() => new(mod.ModKey, next++);
FormKey S(uint id) => new(sky.ModKey, id);
var scriptFx = cache.Resolve<IMagicEffectGetter>(S(0x0ECEB5));  // a vanilla script-archetype effect, copied
if (scriptFx.Archetype.Type != MagicEffectArchetype.TypeEnum.Script) { Console.Error.WriteLine("vanilla mismatch: 0ECEB5"); return 2; }

ScriptObjectProperty O(string n, FormKey k, int alias = -1) =>
    new() { Name = n, Flags = ScriptProperty.Flag.Edited, Object = new FormLink<ISkyrimMajorRecordGetter>(k), Alias = (short)alias };
FormKey Global(string edid)
{
    var g = new GlobalShort(Id(), SkyrimRelease.SkyrimSE) { EditorID = edid, Data = 0 };
    mod.Globals.Add(g);
    return g.FormKey;
}
FormKey Msg(string edid, string text, params string[] buttons)
{
    var m = new Message(Id(), SkyrimRelease.SkyrimSE) { EditorID = edid, Description = text, Flags = Message.Flag.MessageBox };
    foreach (var b in buttons) m.MenuButtons.Add(new MessageButton { Text = b });
    mod.Messages.Add(m);
    return m.FormKey;
}

var log = Global("SLFT_Log");
var notify = Global("SLFT_Notify");
var test = new Quest(Id(), SkyrimRelease.SkyrimSE) { EditorID = "SLFT_TestQuest", Name = "Script Latency Test", Priority = 0 };
test.VirtualMachineAdapter = new QuestAdapter { Version = 5, ObjectFormat = 2, FileName = "",
    Scripts = { new ScriptEntry { Name = "SLFT_MainScript", Flags = ScriptEntry.Flag.Local,
        Properties = { O("SLFT_Log", log), O("SLFT_Notify", notify), O("Gold", S(0x00000F)) } } } };
mod.Quests.Add(test);
var start = Msg("SLFT_MsgStart", "Script Latency Fix NG test: times ten common game calls a script makes in a row, every frame, and reports the average every 3 seconds. Show the result how?",
    "Papyrus log", "Notification", "Both", "Cancel");
var stop = Msg("SLFT_MsgStop", "Stop the script latency test?", "Stop", "Cancel");

var fx = scriptFx.Duplicate(Id());
fx.EditorID = "SLFT_PowerEffect";
fx.Name = "Script Latency Test";
fx.Description = "Starts or stops the script latency test.";
fx.CastType = CastType.FireAndForget;
fx.TargetType = TargetType.Self;
fx.Flags = (fx.Flags | MagicEffect.Flag.HideInUI | MagicEffect.Flag.Painless | MagicEffect.Flag.NoDuration)
    & ~(MagicEffect.Flag.Hostile | MagicEffect.Flag.Detrimental);
fx.Conditions.Clear();
fx.VirtualMachineAdapter = new VirtualMachineAdapter { Version = 5, ObjectFormat = 2,
    Scripts = { new ScriptEntry { Name = "SLFT_PowerEffect", Flags = ScriptEntry.Flag.Local,
        Properties = { O("SLFT_TestQuest", test.FormKey), O("SLFT_Log", log), O("SLFT_Notify", notify),
            O("SLFT_MsgStart", start), O("SLFT_MsgStop", stop) } } } };
mod.MagicEffects.Add(fx);
var power = new Spell(Id(), SkyrimRelease.SkyrimSE) { EditorID = "SLFT_Power", Name = "Script Latency Test",
    Type = SpellType.LesserPower, CastType = CastType.FireAndForget, TargetType = TargetType.Self,
    Flags = SpellDataFlag.ManualCostCalc, EquipmentType = new FormLinkNullable<IEquipTypeGetter>(S(0x025BEE)),
    Effects = { new Effect { BaseEffect = new FormLinkNullable<IMagicEffectGetter>(fx.FormKey), Data = new EffectData() } } };
mod.Spells.Add(power);

// gives the power: a start-enabled quest whose player alias carries it
var setup = new Quest(Id(), SkyrimRelease.SkyrimSE) { EditorID = "SLFT_Setup", Priority = 0, Flags = Quest.Flag.StartGameEnabled, NextAliasID = 1 };
var alias = new QuestAlias { ID = 0, Type = QuestAlias.TypeEnum.Reference, Name = "Player",
    ForcedReference = new FormLinkNullable<IPlacedGetter>(S(0x000014)) };
alias.Spells.Add(new FormLink<ISpellGetter>(power.FormKey));
setup.Aliases.Add(alias);
mod.Quests.Add(setup);

mod.ModHeader.Flags |= SkyrimModHeader.HeaderFlag.Small;
mod.WriteToBinary(args[1], new BinaryWriteParameters { MastersListOrdering = new MastersListOrderingByLoadOrder(new[] { sky.ModKey }) });
var w = SkyrimMod.CreateFromBinaryOverlay(args[1], SkyrimRelease.SkyrimSE);
var ok = w.Quests.Count == 2 && w.Spells.Count == 1 && w.MagicEffects.Count == 1 && w.Messages.Count == 2 && w.Globals.Count == 2
    && w.ModHeader.Flags.HasFlag(SkyrimModHeader.HeaderFlag.Small)
    && w.ModHeader.MasterReferences.Select(m => m.Master.FileName.String).SequenceEqual(new[] { "Skyrim.esm" });
Console.WriteLine(ok ? $"wrote {args[1]}: 8 records, ESL, master Skyrim.esm" : "read-back failed");
return ok ? 0 : 1;
