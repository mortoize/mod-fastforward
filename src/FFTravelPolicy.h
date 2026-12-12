// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef FF_TRAVEL_POLICY_H
#define FF_TRAVEL_POLICY_H

#include <cstdint>
#include <string_view>
#include <vector>

namespace FFPreparation
{
enum class Capital : uint8_t { None, Stormwind, Orgrimmar, Shattrath, Dalaran };
struct TravelPlan
{
    uint8_t Policy = 0;
    bool Mounts = false;
    bool Taxis = false;
    bool Relocate = false;
    uint8_t Race = 0;
    Capital City = Capital::None;
    std::vector<uint32_t> Spells;
    std::vector<uint32_t> Nodes;
};

inline bool AllianceRace(uint8_t race)
{
    return race == 1 || race == 3 || race == 4 || race == 7 || race == 11;
}

inline bool PlayableRace(uint8_t race)
{
    return AllianceRace(race) || race == 2 || race == 5 || race == 6 || race == 8 || race == 10;
}

inline Capital LevelCapital(uint8_t level, uint8_t race)
{
    if (!PlayableRace(race))
        return Capital::None;
    if (level == 80)
        return Capital::Dalaran;
    if (level == 70)
        return Capital::Shattrath;
    return level == 60 ? (AllianceRace(race) ? Capital::Stormwind : Capital::Orgrimmar) : Capital::None;
}

struct Arrival { uint32_t Map; uint32_t Zone; float X; float Y; float Z; float O; char const* Name; };
// Policy v1 coordinates are immutable. Validated against the deployed mmaps.
inline Arrival CityArrival(Capital city)
{
    switch (city)
    {
        case Capital::Stormwind: return {0, 1519, -8833.38f, 628.628f, 94.66f, 1.06535f, "Stormwind"};
        case Capital::Orgrimmar: return {1, 1637, 1629.85f, -4373.64f, 32.08f, 3.69762f, "Orgrimmar"};
        case Capital::Shattrath: return {530, 3703, -1838.16f, 5301.79f, -12.0f, 5.9517f, "Shattrath"};
        case Capital::Dalaran: return {571, 4395, 5807.98f, 588.487f, 661.46f, 1.66594f, "Dalaran"};
        default: return {0, 0, 0, 0, 0, 0, "unchanged"};
    }
}

inline std::vector<uint32_t> ProfileMounts(uint8_t level, uint8_t race, uint8_t classId)
{
    if (!PlayableRace(race) || (level != 60 && level != 70 && level != 80))
        return {};
    uint32_t ground = 0;
    if (classId == 2)
        ground = AllianceRace(race) ? 23214 : 34767;
    else if (classId == 9)
        ground = 23161;
    else if (classId == 6)
        ground = 48778;
    else
        switch (race)
        {
            case 1: ground = 23228; break;
            case 2: ground = 23250; break;
            case 3: ground = 23239; break;
            case 4: ground = 23219; break;
            case 5: ground = 23246; break;
            case 6: ground = 23249; break;
            case 7: ground = 23223; break;
            case 8: ground = 23241; break;
            case 10: ground = 35025; break;
            case 11: ground = 35713; break;
        }
    uint32_t const flyer = AllianceRace(race) ? (level >= 70 ? 32242 : 32235) : (level >= 70 ? 32246 : 32243);
    return {ground, flyer};
}

inline bool ProfileTaxi(uint8_t level, uint32_t node, uint32_t map, bool nativeNode,
    bool nativeFaction, bool oldContinent, uint8_t classId, bool normalRoute)
{
    if (!node || node > 448 || !nativeNode)
        return false;
    // Native masks also include unused/quest endpoints without outgoing paths.
    // Normal routes touch a priced path; these are the ordinary free exceptions.
    if (!normalRoute && node != 27 && !(classId == 11 && (node == 62 || node == 63)))
        return false;
    // These are ordinary neutral flight masters using the death-knight model.
    bool const neutralEbon = node == 305 || node == 325 || node == 333;
    if (!nativeFaction && !neutralEbon && !(node == 315 && classId == 6))
        return false;
    return oldContinent || (level >= 70 && map == 530) || (level >= 80 && map == 571);
}

inline bool IsPreparationActive(char const* state)
{
    // Durable relocation never re-enters the gear application path.
    return std::string_view(state) == "queued" || std::string_view(state) == "reserved" ||
        std::string_view(state) == "applying" || std::string_view(state) == "relocating";
}
}
#endif
