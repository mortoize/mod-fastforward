#include "FastForward.h"
#include "FFPreparation.h"

FastForward* FastForward::instance()
{
    static FastForward instance;
    return &instance;
}

bool FastForward::IsLevelAllowed(int level) const
{
    return (level == 60 || level == 70 || level == 80) && level >= minAllowableLevel && level <= maxAllowableLevel;
}

namespace
{
class FFWorld final : public WorldScript
{
public:
    FFWorld() : WorldScript("FFWorld") { }
    void OnAfterConfigLoad(bool /*reload*/) override
    {
        sFastForward->fastforwardEnabled = sConfigMgr->GetOption<bool>("FastForward.Enable",false);
        sFastForward->maxAllowableLevel = sConfigMgr->GetOption<uint8>("FastForward.MaxAllowableLevel",80);
        sFastForward->minAllowableLevel = sConfigMgr->GetOption<uint8>("FastForward.MinAllowableLevel",60);
    }
};

bool LegacyPreparation(ChatHandler* handler, char const* /*args*/)
{
    handler->SendSysMessage("Legacy prep/prepfor has been retired: it cannot identify a complete gear/role/spec profile safely. Use ff reserve ACCOUNT --class paladin --level 80 --gear pre-raid --role tank --spec protection, or ff apply Character with the same profile. Existing legacy reservations are preserved in ff_character_prep and are not automatically consumed.");
    return true;
}

class FFCommand final : public CommandScript
{
public:
    FFCommand() : CommandScript("FFCommand") { }
    Acore::ChatCommands::ChatCommandTable GetCommands() const override
    {
        using namespace Acore::ChatCommands;
        static ChatCommandTable const commands =
        {
            {"preview",FFPreparation::Preview,SEC_GAMEMASTER,Console::Yes},
            {"apply",FFPreparation::Apply,SEC_GAMEMASTER,Console::Yes},
            {"reserve",FFPreparation::Reserve,SEC_ADMINISTRATOR,Console::Yes},
            {"list",FFPreparation::List,SEC_GAMEMASTER,Console::Yes},
            {"history",FFPreparation::History,SEC_GAMEMASTER,Console::Yes},
            {"delete",FFPreparation::Cancel,SEC_GAMEMASTER,Console::Yes},
            {"retry",FFPreparation::Retry,SEC_GAMEMASTER,Console::Yes},
            {"restore",FFPreparation::Restore,SEC_ADMINISTRATOR,Console::Yes},
            {"status",FFPreparation::Status,SEC_GAMEMASTER,Console::Yes},
            {"cancel",FFPreparation::Cancel,SEC_GAMEMASTER,Console::Yes},
            {"canceljob",FFPreparation::Cancel,SEC_GAMEMASTER,Console::Yes},
            {"specs",FFPreparation::ListSpecs,SEC_GAMEMASTER,Console::Yes},
            {"profiles",FFPreparation::ListProfiles,SEC_GAMEMASTER,Console::Yes},
            {"prep",LegacyPreparation,SEC_GAMEMASTER,Console::Yes},
            {"prepfor",LegacyPreparation,SEC_GAMEMASTER,Console::Yes},
            {"",FFPreparation::ListProfiles,SEC_GAMEMASTER,Console::Yes}
        };
        static ChatCommandTable const root = {{"ff",commands}};
        return root;
    }
};
}

void AddFastForwardScripts()
{
    new FFWorld();
    new FFCommand();
    FFPreparation::RegisterScripts();
}
