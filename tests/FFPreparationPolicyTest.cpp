#include "FFPreparationPolicy.h"
#include <gtest/gtest.h>

#include <limits>

using namespace FFPreparation;

TEST(FFPreparationPolicy, SignedLootReferenceMagnitudePreservesReferenceRoutingAndHandlesIntegerMinimum)
{
    // The native row (31311, Item5, Reference-34377) references token table34377.
    // A nonzero normalized key selects reference expansion, never direct Item5.
    uint32_t const negativeKey = NormalizeLootReference(-34377);
    uint32_t const positiveKey = NormalizeLootReference(34377);
    EXPECT_EQ(negativeKey, 34377u);
    EXPECT_EQ(positiveKey, 34377u);
    EXPECT_EQ(negativeKey, positiveKey);
    EXPECT_NE(negativeKey, 0u);
    EXPECT_EQ(NormalizeLootReference(0), 0u); // Zero alone retains direct-item meaning.
    EXPECT_EQ(NormalizeLootReference(-1), 1u);
    EXPECT_EQ(NormalizeLootReference(1), 1u);
    EXPECT_EQ(NormalizeLootReference(std::numeric_limits<int32_t>::min()), 2147483648u);
    EXPECT_EQ(NormalizeLootReference(std::numeric_limits<int32_t>::max()), 2147483647u);
}

TEST(FFPreparationPolicy, SuccessfulCommitSurvivesDiagnosticReadFailure)
{
    std::unordered_set<uint32_t> mutating;
    EXPECT_TRUE(AllowsAutomaticRewards(mutating,42));
    {
        MutationGuard guard(mutating,42);
        EXPECT_FALSE(AllowsAutomaticRewards(mutating,42));
        EXPECT_TRUE(AllowsAutomaticRewards(mutating,43));
        {
            MutationGuard nested(mutating,42);
            EXPECT_FALSE(AllowsAutomaticRewards(mutating,42));
        }
        EXPECT_FALSE(AllowsAutomaticRewards(mutating,42));
        EXPECT_EQ(ResolvePersistenceOutcome(true,false),PersistenceOutcome::CompletedDiagnosticWarning);
        EXPECT_EQ(ResolvePersistenceOutcome(true,true),PersistenceOutcome::Completed);
    }
    EXPECT_TRUE(AllowsAutomaticRewards(mutating,42));
    EXPECT_TRUE(mutating.empty());
}

TEST(FFPreparationPolicy, StaleCompletionReadCannotOverrideFailedCommit)
{
    std::unordered_set<uint32_t> mutating{43};
    auto rollback = [&mutating]()
    {
        MutationGuard guard(mutating,42);
        EXPECT_FALSE(AllowsAutomaticRewards(mutating,42));
        return ResolvePersistenceOutcome(false,true);
    };
    EXPECT_EQ(rollback(),PersistenceOutcome::Failed);
    EXPECT_TRUE(AllowsAutomaticRewards(mutating,42));
    EXPECT_FALSE(AllowsAutomaticRewards(mutating,43));
    EXPECT_EQ(ResolvePersistenceOutcome(false,false),PersistenceOutcome::Failed);
}

TEST(FFPreparationPolicy, DeathKnightRuneforgesRespectNativeTrainerLevels)
{
    EXPECT_FALSE(NativeRuneforgeAvailable(60,3368));
    EXPECT_TRUE(NativeRuneforgeAvailable(70,3368));
    EXPECT_FALSE(NativeRuneforgeAvailable(70,3847));
    EXPECT_FALSE(NativeRuneforgeAvailable(71,3847));
    EXPECT_TRUE(NativeRuneforgeAvailable(72,3847));
    EXPECT_TRUE(NativeRuneforgeAvailable(80,3847));
    EXPECT_FALSE(NativeRuneforgeAvailable(80,999999));
}

TEST(FFPreparationPolicy, NumericPrefixRequestKeyCannotSelectAnotherJobId)
{
    EXPECT_EQ(JobIdForLookup("123-request"),0);
    EXPECT_EQ(JobIdForLookup("123abc"),0);
    EXPECT_EQ(JobIdForLookup("20261211-icc"),0);
    EXPECT_EQ(JobIdForLookup("qa-pal-001"),0);
    EXPECT_EQ(JobIdForLookup("4294967296"),0);
    EXPECT_EQ(JobIdForLookup("123"),123);
    EXPECT_EQ(JobIdForLookup("000123"),123);
    EXPECT_EQ(JobIdForLookup(""),0);
}

TEST(FFPreparationPolicy, ManagedBotStrategiesRefreshOnlyAfterCommitAcknowledgement)
{
    EXPECT_TRUE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::Completed,true,false,false));
    EXPECT_TRUE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::CompletedDiagnosticWarning,true,false,false));
    EXPECT_FALSE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::Failed,true,false,false));
    EXPECT_FALSE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::Completed,false,false,false));
    EXPECT_FALSE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::Completed,true,true,false));
    EXPECT_FALSE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::Completed,true,false,true));
    EXPECT_FALSE(ShouldRefreshManagedBotStrategies(PersistenceOutcome::Failed,false,true,true));
}

namespace
{
bool ParsePaladin(std::string const& args, Request& result, std::string& error)
{
    return Parse("Testpal " + args,2,false,result,error);
}
}

TEST(FFPreparationPolicy, AcceptsLevel80IccProtection)
{
    Request request;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 80 --gear pre-raid --role tank --spec protection",request,error)) << error;
    EXPECT_EQ(request.Level,80);
    EXPECT_EQ(request.Raid,"icc");
    EXPECT_EQ(request.Specialization->Template,1);
    EXPECT_EQ(request.Specialization->CombatRole,Role::Tank);
}

TEST(FFPreparationPolicy, RejectsHeroicAt60WithoutFallback)
{
    Request request;
    std::string error;
    EXPECT_FALSE(ParsePaladin("--level 60 --gear heroic --role tank --spec protection",request,error));
    EXPECT_NE(error.find("no heroic"),std::string::npos);
}

TEST(FFPreparationPolicy, SeparatesNormalHeroicAndPreRaidSources)
{
    EXPECT_TRUE(EligibleSource(Normal,Gear::Normal));
    EXPECT_FALSE(EligibleSource(Heroic,Gear::Normal));
    EXPECT_FALSE(EligibleSource(Normal,Gear::Heroic));
    EXPECT_TRUE(EligibleSource(Heroic,Gear::Heroic));
    EXPECT_FALSE(EligibleSource(Vendor,Gear::Normal));
    EXPECT_FALSE(EligibleSource(Craft,Gear::Heroic));
    EXPECT_TRUE(EligibleSource(Craft|Quest|Vendor,Gear::PreRaid));
    EXPECT_FALSE(EligibleSource(0,Gear::PreRaid));
}

TEST(FFPreparationPolicy, HolyPaladinCannotSelectTankRole)
{
    Request request;
    std::string error;
    EXPECT_FALSE(ParsePaladin("--level 80 --gear normal --role tank --spec holy",request,error));
    EXPECT_TRUE(ParsePaladin("--level 80 --gear normal --role heal --spec holy",request,error));
    ASSERT_NE(request.Specialization,nullptr);
    EXPECT_EQ(request.Specialization->Legacy,4);
    EXPECT_TRUE(request.Specialization->Caster);
}

TEST(FFPreparationPolicy, RejectsWrongClassAndAmbiguousRole)
{
    Request request;
    std::string error;
    EXPECT_FALSE(ParsePaladin("--level 80 --gear normal --role dd --spec fire",request,error));
    EXPECT_FALSE(ParsePaladin("--level 80 --gear normal --role tank --spec protection --class warrior",request,error));
    EXPECT_FALSE(ParsePaladin("--level 80 --gear normal --role healer --spec holy",request,error));
}

TEST(FFPreparationPolicy, ReservationRequiresExplicitMatchingClass)
{
    Request request;
    std::string error;
    EXPECT_FALSE(Parse("ACCOUNT --level 70 --gear normal --role heal --spec holy",0,true,request,error));
    ASSERT_TRUE(Parse("ACCOUNT --class paladin --level 70 --gear normal --role heal --spec holy",0,true,request,error));
    EXPECT_EQ(request.Specialization->Class,2);
    EXPECT_EQ(request.Specialization->Legacy,4);
}

TEST(FFPreparationPolicy, RejectsMalformedAndUnsupportedLevels)
{
    for (auto const* level : {"80junk","79","0","-80","999999999999999999999","+80"})
    {
        Request request;
        std::string error;
        EXPECT_FALSE(ParsePaladin(std::string("--level ") + level + " --gear normal --role tank --spec protection",request,error)) << level;
    }
}

TEST(FFPreparationPolicy, RejectsDuplicateUnknownAndMissingOptions)
{
    for (auto const* suffix : {" --level 70"," --surprise yes"," --format"," --gear --format json"})
    {
        Request request;
        std::string error;
        EXPECT_FALSE(ParsePaladin(std::string("--level 80 --gear normal --role tank --spec protection") + suffix,request,error)) << suffix;
    }
}

TEST(FFPreparationPolicy, EnforcesLevelSpecificRaidTarget)
{
    Request request;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 70 --gear pre-raid --role tank --spec protection",request,error));
    EXPECT_EQ(request.Raid,"karazhan");
    ASSERT_TRUE(ParsePaladin("--level 60 --gear pre-raid --role tank --spec protection",request,error));
    EXPECT_EQ(request.Raid,"molten-core");
    EXPECT_FALSE(ParsePaladin("--level 80 --gear pre-raid --role tank --spec protection --raid naxx",request,error));
    EXPECT_FALSE(ParsePaladin("--level 80 --gear normal --role tank --spec protection --raid icc",request,error));
}

TEST(FFPreparationPolicy, RequiresSafeTransportRetryKeyAndFormat)
{
    Request request;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 80 --gear heroic --role tank --spec protection --request-id web_123-retry --format json",request,error));
    EXPECT_TRUE(request.Json);
    EXPECT_EQ(request.RequestId,"web_123-retry");
    EXPECT_FALSE(ParsePaladin("--level 80 --gear heroic --role tank --spec protection --request-id bad'key",request,error));
    EXPECT_FALSE(ParsePaladin("--level 80 --gear heroic --role tank --spec protection --request-id 123",request,error));
    EXPECT_FALSE(ParsePaladin("--level 80 --gear heroic --role tank --spec protection --format xml",request,error));
}

TEST(FFPreparationPolicy, PayloadMakesIdempotenceSensitiveToEveryOperationField)
{
    Request first,second;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 80 --gear heroic --role tank --spec protection --request-id one",first,error));
    ASSERT_TRUE(ParsePaladin("--spec protection --role tank --gear heroic --level 80 --format json --request-id two",second,error));
    EXPECT_EQ(first.Payload(9,42),second.Payload(9,42));
    EXPECT_NE(first.Payload(9,42),second.Payload(9,43));
    EXPECT_NE(first.Payload(9,42),second.Payload(10,42));
    second.Equipment = Gear::Normal;
    EXPECT_NE(first.Payload(9,42),second.Payload(9,42));
    second = first;
    second.Level = 70;
    EXPECT_NE(first.Payload(9,42),second.Payload(9,42));
    second = first;
    second.Raid = "icc";
    EXPECT_NE(first.Payload(9,42),second.Payload(9,42));

    // Transport retry key stays identical: only the requested specialization
    // changes. Dropping SpecName from Payload would turn this into a replay.
    ASSERT_TRUE(ParsePaladin("--level 80 --gear heroic --role dd --spec retribution --request-id one",second,error));
    EXPECT_EQ(first.RequestId,second.RequestId);
    EXPECT_EQ(first.Specialization->Class,second.Specialization->Class);
    EXPECT_NE(first.Payload(9,42),second.Payload(9,42));

    // Both classes call this tank spec "protection". Name alone cannot identify
    // the operation if its class discriminator is lost.
    ASSERT_TRUE(Parse("Testpal --level 80 --gear heroic --role tank --spec protection --request-id one",1,false,second,error));
    EXPECT_EQ(first.RequestId,second.RequestId);
    EXPECT_STREQ(first.Specialization->Name,second.Specialization->Name);
    EXPECT_NE(first.Payload(9,42),second.Payload(9,42));
}

TEST(FFPreparationPolicy, OnlyPendingJobsCanBeCancelled)
{
    EXPECT_TRUE(CanCancel("queued"));
    EXPECT_TRUE(CanCancel("reserved"));
    for (auto const* state : {"applying","completed","failed","cancelled","unknown"})
        EXPECT_FALSE(CanCancel(state)) << state;
}

TEST(FFPreparationPolicy, RefusesDownLevelAndAllowsEqualLevelRegear)
{
    EXPECT_TRUE(CanAdvance(1,60));
    EXPECT_TRUE(CanAdvance(80,80));
    EXPECT_FALSE(CanAdvance(80,70));
}

TEST(FFPreparationPolicy, DruidCatAndBearHaveDistinctRoleAndTemplate)
{
    Request cat,bear;
    std::string error;
    ASSERT_TRUE(Parse("Druid --level 80 --gear pre-raid --role dd --spec cat",11,false,cat,error));
    ASSERT_TRUE(Parse("Druid --level 80 --gear pre-raid --role tank --spec bear",11,false,bear,error));
    EXPECT_NE(cat.Specialization->Template,bear.Specialization->Template);
    EXPECT_NE(cat.Specialization->Legacy,bear.Specialization->Legacy);
    EXPECT_FALSE(Parse("Druid --level 80 --gear normal --role tank --spec cat",11,false,cat,error));
}

TEST(FFPreparationPolicy, DeathKnightProfilesKeepWrathRoleChoicesExplicit)
{
    Request request;
    std::string error;
    ASSERT_TRUE(Parse("DK --level 80 --gear normal --role tank --spec blood",6,false,request,error));
    EXPECT_EQ(request.Specialization->Template,0);
    ASSERT_TRUE(Parse("DK --level 80 --gear normal --role dd --spec frost",6,false,request,error));
    EXPECT_TRUE(request.Specialization->DualWield);
    EXPECT_FALSE(Parse("DK --level 80 --gear normal --role heal --spec blood",6,false,request,error));
}

TEST(FFPreparationPolicy, AuxiliaryRelicsAreVersionedAndSpecSpecific)
{
    Request holy,protection,cat,bear,restoration;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 80 --gear normal --role heal --spec holy",holy,error));
    ASSERT_TRUE(ParsePaladin("--level 80 --gear normal --role tank --spec protection",protection,error));
    EXPECT_TRUE(RelicAllowed(*holy.Specialization,40705));
    EXPECT_FALSE(RelicAllowed(*holy.Specialization,40707));
    EXPECT_TRUE(RelicAllowed(*protection.Specialization,40707));
    EXPECT_FALSE(RelicAllowed(*protection.Specialization,40705));
    ASSERT_TRUE(Parse("Druid --level 80 --gear normal --role dd --spec cat",11,false,cat,error));
    ASSERT_TRUE(Parse("Druid --level 80 --gear normal --role tank --spec bear",11,false,bear,error));
    EXPECT_TRUE(RelicAllowed(*cat.Specialization,40713));
    EXPECT_FALSE(RelicAllowed(*bear.Specialization,40713));
    EXPECT_TRUE(RelicAllowed(*bear.Specialization,33509));
    ASSERT_TRUE(Parse("Druid --level 60 --gear normal --role heal --spec restoration",11,false,restoration,error));
    EXPECT_TRUE(RelicAllowed(*restoration.Specialization,22398));
    EXPECT_FALSE(RelicAllowed(*restoration.Specialization,23198));
}

TEST(FFPreparationPolicy, BearNeverReceivesParryBlockOrDefensePriority)
{
    Request bear,paladin,deathKnight;
    std::string error;
    ASSERT_TRUE(Parse("Bear --level 80 --gear normal --role tank --spec bear",11,false,bear,error));
    EXPECT_FALSE(ValuesDefense(*bear.Specialization));
    EXPECT_FALSE(ValuesParry(*bear.Specialization));
    EXPECT_FALSE(UsesShield(*bear.Specialization));
    ASSERT_TRUE(ParsePaladin("--level 80 --gear normal --role tank --spec protection",paladin,error));
    EXPECT_TRUE(ValuesDefense(*paladin.Specialization));
    EXPECT_TRUE(ValuesParry(*paladin.Specialization));
    EXPECT_TRUE(UsesShield(*paladin.Specialization));
    ASSERT_TRUE(Parse("DK --level 80 --gear normal --role tank --spec blood",6,false,deathKnight,error));
    EXPECT_TRUE(ValuesDefense(*deathKnight.Specialization));
    EXPECT_TRUE(ValuesParry(*deathKnight.Specialization));
    EXPECT_FALSE(UsesShield(*deathKnight.Specialization));
}

TEST(FFPreparationPolicy, DurableBlueprintPreservesExactQueuedPlanAndPolicy)
{
    Blueprint before;
    before.Version = 2;
    before.ItemCap = 264;
    before.SourceMask = Normal|Heroic|Craft|Vendor;
    before.Riding = true;
    before.SkipDeathKnightIntro = true;
    before.Gems = true;
    before.Enchants = true;
    before.OptimizeStats = false;
    before.RequireStatCaps = true;
    before.EnchantRankCap = 450;
    before.GemQuality = 4;
    before.GemItemLevel = 80;
    before.EnemyLevel = 83;
    before.HitTarget = 263;
    before.ExpertiseTarget = 214;
    before.DefenseTarget = 689;
    before.ActualHit = 270;
    before.ActualExpertise = 210;
    before.ActualDefense = 700;
    before.Talents = {{10,0},{10,1},{20,0}};
    before.Equipment = {{0,44444,Heroic},{15,55555,Vendor|AuxiliaryRelic}};
    before.Enhancements = {{0,2,1234,39996},{15,0,3789,0}};
    before.Fingerprint = UINT64_MAX;
    Blueprint after;
    ASSERT_TRUE(DecodeBlueprint(EncodeBlueprint(before),after));
    EXPECT_EQ(after.Version,2);
    EXPECT_EQ(after.ItemCap,264);
    EXPECT_EQ(after.SourceMask,before.SourceMask);
    EXPECT_EQ(after.Fingerprint,UINT64_MAX);
    EXPECT_TRUE(after.Riding);
    EXPECT_TRUE(after.SkipDeathKnightIntro);
    EXPECT_TRUE(after.Gems);
    EXPECT_TRUE(after.Enchants);
    EXPECT_FALSE(after.OptimizeStats);
    EXPECT_TRUE(after.RequireStatCaps);
    EXPECT_EQ(after.EnchantRankCap,450);
    EXPECT_EQ(after.GemQuality,4);
    EXPECT_EQ(after.GemItemLevel,80);
    EXPECT_EQ(after.EnemyLevel,83);
    EXPECT_EQ(after.HitTarget,263);
    EXPECT_EQ(after.ExpertiseTarget,214);
    EXPECT_EQ(after.DefenseTarget,689);
    EXPECT_EQ(after.ActualHit,270);
    EXPECT_EQ(after.ActualExpertise,210);
    EXPECT_EQ(after.ActualDefense,700);
    ASSERT_EQ(after.Enhancements.size(),2);
    for (std::size_t index = 0; index < before.Enhancements.size(); ++index)
    {
        SCOPED_TRACE(index);
        EXPECT_EQ(after.Enhancements[index].Slot,before.Enhancements[index].Slot);
        EXPECT_EQ(after.Enhancements[index].EnchantmentSlot,before.Enhancements[index].EnchantmentSlot);
        EXPECT_EQ(after.Enhancements[index].Enchantment,before.Enhancements[index].Enchantment);
        EXPECT_EQ(after.Enhancements[index].Gem,before.Enhancements[index].Gem);
    }
    ASSERT_EQ(after.Talents.size(),3);
    for (std::size_t index = 0; index < before.Talents.size(); ++index)
    {
        SCOPED_TRACE(index);
        EXPECT_EQ(after.Talents[index].Id,before.Talents[index].Id);
        EXPECT_EQ(after.Talents[index].Rank,before.Talents[index].Rank);
    }
    ASSERT_EQ(after.Equipment.size(),2);
    for (std::size_t index = 0; index < before.Equipment.size(); ++index)
    {
        SCOPED_TRACE(index);
        EXPECT_EQ(after.Equipment[index].Slot,before.Equipment[index].Slot);
        EXPECT_EQ(after.Equipment[index].Entry,before.Equipment[index].Entry);
        EXPECT_EQ(after.Equipment[index].Source,before.Equipment[index].Source);
    }
}

TEST(FFPreparationPolicy, RejectsCorruptBlueprintWithoutPartialApplication)
{
    for (auto const* text : {"", "9 264 31 0 0 0 0 0", "1 -1 31 0 0 0 0 0", "1 264 31 0 0 1 1 5 0 0", "1 264 31 0 0 0 2 0 1 1 0 2 1 0", "1 264 31 0 0 0 1 3 1 1 0", "1 264 31 0 0 0 0 0 extra"})
    {
        Blueprint decoded;
        EXPECT_FALSE(DecodeBlueprint(text,decoded)) << text;
    }
}

TEST(FFPreparationPolicy, ReadsVersionOneJobsWithoutInventingEnhancements)
{
    Blueprint plan;
    ASSERT_TRUE(DecodeBlueprint("1 264 31 0 0 1 10 0 1 0 44444 2 12345",plan));
    EXPECT_EQ(plan.Version,1);
    EXPECT_FALSE(plan.Gems);
    EXPECT_FALSE(plan.Enchants);
    EXPECT_FALSE(plan.OptimizeStats);
    EXPECT_TRUE(plan.Enhancements.empty());
    EXPECT_EQ(plan.Fingerprint,12345);
}

TEST(FFPreparationPolicy, RaidDefenseTargetsScaleWithCharacterLevel)
{
    Request request;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 80 --gear pre-raid --role tank --spec protection",request,error));
    EXPECT_DOUBLE_EQ(EncounterGoals(60,3,*request.Specialization).DefenseSkill,440);
    EXPECT_DOUBLE_EQ(EncounterGoals(70,3,*request.Specialization).DefenseSkill,490);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,3,*request.Specialization).DefenseSkill,540);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,2,*request.Specialization).DefenseSkill,535);
}

TEST(FFPreparationPolicy, SpellMeleeAndHealingEncounterGoalsDiffer)
{
    Request caster,melee,healer;
    std::string error;
    ASSERT_TRUE(Parse("Mage --level 80 --gear normal --role dd --spec fire",8,false,caster,error));
    ASSERT_TRUE(ParsePaladin("--level 80 --gear pre-raid --role dd --spec retribution",melee,error));
    ASSERT_TRUE(ParsePaladin("--level 80 --gear heroic --role heal --spec holy",healer,error));
    EXPECT_DOUBLE_EQ(EncounterGoals(80,3,*caster.Specialization).HitPercent,17);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,2,*caster.Specialization).HitPercent,6);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,3,*melee.Specialization).HitPercent,8);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,2,*melee.Specialization).HitPercent,6);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,3,*melee.Specialization).Expertise,26);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,3,*caster.Specialization).Expertise,0);
    EXPECT_DOUBLE_EQ(EncounterGoals(80,3,*healer.Specialization).HitPercent,0);
}

TEST(FFPreparationPolicy, BearGoalsNeverInventAParryOrDefenseCap)
{
    Request bear;
    std::string error;
    ASSERT_TRUE(Parse("Bear --level 80 --gear pre-raid --role tank --spec bear",11,false,bear,error));
    auto const goals = EncounterGoals(80,3,*bear.Specialization);
    EXPECT_EQ(goals.EnemyLevel,83);
    EXPECT_DOUBLE_EQ(goals.DefenseSkill,0);
    EXPECT_DOUBLE_EQ(goals.Expertise,26);
}

TEST(FFPreparationPolicy, MetaRequiresActualColorsAndSupportsPrismaticCounts)
{
    std::vector<MetaRule> const chaotic = {{4,5,0,2}};
    EXPECT_FALSE(MetaFits({1,3,2,1},chaotic));
    EXPECT_TRUE(MetaFits({1,3,2,2},chaotic));
    std::vector<MetaRule> const relative = {{2,3,4,0}};
    EXPECT_TRUE(MetaFits({1,3,0,2},relative));
    EXPECT_FALSE(MetaFits({1,2,0,2},relative));
    EXPECT_FALSE(MetaFits({1,3,0,2},{{5,5,0,1}}));
    EXPECT_FALSE(MetaFits({1,3,0,2},{{2,9,0,1}}));
    // One prismatic gem contributes one of each color, not two blue. A meta
    // with three one-color minima can activate in that same native socket.
    EXPECT_FALSE(MetaFits({1,1,1,1},chaotic));
    EXPECT_TRUE(MetaFits({1,1,1,1},{{2,5,0,1},{3,5,0,1},{4,5,0,1}}));
}

TEST(FFPreparationPolicy, SharedCloaksAndJewelryDoNotRequireClassBodyArmor)
{
    for (uint32_t body : {1u,3u,5u,6u,7u,8u,9u,10u,20u})
        EXPECT_TRUE(RequiresBodyArmorClass(body)) << body;
    for (uint32_t shared : {2u,4u,11u,12u,16u,23u,28u})
        EXPECT_FALSE(RequiresBodyArmorClass(shared)) << shared;
}

TEST(FFPreparationPolicy, OrphanedTalentDependencyMatchesNativeCoreWithoutBypassingRealRanks)
{
    EXPECT_TRUE(TalentPrerequisiteSatisfied(false,0,0));
    EXPECT_TRUE(TalentPrerequisiteSatisfied(false,0,4));
    EXPECT_FALSE(TalentPrerequisiteSatisfied(true,0,0));
    EXPECT_TRUE(TalentPrerequisiteSatisfied(true,1,0));
    EXPECT_FALSE(TalentPrerequisiteSatisfied(true,1,1));
    EXPECT_TRUE(TalentPrerequisiteSatisfied(true,2,1));
}

TEST(FFPreparationPolicy, OffensiveTrinketsContributeDamageAndTankThreatButNeverHealerOrSelfDamage)
{
    Request damage,tank,hunter,healer;
    std::string error;
    ASSERT_TRUE(ParsePaladin("--level 60 --gear normal --role dd --spec retribution",damage,error));
    ASSERT_TRUE(Parse("Tank --level 80 --gear normal --role tank --spec blood",6,false,tank,error));
    ASSERT_TRUE(Parse("Hunter --level 60 --gear normal --role dd --spec survival",3,false,hunter,error));
    ASSERT_TRUE(ParsePaladin("--level 80 --gear normal --role heal --spec holy",healer,error));
    EXPECT_GT(AttackPowerWeight(*tank.Specialization,false),0);
    EXPECT_LT(AttackPowerWeight(*tank.Specialization,false),AttackPowerWeight(*damage.Specialization,false));
    EXPECT_EQ(AttackPowerWeight(*tank.Specialization,true),0);
    EXPECT_EQ(AttackPowerWeight(*damage.Specialization,true),0);
    EXPECT_GT(AttackPowerWeight(*hunter.Specialization,true),0);
    EXPECT_EQ(AttackPowerWeight(*healer.Specialization,false),0);
    EXPECT_GT(OffensiveProcWeight(*damage.Specialization,true),0);
    EXPECT_GT(OffensiveProcWeight(*tank.Specialization,true),0);
    EXPECT_LT(OffensiveProcWeight(*tank.Specialization,true),OffensiveProcWeight(*damage.Specialization,true));
    EXPECT_EQ(OffensiveProcWeight(*damage.Specialization,false),0);
    EXPECT_EQ(OffensiveProcWeight(*healer.Specialization,true),0);
}

TEST(FFPreparationPolicy, NativeCreateItemTwoProvesExplicitOutputWithoutAcceptingRandomLoot)
{
    EXPECT_TRUE(HasExplicitCraftOutput(24,39996));
    EXPECT_TRUE(HasExplicitCraftOutput(157,39919));
    EXPECT_FALSE(HasExplicitCraftOutput(24,0));
    EXPECT_FALSE(HasExplicitCraftOutput(157,0));
    EXPECT_FALSE(HasExplicitCraftOutput(59,39919));
    EXPECT_FALSE(HasExplicitCraftOutput(53,39919));
}

TEST(FFPreparationPolicy, ScriptedRelicSourceObeysTheSameExplicitMapAllowlist)
{
    EXPECT_TRUE(SourceMapAllowed({},229));
    EXPECT_TRUE(SourceMapAllowed({229},229));
    EXPECT_TRUE(SourceMapAllowed({33,229},229));
    EXPECT_FALSE(SourceMapAllowed({33},229));
    EXPECT_FALSE(SourceMapAllowed({229},33));
}

TEST(FFPreparationPolicy, NativeDualWieldTrainingAndTitanGripUseRealClassAndWeaponRestrictions)
{
    EXPECT_FALSE(CanTrainNativeDualWield(1,19));
    EXPECT_TRUE(CanTrainNativeDualWield(1,20));
    EXPECT_FALSE(CanTrainNativeDualWield(3,19));
    EXPECT_TRUE(CanTrainNativeDualWield(3,20));
    EXPECT_FALSE(CanTrainNativeDualWield(4,9));
    EXPECT_TRUE(CanTrainNativeDualWield(4,10));
    EXPECT_FALSE(CanTrainNativeDualWield(6,54));
    EXPECT_TRUE(CanTrainNativeDualWield(6,55));
    EXPECT_FALSE(CanTrainNativeDualWield(7,80)); // Shaman requires its talent.
    EXPECT_FALSE(CanTrainNativeDualWield(8,80));
    for (uint32_t weapon : {1u,5u,8u})
        EXPECT_TRUE(TitanGripWeaponSubclass(weapon));
    for (uint32_t weapon : {0u,4u,6u,7u,10u,15u,20u})
        EXPECT_FALSE(TitanGripWeaponSubclass(weapon));
}
