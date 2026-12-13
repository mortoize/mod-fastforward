// SPDX-License-Identifier: GPL-2.0-or-later
#include "FFPreparationPolicy.h"

#include <gtest/gtest.h>

using namespace FFPreparation;

TEST(FFTravelPolicyTest, LevelAndFactionChooseTheExpectedCapital)
{
    for (uint8_t race : {1, 3, 4, 7, 11})
    {
        EXPECT_EQ(LevelCapital(60, race), Capital::Stormwind);
        EXPECT_EQ(LevelCapital(70, race), Capital::Shattrath);
        EXPECT_EQ(LevelCapital(80, race), Capital::Dalaran);
    }
    for (uint8_t race : {2, 5, 6, 8, 10})
    {
        EXPECT_EQ(LevelCapital(60, race), Capital::Orgrimmar);
        EXPECT_EQ(LevelCapital(70, race), Capital::Shattrath);
        EXPECT_EQ(LevelCapital(80, race), Capital::Dalaran);
    }
    EXPECT_EQ(LevelCapital(50, 1), Capital::None);
    EXPECT_EQ(LevelCapital(80, 9), Capital::None);
    auto const city = CityArrival(Capital::Dalaran);
    EXPECT_EQ(city.Map, 571u);
    EXPECT_EQ(city.Zone, 4395u);
    EXPECT_FLOAT_EQ(city.X, 5807.98f);
    EXPECT_FLOAT_EQ(city.Y, 588.487f);
    EXPECT_FLOAT_EQ(city.Z, 661.46f);
}

TEST(FFTravelPolicyTest, RacialAndClassMountsHaveNormalThenFastFactionFlight)
{
    struct Example { uint8_t Race; uint32_t Ground; uint32_t Normal; uint32_t Fast; };
    for (auto const& example : {Example{1,23228,32235,32242}, Example{2,23250,32243,32246},
        Example{3,23239,32235,32242}, Example{4,23219,32235,32242}, Example{5,23246,32243,32246},
        Example{6,23249,32243,32246}, Example{7,23223,32235,32242}, Example{8,23241,32243,32246},
        Example{10,35025,32243,32246}, Example{11,35713,32235,32242}})
    {
        SCOPED_TRACE(example.Race);
        EXPECT_EQ(ProfileMounts(60, example.Race, 1), (std::vector<uint32_t>{example.Ground, example.Normal}));
        EXPECT_EQ(ProfileMounts(70, example.Race, 1), (std::vector<uint32_t>{example.Ground, example.Fast}));
        EXPECT_EQ(ProfileMounts(80, example.Race, 1), (std::vector<uint32_t>{example.Ground, example.Fast}));
    }
    EXPECT_EQ(ProfileMounts(60, 1, 2), (std::vector<uint32_t>{23214,32235}));
    EXPECT_EQ(ProfileMounts(70, 10, 2), (std::vector<uint32_t>{34767,32246}));
    EXPECT_EQ(ProfileMounts(80, 5, 9), (std::vector<uint32_t>{23161,32246}));
    EXPECT_EQ(ProfileMounts(80, 4, 6), (std::vector<uint32_t>{48778,32242}));
    EXPECT_TRUE(ProfileMounts(60, 9, 1).empty());
}

TEST(FFTravelPolicyTest, TaxiProfilesRespectExpansionFactionAndSpecialNodeBoundaries)
{
    EXPECT_TRUE(ProfileTaxi(60, 94, 530, true, true, true, 1, true)); // Draenei starting island.
    EXPECT_FALSE(ProfileTaxi(60, 100, 530, true, true, false, 1, true));
    EXPECT_TRUE(ProfileTaxi(70, 100, 530, true, true, false, 1, true));
    EXPECT_FALSE(ProfileTaxi(70, 310, 571, true, true, false, 1, true));
    EXPECT_TRUE(ProfileTaxi(80, 310, 571, true, true, false, 1, true));
    EXPECT_FALSE(ProfileTaxi(80, 310, 571, false, true, false, 1, true)); // Spell-only/unroutable.
    EXPECT_FALSE(ProfileTaxi(80, 323, 571, true, false, false, 1, true)); // Enemy faction.
    EXPECT_FALSE(ProfileTaxi(80, 315, 0, true, false, true, 1, true));
    EXPECT_TRUE(ProfileTaxi(80, 315, 0, true, false, true, 6, true));
    for (uint32_t node : {305,325,333})
        EXPECT_TRUE(ProfileTaxi(80, node, 571, true, false, false, 1, true));
    EXPECT_FALSE(ProfileTaxi(80, 0, 0, true, true, true, 1, true));
    EXPECT_FALSE(ProfileTaxi(80, 449, 0, true, true, true, 1, true));
    EXPECT_FALSE(ProfileTaxi(80, 341, 603, true, true, false, 1, true));
}

TEST(FFTravelPolicyTest, VersionThreeFreezesTravelAndLegacyBlueprintsKeepTravelDisabled)
{
    Blueprint plan;
    plan.ItemCap = 219;
    plan.Travel = {1,true,true,true,1,Capital::Dalaran,{23228,32242},{2,94,100,310}};
    plan.Riding = true;
    plan.Fingerprint = 987654;
    Blueprint decoded;
    ASSERT_TRUE(DecodeBlueprint(EncodeBlueprint(plan), decoded));
    EXPECT_EQ(decoded.Version, 3);
    EXPECT_EQ(decoded.Travel.Policy, 1);
    EXPECT_EQ(decoded.Travel.Race, 1);
    EXPECT_TRUE(decoded.Travel.Mounts);
    EXPECT_TRUE(decoded.Travel.Taxis);
    EXPECT_TRUE(decoded.Travel.Relocate);
    EXPECT_EQ(decoded.Travel.City, Capital::Dalaran);
    EXPECT_EQ(decoded.Travel.Spells, (std::vector<uint32_t>{23228,32242}));
    EXPECT_EQ(decoded.Travel.Nodes, (std::vector<uint32_t>{2,94,100,310}));
    EXPECT_EQ(decoded.Fingerprint, 987654u);
    EXPECT_EQ(EncodeBlueprint(decoded), EncodeBlueprint(plan));
    for (uint8_t version : {1,2})
    {
        plan.Version = version;
        ASSERT_TRUE(DecodeBlueprint(EncodeBlueprint(plan), decoded));
        EXPECT_EQ(decoded.Travel.Policy, 0);
        EXPECT_FALSE(decoded.Travel.Mounts);
        EXPECT_FALSE(decoded.Travel.Taxis);
        EXPECT_FALSE(decoded.Travel.Relocate);
        EXPECT_TRUE(decoded.Travel.Spells.empty());
        EXPECT_TRUE(decoded.Travel.Nodes.empty());
        EXPECT_EQ(decoded.Travel.City, Capital::None);
    }
}

TEST(FFTravelPolicyTest, RejectsInvalidFrozenTaxiIdsAndDuplicateMounts)
{
    Blueprint plan;
    plan.ItemCap = 219;
    plan.Travel = {1,true,true,true,1,Capital::Dalaran,{23228,32242},{0}};
    Blueprint decoded;
    EXPECT_FALSE(DecodeBlueprint(EncodeBlueprint(plan), decoded));
    plan.Travel.Nodes = {449};
    EXPECT_FALSE(DecodeBlueprint(EncodeBlueprint(plan), decoded));
    plan.Travel.Nodes = {310,310};
    EXPECT_FALSE(DecodeBlueprint(EncodeBlueprint(plan), decoded));
    plan.Travel.Nodes = {310};
    plan.Travel.Spells = {23228,23228};
    EXPECT_FALSE(DecodeBlueprint(EncodeBlueprint(plan), decoded));
}

TEST(FFTravelPolicyTest, RelocationRemainsActiveWithoutReapplyingGear)
{
    EXPECT_TRUE(IsPreparationActive("relocating"));
    EXPECT_TRUE(IsPreparationActive("queued"));
    EXPECT_TRUE(IsPreparationActive("applying"));
    EXPECT_FALSE(IsPreparationActive("completed"));
    EXPECT_FALSE(IsPreparationActive("failed"));
}

TEST(FFTravelPolicyTest, NativeMasksDoNotAdmitQuestEndpointsOrOtherClassesDruidFlights)
{
    EXPECT_FALSE(ProfileTaxi(60, 143, 1, true, true, true, 1, false)); // Caverns quest arrival.
    EXPECT_FALSE(ProfileTaxi(80, 359, 571, true, true, false, 1, false)); // Kraken bombing.
    EXPECT_FALSE(ProfileTaxi(70, 104, 530, true, true, false, 1, false)); // Nagrand attack run.
    EXPECT_TRUE(ProfileTaxi(60, 27, 1, true, true, true, 1, false)); // Rut'theran free flight.
    EXPECT_FALSE(ProfileTaxi(60, 62, 1, true, true, true, 1, false));
    EXPECT_TRUE(ProfileTaxi(60, 62, 1, true, true, true, 11, false));
    EXPECT_TRUE(ProfileTaxi(60, 63, 1, true, true, true, 11, false));
    EXPECT_FALSE(ProfileTaxi(60, 63, 1, true, false, true, 11, false)); // Enemy faction still denied.
}
