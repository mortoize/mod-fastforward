#include "FFClassHandler.h"
#include "FFPreparationPolicy.h"
#include "DBCStores.h"
#include "QuestDef.h"
#include "SpellMgr.h"

void FFClassHandler::LearnSkills(Player* p)
{
    // Utility progression is opt-in. Preparing combat spells must not silently
    // unlock all riding tiers or a second specialization for a human character.
    if (utilityProgression)
    {
    // Teach Riding
    if (level >= 20) {
        p->learnSpell(33388);
    }
    if (level >= 40) {
        p->learnSpell(33391);
    }
    if (level >= 60) {
        p->learnSpell(34090);
    }
    if (level >= 70) {
        p->learnSpell(34091);
    }
    if (level >= 77) {
        p->learnSpell(54197);
    }

    }

    // Weapons & Armor
    LearnWeaponSkills(p);
    // Dual Wield674 is also learned by a shaman talent, so the global
    // IsAdditionalTalentSpell filter cannot identify its native class training.
    if (FFPreparation::CanTrainNativeDualWield(p->getClass(),level))
        p->learnSpell(674);
    LearnArmorSkills(p);

    p->UpdateSkillsToMaxSkillsForLevel();
}

bool FFClassHandler::LearnClassQuestRewards(Player* player, uint32 questId) {
    auto const* quest = sObjectMgr->GetQuestTemplate(questId);
    if (!quest)
        return false;
    // Preparation needs class abilities, not quest rewards. RewardQuest performs
    // its own SaveToDB and can send mail in a separate transaction. Teach only
    // explicit LEARN_SPELL rewards and preserve quest/rep/gold state.
    bool learned = false;
    for (uint32 spellId : {quest->GetRewSpell(),uint32(std::max(quest->GetRewSpellCast(),0))})
    {
        if (auto const* spell = sSpellMgr->GetSpellInfo(spellId))
            for (auto const& effect : spell->GetEffects())
                if (effect.Effect == SPELL_EFFECT_LEARN_SPELL && effect.TriggerSpell)
                {
                    player->learnSpell(effect.TriggerSpell);
                    learned = true;
                }
    }
    return learned;
}

void FFClassHandler::LearnForLevel(Player* p, const std::unordered_map<uint8, std::vector<uint32>>& spellMap) {
    for (int l = 1; l <= level; l++)
    {
        if (spellMap.contains(l)) {
            std::vector<uint32> spellsAtLevel = spellMap.at(l);
            for (uint32 spell : spellsAtLevel) {
                uint32 const firstRank = sSpellMgr->GetFirstSpellInChain(spell);
                if ((GetTalentSpellCost(firstRank) || sSpellMgr->IsAdditionalTalentSpell(firstRank)) && !p->HasSpell(firstRank))
                    continue;
                p->learnSpell(spell);
            }
        }
    }
}
