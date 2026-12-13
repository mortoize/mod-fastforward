#ifndef FF_PREPARATION_POLICY_H
#define FF_PREPARATION_POLICY_H

#include "FFTravelPolicy.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace FFPreparation
{
enum class Gear : uint8_t { Normal, Heroic, PreRaid };
enum class Role : uint8_t { Damage, Tank, Heal };
enum Source : uint8_t { Normal = 1, Heroic = 2, Quest = 4, Craft = 8, Vendor = 16, AuxiliaryRelic = 32 };

inline uint32_t NormalizeLootReference(int32_t reference)
{
    // Native loot resolves signed references by magnitude. Widen before negation
    // so INT32_MIN remains a nonzero reference key without signed overflow.
    int64_t const wide = reference;
    return uint32_t(wide < 0 ? -wide : wide);
}

class MutationGuard
{
public:
    MutationGuard(std::unordered_set<uint32_t>& registry, uint32_t guid)
        : Registry(registry), Guid(guid), Inserted(Registry.insert(Guid).second) { }
    ~MutationGuard() { if (Inserted) Registry.erase(Guid); }
    MutationGuard(MutationGuard const&) = delete;
    MutationGuard& operator=(MutationGuard const&) = delete;
private:
    std::unordered_set<uint32_t>& Registry;
    uint32_t Guid;
    bool Inserted;
};

inline bool AllowsAutomaticRewards(std::unordered_set<uint32_t> const& registry, uint32_t guid)
{
    return !registry.contains(guid);
}

enum class PersistenceOutcome : uint8_t { Failed, Completed, CompletedDiagnosticWarning };
inline PersistenceOutcome ResolvePersistenceOutcome(bool commitAcknowledged, bool completedMarkerRead)
{
    // The marker is part of the character transaction. Its subsequent read is
    // diagnostic: a lost read response cannot undo the DB worker's commit ACK.
    if (!commitAcknowledged)
        return PersistenceOutcome::Failed;
    return completedMarkerRead ? PersistenceOutcome::Completed : PersistenceOutcome::CompletedDiagnosticWarning;
}

inline bool ShouldRefreshManagedBotStrategies(PersistenceOutcome outcome, bool hasAi, bool selfBot, bool randomBot)
{
    return outcome != PersistenceOutcome::Failed && hasAi && !selfBot && !randomBot;
}

inline bool NativeRuneforgeAvailable(uint8_t level, uint32_t enchantment)
{
    // Native trainer_spell acquisition levels: 53344 -> 3368 at70,
    // 62158 -> 3847 at72. Spell.dbc BaseLevel40 is not the trainer level.
    return enchantment == 3368 ? level >= 70 : enchantment == 3847 && level >= 72;
}

struct TalentStep { uint32_t Id; uint8_t Rank; };
struct PlannedItem { uint8_t Slot; uint32_t Entry; uint8_t Source; };
struct PlannedEnhancement { uint8_t Slot; uint8_t EnchantmentSlot; uint32_t Enchantment; uint32_t Gem; };
struct Blueprint
{
    uint8_t Version = 3;
    std::vector<TalentStep> Talents;
    std::vector<PlannedItem> Equipment;
    uint32_t ItemCap = 0;
    uint8_t SourceMask = 0;
    bool Riding = false;
    bool SkipDeathKnightIntro = false;
    bool Gems = false;
    bool Enchants = false;
    bool OptimizeStats = true;
    bool RequireStatCaps = false;
    uint32_t EnchantRankCap = 0;
    uint32_t GemQuality = 0;
    uint32_t GemItemLevel = 0;
    uint8_t EnemyLevel = 0;
    uint32_t HitTarget = 0;
    uint32_t ExpertiseTarget = 0;
    uint32_t DefenseTarget = 0;
    uint32_t ActualHit = 0;
    uint32_t ActualExpertise = 0;
    uint32_t ActualDefense = 0;
    std::vector<PlannedEnhancement> Enhancements;
    TravelPlan Travel;
    uint64_t Fingerprint = 0;
};

inline std::string EncodeBlueprint(Blueprint const& plan)
{
    std::ostringstream result;
    result << unsigned(plan.Version) << ' ' << plan.ItemCap << ' ' << unsigned(plan.SourceMask) << ' ' << plan.Riding << ' ' << plan.SkipDeathKnightIntro;
    if (plan.Version >= 2)
        result << ' ' << plan.Gems << ' ' << plan.Enchants << ' ' << plan.OptimizeStats << ' ' << plan.RequireStatCaps << ' ' << plan.EnchantRankCap << ' ' << plan.GemQuality << ' ' << plan.GemItemLevel << ' ' << unsigned(plan.EnemyLevel) << ' ' << plan.HitTarget << ' ' << plan.ExpertiseTarget << ' ' << plan.DefenseTarget << ' ' << plan.ActualHit << ' ' << plan.ActualExpertise << ' ' << plan.ActualDefense;
    result << ' ' << plan.Talents.size();
    for (auto const& talent : plan.Talents)
        result << ' ' << talent.Id << ' ' << unsigned(talent.Rank);
    result << ' ' << plan.Equipment.size();
    for (auto const& item : plan.Equipment)
        result << ' ' << unsigned(item.Slot) << ' ' << item.Entry << ' ' << unsigned(item.Source);
    if (plan.Version >= 2)
    {
        result << ' ' << plan.Enhancements.size();
        for (auto const& enhancement : plan.Enhancements)
            result << ' ' << unsigned(enhancement.Slot) << ' ' << unsigned(enhancement.EnchantmentSlot) << ' ' << enhancement.Enchantment << ' ' << enhancement.Gem;
    }
    if (plan.Version >= 3)
    {
        auto const& travel = plan.Travel;
        result << ' ' << unsigned(travel.Policy) << ' ' << travel.Mounts << ' ' << travel.Taxis << ' ' << travel.Relocate
            << ' ' << unsigned(travel.Race) << ' ' << unsigned(travel.City) << ' ' << travel.Spells.size();
        for (auto spell : travel.Spells)
            result << ' ' << spell;
        result << ' ' << travel.Nodes.size();
        for (auto node : travel.Nodes)
            result << ' ' << node;
    }
    result << ' ' << plan.Fingerprint;
    return result.str();
}

inline bool DecodeBlueprint(std::string const& text, Blueprint& plan)
{
    plan = Blueprint{};
    if (text.size() > 8192)
        return false;
    std::istringstream input(text);
    auto read = [&input](uint64_t maximum, uint64_t& value)
    {
        std::string token;
        if (!(input >> token))
            return false;
        auto const parsed = std::from_chars(token.data(),token.data() + token.size(),value);
        return parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size() && value <= maximum;
    };
    uint64_t version, cap, sources, riding, skip, count;
    if (!read(3,version) || !version || !read(1000,cap) || !cap || !read(31,sources) || !read(1,riding) || !read(1,skip))
        return false;
    plan.ItemCap = uint32_t(cap);
    plan.SourceMask = uint8_t(sources);
    plan.Riding = riding;
    plan.SkipDeathKnightIntro = skip;
    plan.Version = uint8_t(version);
    if (version >= 2)
    {
        uint64_t gems,enchants,optimize,required,enchantCap,gemQuality,gemLevel,enemy,hit,expertise,defense,actualHit,actualExpertise,actualDefense;
        if (!read(1,gems) || !read(1,enchants) || !read(1,optimize) || !read(1,required) || !read(450,enchantCap) || !read(4,gemQuality) || !read(80,gemLevel) || !read(83,enemy) || !read(100000,hit) || !read(100000,expertise) || !read(100000,defense) || !read(100000,actualHit) || !read(100000,actualExpertise) || !read(100000,actualDefense))
            return false;
        plan.Gems = gems; plan.Enchants = enchants; plan.OptimizeStats = optimize; plan.RequireStatCaps = required;
        plan.EnchantRankCap = uint32_t(enchantCap); plan.GemQuality = uint32_t(gemQuality); plan.GemItemLevel = uint32_t(gemLevel);
        plan.EnemyLevel = uint8_t(enemy); plan.HitTarget = uint32_t(hit); plan.ExpertiseTarget = uint32_t(expertise); plan.DefenseTarget = uint32_t(defense);
        plan.ActualHit = uint32_t(actualHit); plan.ActualExpertise = uint32_t(actualExpertise); plan.ActualDefense = uint32_t(actualDefense);
    }
    else
        plan.OptimizeStats = false;
    if (!read(71,count))
        return false;
    for (uint64_t i = 0; i < count; ++i)
    {
        uint64_t id, rank;
        if (!read(UINT32_MAX,id) || !id || !read(4,rank))
            return false;
        plan.Talents.push_back({uint32_t(id),uint8_t(rank)});
    }
    if (!read(17,count))
        return false;
    std::set<uint8_t> slots;
    for (uint64_t i = 0; i < count; ++i)
    {
        uint64_t slot, id, source;
        if (!read(18,slot) || slot == 3 || slot == 18 || !slots.insert(uint8_t(slot)).second || !read(UINT32_MAX,id) || !id || !read(63,source) || !source)
            return false;
        plan.Equipment.push_back({uint8_t(slot),uint32_t(id),uint8_t(source)});
    }
    if (version >= 2)
    {
        if (!read(80,count))
            return false;
        std::set<std::pair<uint8_t,uint8_t>> positions;
        for (uint64_t i = 0; i < count; ++i)
        {
            uint64_t slot,enchantmentSlot,id,gem;
            if (!read(18,slot) || !slots.contains(uint8_t(slot)) || !read(5,enchantmentSlot) || !positions.insert({uint8_t(slot),uint8_t(enchantmentSlot)}).second || !read(UINT32_MAX,id) || !id || !read(UINT32_MAX,gem))
                return false;
            plan.Enhancements.push_back({uint8_t(slot),uint8_t(enchantmentSlot),uint32_t(id),uint32_t(gem)});
        }
    }
    if (version >= 3)
    {
        uint64_t policy, mounts, taxis, relocate, race, city;
        if (!read(1,policy) || !read(1,mounts) || !read(1,taxis) || !read(1,relocate) ||
            !read(11,race) || (race && !PlayableRace(uint8_t(race))) || !read(4,city) || !read(16,count))
            return false;
        auto& travel = plan.Travel;
        travel.Policy = uint8_t(policy); travel.Mounts = mounts; travel.Taxis = taxis;
        travel.Relocate = relocate; travel.Race = uint8_t(race); travel.City = Capital(city);
        std::set<uint32_t> spells;
        for (uint64_t i = 0; i < count; ++i)
        {
            uint64_t spell;
            if (!read(UINT32_MAX,spell) || !spell || !spells.insert(uint32_t(spell)).second)
                return false;
            travel.Spells.push_back(uint32_t(spell));
        }
        if (!read(448,count))
            return false;
        std::set<uint32_t> nodes;
        for (uint64_t i = 0; i < count; ++i)
        {
            uint64_t node;
            if (!read(448,node) || !node || !nodes.insert(uint32_t(node)).second)
                return false;
            travel.Nodes.push_back(uint32_t(node));
        }
        if ((!policy && (mounts || taxis || relocate || race || city || !spells.empty() || !nodes.empty())) ||
            (!mounts && !spells.empty()) || (!taxis && !nodes.empty()) || (!relocate && city))
            return false;
    }
    if (!read(UINT64_MAX,plan.Fingerprint))
        return false;
    std::string trailing;
    return !(input >> trailing);
}

struct Spec
{
    uint8_t Class;
    char const* ClassName;
    char const* Name;
    Role CombatRole;
    uint8_t Template;
    uint8_t Legacy;
    bool Caster;
    bool DualWield;
};

inline std::vector<Spec> const& Specs()
{
    static std::vector<Spec> const specs =
    {
        {1,"warrior","arms",Role::Damage,0,1,false,false},
        {1,"warrior","fury",Role::Damage,1,2,false,true},
        {1,"warrior","protection",Role::Tank,2,3,false,false},
        {2,"paladin","holy",Role::Heal,0,4,true,false},
        {2,"paladin","protection",Role::Tank,1,5,false,false},
        {2,"paladin","retribution",Role::Damage,2,6,false,false},
        {3,"hunter","beast-mastery",Role::Damage,0,7,false,false},
        {3,"hunter","marksmanship",Role::Damage,1,8,false,false},
        {3,"hunter","survival",Role::Damage,2,9,false,false},
        {4,"rogue","assassination",Role::Damage,0,10,false,true},
        {4,"rogue","combat",Role::Damage,1,11,false,true},
        {4,"rogue","subtlety",Role::Damage,2,12,false,true},
        {5,"priest","discipline",Role::Heal,0,13,true,false},
        {5,"priest","holy",Role::Heal,1,14,true,false},
        {5,"priest","shadow",Role::Damage,2,15,true,false},
        {6,"death-knight","blood",Role::Tank,0,16,false,false},
        {6,"death-knight","frost",Role::Damage,1,17,false,true},
        {6,"death-knight","unholy",Role::Damage,2,18,false,false},
        {7,"shaman","elemental",Role::Damage,0,19,true,false},
        {7,"shaman","enhancement",Role::Damage,1,20,false,true},
        {7,"shaman","restoration",Role::Heal,2,21,true,false},
        {8,"mage","arcane",Role::Damage,0,22,true,false},
        {8,"mage","fire",Role::Damage,1,23,true,false},
        {8,"mage","frost",Role::Damage,2,24,true,false},
        {9,"warlock","affliction",Role::Damage,0,25,true,false},
        {9,"warlock","demonology",Role::Damage,1,26,true,false},
        {9,"warlock","destruction",Role::Damage,2,27,true,false},
        {11,"druid","balance",Role::Damage,0,28,true,false},
        {11,"druid","cat",Role::Damage,3,29,false,false},
        {11,"druid","bear",Role::Tank,1,99,false,false},
        {11,"druid","restoration",Role::Heal,2,30,true,false}
    };
    return specs;
}

inline char const* RoleName(Role role)
{
    return role == Role::Tank ? "tank" : role == Role::Heal ? "heal" : "dd";
}

inline char const* GearName(Gear gear)
{
    return gear == Gear::PreRaid ? "pre-raid" : gear == Gear::Heroic ? "heroic" : "normal";
}

inline bool UsesShield(Spec const& spec)
{
    return (spec.Class == 1 && spec.CombatRole == Role::Tank) ||
        (spec.Class == 2 && spec.CombatRole != Role::Damage) || (spec.Class == 7 && spec.Caster);
}

inline bool ValuesDefense(Spec const& spec)
{
    return spec.CombatRole == Role::Tank && spec.Class != 11;
}

inline bool ValuesParry(Spec const& spec)
{
    return spec.CombatRole == Role::Tank && (spec.Class == 1 || spec.Class == 2 || spec.Class == 6);
}

inline bool RequiresBodyArmorClass(uint32_t inventoryType)
{
    // Native InventoryType values: cloaks(16), jewelry and trinkets are shared
    // equipment; their cloth/misc subclass is not a class armor restriction.
    for (uint32_t type : {1u,3u,5u,6u,7u,8u,9u,10u,20u})
        if (type == inventoryType)
            return true;
    return false;
}

inline bool HasExplicitCraftOutput(uint32_t effect, uint32_t item)
{
    // Native SPELL_EFFECT_CREATE_ITEM and SPELL_EFFECT_CREATE_ITEM_2 carry the
    // actual created item. Random loot/discovery without an item is not proof.
    return item && (effect == 24 || effect == 157);
}

inline bool SourceMapAllowed(std::unordered_set<uint32_t> const& allowedMaps, uint32_t map)
{
    return allowedMaps.empty() || allowedMaps.contains(map);
}

inline bool CanTrainNativeDualWield(uint8_t classId, uint8_t level)
{
    return ((classId == 1 || classId == 3) && level >= 20) || (classId == 4 && level >= 10)
        || (classId == 6 && level >= 55);
}

inline bool TitanGripWeaponSubclass(uint32_t subclass)
{
    return subclass == 1 || subclass == 5 || subclass == 8; // two-hand axe/mace/sword
}

inline bool TalentPrerequisiteSatisfied(bool referencedTalentExists, uint32_t allocatedRanks, uint32_t requiredZeroBasedRank)
{
    // Match Player::LearnTalent: orphaned DependsOn IDs in3.3.5a DBC data do
    // not impose a prerequisite. Existing dependency rows still require ranks.
    return !referencedTalentExists || allocatedRanks > requiredZeroBasedRank;
}

inline double AttackPowerWeight(Spec const& spec, bool rangedOnly)
{
    if (spec.Caster || spec.CombatRole == Role::Heal || (rangedOnly && spec.Class != 3))
        return 0;
    return spec.CombatRole == Role::Tank ? .35 : 1;
}

inline double OffensiveProcWeight(Spec const& spec, bool enemyTarget)
{
    if (!enemyTarget || spec.CombatRole == Role::Heal)
        return 0;
    return spec.CombatRole == Role::Tank ? .05 : .25;
}

struct StatGoals
{
    uint8_t EnemyLevel;
    double HitPercent;
    double Expertise;
    double DefenseSkill;
};

inline StatGoals EncounterGoals(uint8_t level, uint8_t difference, Spec const& spec)
{
    difference = std::min<uint8_t>(difference,3);
    StatGoals goals{uint8_t(level + difference),0,0,0};
    if (spec.CombatRole != Role::Heal)
    {
        goals.HitPercent = spec.Caster ? (difference == 3 ? 17 : 4 + difference) : (difference == 3 ? 8 : 5 + difference * .5);
        if (!spec.Caster && spec.Class != 3)
            goals.Expertise = 20 + difference * 2;
    }
    if (ValuesDefense(spec))
        goals.DefenseSkill = level * 5 + 125 + difference * 5;
    return goals;
}

struct MetaRule { uint8_t Color; uint8_t Comparator; uint8_t CompareColor; uint32_t Value; };
inline bool MetaFits(std::array<uint32_t,4> const& colors, std::vector<MetaRule> const& rules)
{
    for (auto const& rule : rules)
    {
        if (!rule.Color || rule.Color > 4 || rule.CompareColor > 4)
            return false;
        if (rule.Comparator != 2 && rule.Comparator != 3 && rule.Comparator != 5)
            return false;
        uint32_t const actual = colors[rule.Color - 1];
        uint32_t const target = rule.CompareColor ? colors[rule.CompareColor - 1] : rule.Value;
        if ((rule.Comparator == 2 && !(actual < target)) || (rule.Comparator == 3 && !(actual > target)) || (rule.Comparator == 5 && actual < target))
            return false;
    }
    return true;
}

inline bool Number(std::string const& text, uint32_t& number)
{
    if (text.empty())
        return false;
    auto const result = std::from_chars(text.data(), text.data() + text.size(), number);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

inline uint32_t JobIdForLookup(std::string const& key)
{
    uint32_t id = 0;
    // MySQL CAST accepts a numeric prefix ("123-request" ->123). Request keys
    // may start with digits, but must never accidentally select another job ID.
    return Number(key,id) ? id : 0;
}

struct Request
{
    std::string Target;
    std::string RequestId;
    uint8_t Level = 0;
    Gear Equipment = Gear::Normal;
    Spec const* Specialization = nullptr;
    std::string Raid;
    bool Json = false;

    std::string Payload(uint32_t account, uint32_t guid) const
    {
        return std::to_string(account) + ":" + std::to_string(guid) + ":" +
            std::to_string(Level) + ":" + GearName(Equipment) + ":" +
            std::to_string(Specialization->Class) + ":" + Specialization->Name + ":" + Raid;
    }
};

inline bool Parse(std::string const& args, uint8_t actualClass, bool reserve, Request& result, std::string& error)
{
    result = Request{};
    error.clear();
    std::istringstream input(args);
    if (!(input >> result.Target))
    {
        error = "A character name (or account for reserve) is required.";
        return false;
    }
    std::map<std::string,std::string> options;
    std::string key, value;
    while (input >> key)
    {
        if (!key.starts_with("--") || !(input >> value) || value.starts_with("--") || !options.emplace(key, value).second)
        {
            error = "Options must be unique --name value pairs.";
            return false;
        }
    }
    std::set<std::string> const allowed = {"--level","--gear","--role","--spec","--class","--raid","--request-id","--format"};
    for (auto const& [option, unused] : options)
        if (!allowed.contains(option))
        {
            error = "Unknown option: " + option;
            return false;
        }
    uint32_t level = 0;
    if (!Number(options["--level"], level) || (level != 60 && level != 70 && level != 80))
    {
        error = "--level must be exactly 60, 70 or 80.";
        return false;
    }
    result.Level = uint8_t(level);
    auto const gear = options["--gear"];
    if (gear != "normal" && gear != "heroic" && gear != "pre-raid")
    {
        error = "--gear must be normal, heroic or pre-raid.";
        return false;
    }
    result.Equipment = gear == "normal" ? Gear::Normal : gear == "heroic" ? Gear::Heroic : Gear::PreRaid;
    if (level == 60 && result.Equipment == Gear::Heroic)
    {
        error = "Vanilla level 60 has no heroic dungeon profile.";
        return false;
    }
    auto const role = options["--role"];
    if (role != "dd" && role != "tank" && role != "heal")
    {
        error = "--role must be dd, tank or heal.";
        return false;
    }
    for (auto const& spec : Specs())
        if (spec.Name == options["--spec"] && RoleName(spec.CombatRole) == role &&
            (reserve ? spec.ClassName == options["--class"] : spec.Class == actualClass))
            result.Specialization = &spec;
    if (!result.Specialization)
    {
        error = "Class, role and spec do not match an enabled PvE talent template. Use ff specs.";
        return false;
    }
    if (!reserve && options.contains("--class") && result.Specialization->ClassName != options["--class"])
    {
        error = "--class does not match the existing character.";
        return false;
    }
    result.Raid = options["--raid"];
    std::string const expected = level == 80 ? "icc" : level == 70 ? "karazhan" : "molten-core";
    if (result.Equipment == Gear::PreRaid)
    {
        if (!result.Raid.empty() && result.Raid != expected)
        {
            error = "This level's pre-raid target is " + expected + ".";
            return false;
        }
        result.Raid = expected;
    }
    else if (!result.Raid.empty())
    {
        error = "--raid is only valid for pre-raid gear.";
        return false;
    }
    result.RequestId = options["--request-id"];
    bool const numericKey = !result.RequestId.empty() && std::all_of(result.RequestId.begin(),result.RequestId.end(),[](unsigned char ch) { return ch >= '0' && ch <= '9'; });
    if (result.RequestId.size() > 64 || numericKey || !std::all_of(result.RequestId.begin(), result.RequestId.end(), [](unsigned char ch)
        { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'; }))
    {
        error = "--request-id permits 1-64 ASCII letters, numbers, - and _; a purely numeric key is reserved for job IDs.";
        return false;
    }
    if (options.contains("--format") && options["--format"] != "json" && options["--format"] != "text")
    {
        error = "--format must be text or json.";
        return false;
    }
    result.Json = options["--format"] == "json";
    return true;
}

inline bool EligibleSource(uint8_t source, Gear gear)
{
    if (gear == Gear::Normal)
        return (source & Normal) != 0;
    if (gear == Gear::Heroic)
        return (source & Heroic) != 0;
    return source != 0;
}

inline bool CanAdvance(uint8_t current, uint8_t target)
{
    return target >= current;
}

// Auxiliary class-relic allowlist v1. Membership never replaces source proof:
// native dungeon sources or explicit quest/PvE-emblem provenance are required.
// This also prevents a Holy libram or a cat-only idol being selected for a tank.
inline bool RelicAllowed(Spec const& spec, uint32_t entry)
{
    std::vector<uint32_t> allowed;
    switch (spec.Legacy)
    {
        case 4: allowed = {22401,23201,24386,25644,28296,40705}; break;
        case 5: allowed = {22400,23203,27917,27949,27983,29388,31033,37574,38363,40707}; break;
        case 6: allowed = {23203,25644,27484,27949,27983,31033,37574,38362,40706}; break;
        case 16: allowed = {40714}; break;
        case 17: case 18: allowed = {39208,40822,40867,40875,40715}; break;
        case 19: allowed = {23199,24413,25645,28066,28248,29389,31031,37575,40708}; break;
        case 20: allowed = {22395,24413,25645,27815,27947,27984,31031,37575,40710}; break;
        case 21: allowed = {22345,23200,25645,27544,40709}; break;
        case 28: allowed = {23197,25643,27518,28064,31025,37573,38360,40712}; break;
        case 29: allowed = {22397,25643,25940,27989,27990,28064,28372,29390,32387,33509,37573,38365,40713}; break;
        case 30: allowed = {22398,25643,27886,40711}; break;
        case 99: allowed = {23198,25643,25940,27744,28064,32387,33509,37573,38295}; break;
        default: return false;
    }
    return std::find(allowed.begin(),allowed.end(),entry) != allowed.end();
}

inline bool CanCancel(std::string const& state)
{
    return state == "queued" || state == "reserved";
}
}
#endif
