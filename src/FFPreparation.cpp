/*
 * FastForward character preparation. GPL-2.0-or-later.
 * Talent plans consume mod-playerbots' configured PvE template data; the planner
 * deliberately does not invoke PlayerbotFactory or randomize human characters.
 */
#include "FFPreparation.h"
#include "AccountMgr.h"
#include "CharacterCache.h"
#include "CharacterAdmissionMgr.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "FFJobPolicy.h"
#include "FFPreparationPolicy.h"
#include "FastForward.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "ModuleDatabasePool.h"
#include "MySQLConnection.h"
#include "MySQLPreparedStatement.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotMgr.h"
#include "QuestDef.h"
#include "RandomPlayerbotMgr.h"
#include "Realm.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Transaction.h"
#include "World.h"
#include "WorldSession.h"

#if __has_include("DungeonMasterMgr.h")
#include "DungeonMasterMgr.h"
#include "RoguelikeMgr.h"
#define FF_HAS_DUNGEON_MASTER 1
#endif

#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace FFPreparation
{
namespace
{
enum Statements : uint32
{
    SelectAll, SelectRequest, InsertJob, UpdateState, SelectItems,
    SelectPage, SelectReserved, SelectIdentity, SelectInterrupted, SelectHealth,
    InsertEvent, InsertCreatedEvent, InsertCreatedLock, InsertLock, DeleteLock,
    SelectOperation, SelectHistory, CountItems, CountTarget, StatementCount
};

// The first fourteen columns retain the original decoder/diagnostic ordering.
std::string const JobColumns =
    "j.id,j.request_id,j.payload,j.account_id,j.character_guid,j.class,j.level,j.gear,j.spec,"
    "j.state,j.error,j.report,UNIX_TIMESTAMP(j.created_at),j.blueprint,j.origin_kind,j.revision,"
    "j.attempt_count,UNIX_TIMESTAMP(j.updated_at),UNIX_TIMESTAMP(j.state_changed_at),"
    "UNIX_TIMESTAMP(j.bound_at),UNIX_TIMESTAMP(j.used_at),UNIX_TIMESTAMP(j.completed_at),"
    "UNIX_TIMESTAMP(j.cancelled_at),j.wait_reason_code,j.account_name_at_create,j.character_name_at_bind,"
    "UNIX_TIMESTAMP(j.bound_character_creation_date),j.history_complete,UNIX_TIMESTAMP(j.history_available_from)";

class Connection final : public MySQLConnection
{
public:
    using Statements = FFPreparation::Statements;
    explicit Connection(MySQLConnectionInfo& info) : MySQLConnection(info) { }
    Connection(ProducerConsumerQueue<SQLOperation*>* queue, MySQLConnectionInfo& info) : MySQLConnection(queue,info) { }

    void DoPrepareStatements() override
    {
        if (!m_reconnecting)
            m_stmts.resize(StatementCount);

        PrepareStatement(SelectAll, "SELECT " + JobColumns +
            " FROM ff_preparation_jobs j LEFT JOIN characters c ON c.guid=j.character_gui"
            "d WHERE j.id>? AND j.state IN ('queued','relocating') AND (c.online=1 OR c.g"
            "uid IS NULL) ORDER BY j.id LIMIT ?", CONNECTION_SYNCH);
        PrepareStatement(SelectRequest, "SELECT " + JobColumns +
            " FROM ff_preparation_jobs j WHERE j.request_id=? OR j.id=? ORDER BY j.id LIM"
            "IT 2", CONNECTION_SYNCH);
        PrepareStatement(SelectPage, "SELECT " + JobColumns +
            " FROM ff_preparation_jobs j WHERE j.id<? ORDER BY j.id DESC LIMIT 100", CONNECTION_SYNCH);
        PrepareStatement(SelectReserved, "SELECT " + JobColumns +
            " FROM ff_preparation_jobs j WHERE j.account_id=? AND j.class=? AND j.charact"
            "er_guid=0 AND j.state='reserved' ORDER BY j.id LIMIT 1", CONNECTION_SYNCH);
        PrepareStatement(SelectInterrupted, "SELECT " + JobColumns +
            " FROM ff_preparation_jobs j WHERE j.state='applying' ORDER BY j.id LIMIT 100", CONNECTION_SYNCH);
        PrepareStatement(SelectIdentity, "SELECT account,class,UNIX_TIMESTAMP(creation_date),name FROM characters WHER"
            "E guid=?", CONNECTION_SYNCH);
        // Aggregates always return a row, even on an empty database. A missing row is a DB error.
        PrepareStatement(SelectHealth, "SELECT COUNT(*) FROM ff_preparation_jobs", CONNECTION_SYNCH);
        PrepareStatement(InsertJob, "INSERT INTO ff_preparation_jobs (request_id,payload,account_id,character_gui"
            "d,class,level,gear,spec,state,issuer,blueprint,error,report,origin_kind,revi"
            "sion,account_name_at_create,character_name_at_bind,bound_character_creation_"
            "date,bound_at,state_changed_at,history_complete,history_available_from) VALU"
            "ES (?,?,?,?,?,?,?,?,?,?,?,'','',?,1,?,?,FROM_UNIXTIME(NULLIF(?,0)),IF(?=0,NU"
            "LL,CURRENT_TIMESTAMP),CURRENT_TIMESTAMP,1,CURRENT_TIMESTAMP)", CONNECTION_BOTH);
        PrepareStatement(UpdateState, "UPDATE ff_preparation_jobs SET state_changed_at=IF(state<>?,CURRENT_TIMESTAM"
            "P,state_changed_at),bound_at=IF(character_guid=0 AND ?<>0,CURRENT_TIMESTAMP,"
            "bound_at),cancelled_at=IF(?='cancelled',CURRENT_TIMESTAMP,cancelled_at),comp"
            "leted_at=IF(?='completed',CURRENT_TIMESTAMP,completed_at),state=?,error=?,wa"
            "it_reason_code=?,character_guid=?,character_name_at_bind=?,bound_character_c"
            "reation_date=FROM_UNIXTIME(NULLIF(?,0)),attempt_count=?,report=?,blueprint=?"
            ",plan_hash=?,revision=revision+1,updated_at=CURRENT_TIMESTAMP WHERE id=? AND"
            " revision=?", CONNECTION_BOTH);
        PrepareStatement(InsertEvent, "INSERT INTO ff_preparation_events (job_id,revision,attempt,event_code,from_s"
            "tate,to_state,actor_kind,actor_account_id,source,reason,operation_id,operati"
            "on_payload) VALUES (?,?,?,?,?,?,?,NULLIF(?,0),?,?,NULLIF(?,''),?)", CONNECTION_BOTH);
        PrepareStatement(InsertCreatedEvent,
            "INSERT INTO ff_preparation_events (job_id,revision,attempt,event_code,from_s"
            "tate,to_state,actor_kind,actor_account_id,source) SELECT id,1,0,IF(state='re"
            "served','reserved','created'),'',state,?,NULLIF(?,0),? FROM ff_preparation_j"
            "obs WHERE request_id=?", CONNECTION_BOTH);
        PrepareStatement(InsertCreatedLock,
            "INSERT INTO ff_preparation_target_locks (target_key,job_id) SELECT IF(charac"
            "ter_guid=0,CONCAT('r:',account_id,':',class),CONCAT('c:',character_guid)),id"
            " FROM ff_preparation_jobs WHERE request_id=?", CONNECTION_BOTH);
        PrepareStatement(InsertLock, "INSERT INTO ff_preparation_target_locks (target_key,job_id) VALUES (?,?)",
            CONNECTION_BOTH);
        PrepareStatement(DeleteLock, "DELETE FROM ff_preparation_target_locks WHERE job_id=?", CONNECTION_BOTH);
        PrepareStatement(CountTarget,
            "SELECT COUNT(*) FROM ff_preparation_target_locks WHERE target_key=? AND job_id<>?",CONNECTION_SYNCH);
        PrepareStatement(CountItems, "SELECT COUNT(*) FROM ff_preparation_items WHERE job_id=?", CONNECTION_SYNCH);
        PrepareStatement(SelectItems, "SELECT item_guid,item_entry,slot,origin FROM ff_preparation_items WHERE job_id=? ORDER BY origin,slot,item_guid", CONNECTION_SYNCH);
        PrepareStatement(SelectOperation,
            "SELECT job_id,operation_payload FROM ff_preparation_events WHERE operation_id=?", CONNECTION_SYNCH);
        PrepareStatement(SelectHistory, "SELECT event_id,revision,attempt,event_code,from_state,to_state,UNIX_TIMESTA"
            "MP(occurred_at),actor_kind,actor_account_id,source,reason,operation_id FROM "
            "ff_preparation_events WHERE job_id=? AND event_id<? ORDER BY event_id DESC L"
            "IMIT ?", CONNECTION_SYNCH);
    }
};

class JobPool final : public ModuleDatabasePool
{
public:
    PreparedStatement<Connection>* GetPreparedStatement(uint32 index)
    {
        return new PreparedStatement<Connection>(index,GetPreparedStatementParamCount(index));
    }
protected:
    MySQLConnection* CreateConnection(MySQLConnectionInfo& info) override
    {
        return new Connection(info);
    }
};
using JobTransaction = std::shared_ptr<Transaction<Connection>>;

JobPool Jobs;
bool DatabaseReady = false;
bool Enabled = false;
bool AllowBots = false;
bool SkipDeathKnightIntro = false;
bool Riding = false;
bool Mounts = false;
bool TaxiProfile = false;
bool Relocate = false;
bool Gems = false;
bool Enchants = false;
bool OptimizeStats = true;
bool RequireStatCaps = false;
std::array<uint8,3> EnemyDifferences{2,2,3};
struct EnhancementPolicy { bool Gems; bool Enchants; uint32 EnchantCap; uint32 GemQuality; uint32 GemLevel; };
std::map<std::tuple<uint8,Gear,uint8>,EnhancementPolicy> EnhancementProfiles;
uint32 Tick = 0;
uint32 JobsPerTick = 1;
uint32 MaxLoadedJobs = 128;
uint32 WorkerCursor = 0;
std::array<uint32,3> NormalCaps{65,115,219};
std::array<uint32,3> HeroicCaps{0,125,232};
std::array<uint32,3> PreRaidCaps{85,125,264};
std::array<std::unordered_set<uint32>,3> NormalMaps;
std::array<std::unordered_set<uint32>,3> HeroicMaps;
uint8 PreRaidSources = Normal | Heroic | Quest | Craft | Vendor;

struct Job
{
    uint32 Id = 0;
    uint32 Account = 0;
    uint32 Guid = 0;
    Request Preparation;
    std::string Payload;
    std::string State;
    std::string Error;
    std::string Report;
    uint64 Created = 0;
    std::string Snapshot;
    uint8 Class = 0;
    std::string Spec;
    std::string Origin;
    uint32 Revision = 0;
    uint32 Attempts = 0;
    uint64 Updated = 0;
    uint64 Changed = 0;
    uint64 Bound = 0;
    uint64 Used = 0;
    uint64 Completed = 0;
    uint64 Cancelled = 0;
    std::string Wait;
    std::string AccountName;
    std::string CharacterName;
    uint64 Birth = 0;
    bool HistoryComplete = false;
    uint64 HistoryFrom = 0;
};

std::map<uint32,Job> Active;
std::unordered_set<uint32> Mutating;

// Item sources, independently recorded for each expansion. Item level alone is
// never accepted as proof that an item belongs to a content profile.
std::unordered_map<uint32,std::array<uint8,3>> Sources;

struct LootRow { uint32 Item; uint32 Reference; uint16 Mode; };
using LootTable = std::unordered_map<uint32,std::vector<LootRow>>;
using Plan = Blueprint;
struct EnchantSource
{
    uint8 Expansion;
    uint32 Rank;
    int32 ItemClass;
    uint32 Subclasses;
    uint32 InventoryTypes;
    uint32 MinimumLevel;
    uint32 MaximumItemLevel;
};
std::unordered_map<uint32,std::vector<EnchantSource>> EnchantSources;
std::vector<uint32> CraftGems;

std::string JsonEscape(std::string const& text)
{
    std::string result;
    for (unsigned char ch : text)
    {
        if (ch == '"' || ch == '\\')
            result += '\\';
        if (ch >= 32)
            result += char(ch);
    }
    return result;
}

void Reply(ChatHandler* handler, bool json, bool ok, std::string const& state, std::string const& message, uint32 id = 0)
{
    if (json)
        handler->SendSysMessage(Acore::StringFormat("{{\"ok\":{},\"jobId\":{},\"status\":\"{}\",\"errorCode\":\"{}\",\"message\":"
            "\"{}\"}}", ok ? "true" : "false", id, JsonEscape(state),ok ? "" : state == "AMBIGUOUS_REFERENCE" ||
            state == "DB_FAILURE" ? state.c_str() : state == "conflict" ? "REQUEST_CONFLICT" : state == "busy" ?
            "TARGET_BUSY" : state == "unavailable" ? "MODULE_UNAVAILABLE" : "INVALID_ARGUMENT",JsonEscape(message)));
    else
        handler->SendSysMessage(Acore::StringFormat("FastForward{}: {} {}", id ? " #" + std::to_string(id) : "", state, message));
}

std::string Timestamp(uint64 value)
{
    if (!value)
        return "null";

    std::time_t const time = value;
    std::tm result{};
    gmtime_r(&time,&result);
    char text[32];
    std::strftime(text,sizeof(text),"%Y-%m-%dT%H:%M:%SZ",&result);
    return '"' + std::string(text) + '"';
}

bool HasItems(Job const& job)
{
    auto* query = Jobs.GetPreparedStatement(CountItems);
    query->SetData(0,job.Id);
    auto result = Jobs.Query(query);
    return !result || result->Fetch()[0].Get<uint64>() != 0;
}

bool UnusedProof(Job const& job)
{
    return job.State == "failed" && !JobUsed(job.State,job.Used) && job.HistoryComplete &&
        JobUnusedProof(job.State,job.Used,job.HistoryComplete,HasItems(job));
}

bool FreeTarget(Job const& job)
{
    auto* query = Jobs.GetPreparedStatement(CountTarget);
    query->SetData(0,job.Guid ? "c:" + std::to_string(job.Guid) :
        "r:" + std::to_string(job.Account) + ':' + std::to_string(job.Class));
    query->SetData(1,job.Id);
    auto row = Jobs.Query(query);
    return row && row->Fetch()[0].Get<uint64>() == 0;
}

bool RetryProof(Job const& job);

bool RestoreProof(Job const& job)
{
    Blueprint plan;
    return job.State == "expired" && !job.Guid && !job.Used && job.Origin == "reservation" &&
        !HasItems(job) && FreeTarget(job) && DecodeBlueprint(job.Snapshot,plan) && plan.Equipment.empty();
}

std::string JobMetadata(Job const& job)
{
    std::string accountName = job.AccountName;
    bool const accountPresent = AccountMgr::GetName(job.Account,accountName);
    std::string characterName = job.CharacterName;
    auto const* character = job.Guid ? sCharacterCache->GetCharacterCacheByGuid(
        ObjectGuid::Create<HighGuid::Player>(job.Guid)) : nullptr;
    if (character && character->AccountId == job.Account)
        characterName = character->Name;

    return Acore::StringFormat(
        "\"accountId\":{},\"accountName\":\"{}\",\"accountNameAtCreate\":\"{}\",\"accountMissing\":{},"
        "\"characterName\":\"{}\",\"characterNameAtBind\":\"{}\",\"characterMissing\":{},"
        "\"class\":{},\"origin\":\"{}\",\"used\":{},\"revision\":{},\"attemptCount\":{},"
        "\"createdAt\":{},\"updatedAt\":{},\"stateChangedAt\":{},\"boundAt\":{},\"usedAt\":{},"
        "\"completedAt\":{},\"cancelledAt\":{},\"expiresAt\":null,\"neverExpires\":true,"
        "\"waitReason\":\"{}\",\"historyComplete\":{},\"historyAvailableFrom\":{}",
        job.Account,JsonEscape(accountName),JsonEscape(job.AccountName),accountPresent ? "false" : "true",
        JsonEscape(characterName),JsonEscape(job.CharacterName),job.Guid && !character ? "true" : "false",
        job.Class,job.Origin,JobUsed(job.State,job.Used) ? "true" : "false",job.Revision,job.Attempts,
        Timestamp(job.Created),Timestamp(job.Updated),Timestamp(job.Changed),Timestamp(job.Bound),Timestamp(job.Used),
        Timestamp(job.Completed),Timestamp(job.Cancelled),JsonEscape(job.Wait),job.HistoryComplete ? "true" : "false",
        Timestamp(job.HistoryFrom));
}

void ReplySummary(ChatHandler* handler, Job const& job)
{
    std::string name = job.AccountName;
    AccountMgr::GetName(job.Account,name);
    Reply(handler,false,true,job.State,
        Acore::StringFormat("account={}({}) origin={} used={} class={} spec={} level={} gear={} character"
        "={}({})",
        name,job.Account,job.Origin,JobUsed(job.State,job.Used),job.Class,job.Spec,job.Preparation.Level,
        GearName(job.Preparation.Equipment),job.Guid ? job.CharacterName : "awaiting new character",job.Guid),job.Id);
    handler->SendSysMessage("  request-id=" + job.Preparation.RequestId + " created=" + Timestamp(job.Created) +
        " updated=" + Timestamp(job.Updated) + " wait=" + job.Wait + " " + job.Error);
}

void ReplyJob(ChatHandler* handler, Job const& job, bool json, std::string const& operation = {})
{
    if (!json)
    {
        ReplySummary(handler,job);
        if (!operation.empty())
            handler->SendSysMessage("  operation-id=" + operation);

        handler->SendSysMessage("  " + job.Report);
        return;
    }
    Blueprint plan;
    bool const snapshot = DecodeBlueprint(job.Snapshot,plan);
    auto const* spec = job.Preparation.Specialization;
    std::string result = Acore::StringFormat("{{\"ok\":{},\"requestId\":\"{}\",\"jobId\":{},\"status\":\"{}\",\"characterGuid\":{},\"level\":{},\"gear\":\"{}\",\"raid\":\"{}\",\"role\":\"{}\",\"spec\":\"{}.{}\",\"planHash\":\"{}\",\"errorCode\":\"{}\",\"error\":\"{}\",\"items\":[",job.State == "failed" ? "false" : "true",JsonEscape(job.Preparation.RequestId),job.Id,JsonEscape(job.State),job.Guid,job.Preparation.Level,GearName(job.Preparation.Equipment),JsonEscape(job.Preparation.Raid),spec ? RoleName(spec->CombatRole) : "",spec ? spec->ClassName : "",spec ? spec->Name : "",snapshot ? plan.Fingerprint : 0,job.State == "failed" ? "PREPARATION_FAILED" : job.Error.empty() ? "" : "TARGET_BUSY",JsonEscape(job.Error));
    bool first = true;
    for (auto const& item : plan.Equipment)
    {
        if (!first) result += ',';
        first = false;
        result += Acore::StringFormat("{{\"slot\":{},\"item\":{},\"source\":{}}}",item.Slot,item.Entry,item.Source);
    }
    result += "],\"talents\":[";
    first = true;
    for (auto const& talent : plan.Talents)
    {
        if (!first) result += ',';
        first = false;
        result += Acore::StringFormat("{{\"talent\":{},\"rank\":{}}}",talent.Id,talent.Rank + 1);
    }
    result += Acore::StringFormat("],\"statReady\":{},\"stats\":{{\"enemyLevel\":{},\"hitTarget\":{},\"hit\":{},\"expertiseTarget\":{},\"expertise\":{},\"defenseTarget\":{},\"defense\":{}}},\"enhancements\":[",plan.ActualHit >= plan.HitTarget && plan.ActualExpertise >= plan.ExpertiseTarget && plan.ActualDefense >= plan.DefenseTarget ? "true" : "false",plan.EnemyLevel,plan.HitTarget,plan.ActualHit,plan.ExpertiseTarget,plan.ActualExpertise,plan.DefenseTarget,plan.ActualDefense);
    first = true;
    for (auto const& enchant : plan.Enhancements)
    {
        if (!first) result += ',';
        first = false;
        result += Acore::StringFormat("{{\"slot\":{},\"enchantmentSlot\":{},\"enchantment\":{},\"gem\":{}}}",enchant.Slot,enchant.EnchantmentSlot,enchant.Enchantment,enchant.Gem);
    }
    result += Acore::StringFormat("],\"travel\":{{\"policy\":{},\"riding\":{},\"mountSpells\":[",
        plan.Travel.Policy,plan.Riding ? "true" : "false");
    first = true;
    for (auto spell : plan.Travel.Spells)
    {
        if (!first) result += ',';
        first = false;
        result += std::to_string(spell);
    }
    result += "],\"taxiNodes\":[";
    first = true;
    for (auto node : plan.Travel.Nodes)
    {
        if (!first) result += ',';
        first = false;
        result += std::to_string(node);
    }
    result += Acore::StringFormat("],\"destination\":\"{}\",\"homebind\":\"preserved\",\"relocationPending\":{}}},\"notes\":\"{}\",\"itemJournal\":[",
        CityArrival(plan.Travel.City).Name,job.State == "relocating" ? "true" : "false",JsonEscape(job.Report));
    first = true;
    if (job.Id && (job.State == "completed" || job.State == "relocating") && DatabaseReady)
    {
        auto* journal = Jobs.GetPreparedStatement(SelectItems);
        journal->SetData(0,job.Id);
        if (auto rows = Jobs.Query(journal))
            do
            {
                auto* fields = rows->Fetch();
                if (!first) result += ',';
                first = false;
                result += Acore::StringFormat("{{\"guid\":{},\"item\":{},\"slot\":{},\"origin\":{}}}",fields[0].Get<uint32>(),fields[1].Get<uint32>(),fields[2].Get<uint8>(),fields[3].Get<uint8>());
            } while (rows->NextRow());
    }
    result += "]," + JobMetadata(job) + Acore::StringFormat(
        ",\"operationId\":\"{}\",\"blueprintVersion\":{},\"canCancel\":{},\"canRetry\":{},\"canRestore\":{}}}",
        JsonEscape(operation),snapshot ? plan.Version : 0,(CanCancel(job.State) || UnusedProof(job)) ? "true" : "false",
        RetryProof(job) ? "true" : "false",RestoreProof(job) ? "true" : "false");
    handler->SendSysMessage(result);
}

Job ReadJob(Field* fields)
{
    Job job;
    job.Id = fields[0].Get<uint32>();
    job.Preparation.RequestId = fields[1].Get<std::string>();
    job.Payload = fields[2].Get<std::string>();
    job.Account = fields[3].Get<uint32>();
    job.Guid = fields[4].Get<uint32>();
    uint8 const classId = fields[5].Get<uint8>();
    job.Class = classId;
    job.Preparation.Level = fields[6].Get<uint8>();
    job.Preparation.Equipment = Gear(fields[7].Get<uint8>());
    auto const specName = fields[8].Get<std::string>();
    job.Spec = specName;
    for (auto const& spec : Specs())
        if (spec.Class == classId && spec.Name == specName)
            job.Preparation.Specialization = &spec;
    job.State = fields[9].Get<std::string>();
    job.Error = fields[10].Get<std::string>();
    job.Report = fields[11].Get<std::string>();
    job.Created = fields[12].Get<uint64>();
    job.Snapshot = fields[13].Get<std::string>();
    job.Origin = fields[14].Get<std::string>();
    job.Revision = fields[15].Get<uint32>();
    job.Attempts = fields[16].Get<uint32>();
    auto timestamp = [fields](uint8 index) { return fields[index].IsNull() ? uint64(0) : fields[index].Get<uint64>(); };
    job.Updated = timestamp(17);
    job.Changed = timestamp(18);
    job.Bound = timestamp(19);
    job.Used = timestamp(20);
    job.Completed = timestamp(21);
    job.Cancelled = timestamp(22);
    job.Wait = fields[23].Get<std::string>();
    job.AccountName = fields[24].Get<std::string>();
    job.CharacterName = fields[25].Get<std::string>();
    job.Birth = timestamp(26);
    job.HistoryComplete = fields[27].Get<bool>();
    job.HistoryFrom = timestamp(28);
    if (job.Preparation.Equipment == Gear::PreRaid)
        job.Preparation.Raid = job.Preparation.Level == 80 ? "icc" : job.Preparation.Level == 70 ? "karazhan" : "molten-core";
    return job;
}

bool ReadStored(uint32 id, Job& job)
{
    auto* query = Jobs.GetPreparedStatement(SelectRequest);
    query->SetData(0,"");
    query->SetData(1,id);
    if (auto rows = Jobs.Query(query))
    {
        job = ReadJob(rows->Fetch());
        return true;
    }
    return false;
}

struct Actor
{
    std::string Kind = "system";
    uint32 Account = 0;
    std::string Source = "worker";
};

Actor Operator(ChatHandler* handler)
{
    auto* session = handler->GetSession();
    return session ? Actor{"admin",session->GetAccountId(),"in_game"} : Actor{"console_or_soap",0,"console_or_soap"};
}

bool Commit(JobTransaction const& transaction)
{
    auto result = Jobs.AsyncCommitTransaction(transaction);
    return result.m_future.get();
}

std::string TargetKey(Job const& job)
{
    return job.Guid ? "c:" + std::to_string(job.Guid) :
        "r:" + std::to_string(job.Account) + ':' + std::to_string(job.Class);
}

// Every writer first inserts revision N+1. A stale revision conflicts with its existing
// unique audit row and rolls back the WHOLE transaction, including character saves.
bool Persist(Job& job, Job next, std::string const& event, Actor const& actor = {},
    std::string const& reason = {}, std::string const& operation = {}, std::string const& payload = {},
    bool unusedProof = false)
{
    if (!JobTransition(job.State,next.State,unusedProof))
        return false;

    auto transaction = std::make_shared<Transaction<Connection>>();
    auto* audit = Jobs.GetPreparedStatement(InsertEvent);
    audit->SetData(0,job.Id);
    audit->SetData(1,job.Revision + 1);
    audit->SetData(2,next.Attempts);
    audit->SetData(3,event);
    audit->SetData(4,job.State);
    audit->SetData(5,next.State);
    audit->SetData(6,actor.Kind);
    audit->SetData(7,actor.Account);
    audit->SetData(8,actor.Source);
    audit->SetData(9,reason.substr(0,512));
    audit->SetData(10,operation);
    audit->SetData(11,payload);
    transaction->Append(audit);
    auto* update = Jobs.GetPreparedStatement(UpdateState);
    update->SetData(0,next.State);
    update->SetData(1,next.Guid);
    update->SetData(2,next.State);
    update->SetData(3,next.State);
    update->SetData(4,next.State);
    update->SetData(5,next.Error.substr(0,2048));
    update->SetData(6,next.Wait);
    update->SetData(7,next.Guid);
    update->SetData(8,next.CharacterName);
    update->SetData(9,next.Birth);
    update->SetData(10,next.Attempts);
    update->SetData(11,next.Report);
    update->SetData(12,next.Snapshot);
    Blueprint plan;
    update->SetData(13,DecodeBlueprint(next.Snapshot,plan) ? plan.Fingerprint : uint64(0));
    update->SetData(14,job.Id);
    update->SetData(15,job.Revision);
    transaction->Append(update);
    bool const ownsTarget = next.State == "reserved" || next.State == "queued" ||
        next.State == "applying" || next.State == "relocating";
    if (!ownsTarget || TargetKey(job) != TargetKey(next) || !JobOpen(job.State) || job.State == "failed")
    {
        auto* release = Jobs.GetPreparedStatement(DeleteLock);
        release->SetData(0,job.Id);
        transaction->Append(release);
        if (ownsTarget)
        {
            auto* acquire = Jobs.GetPreparedStatement(InsertLock);
            acquire->SetData(0,TargetKey(next));
            acquire->SetData(1,job.Id);
            transaction->Append(acquire);
        }
    }
    bool const committed = Commit(transaction);
    // Refresh on both outcomes; never turn a failed ACK into a successful command.
    if (!ReadStored(job.Id,job) && committed)
    {
        next.Revision++;
        job = std::move(next);
    }
    return committed;
}

bool State(Job& job, std::string const& state, std::string const& error = {}, std::string const& wait = "target_busy")
{
    Job next = job;
    next.State = state;
    next.Error = error;
    next.Wait = state == "queued" && !error.empty() ? wait : "";
    std::string const event = state == job.State ? "waiting_reason_changed" : state == "applying" ?
        "applying_started" : state == "completed" ? "relocation_completed" : state == "failed" ? "failed" :
            "recovered_after_restart";
    if (state == "applying")
        ++next.Attempts;

    return Persist(job,std::move(next),event,{},error);
}

void LoadJobs()
{
    Active.clear();
    auto* query = Jobs.GetPreparedStatement(SelectAll);
    query->SetData(0,WorkerCursor);
    query->SetData(1,MaxLoadedJobs);
    auto result = Jobs.Query(query);
    if (!result)
    {
        WorkerCursor = 0;
        return;
    }
    do
    {
        auto job = ReadJob(result->Fetch());
        Active.emplace(job.Id,std::move(job));
    } while (result->NextRow());
}

bool Identity(Job const& job, Player* player = nullptr)
{
    auto* query = Jobs.GetPreparedStatement(SelectIdentity);
    query->SetData(0,job.Guid);
    auto result = Jobs.Query(query);
    if (!result || !job.Birth)
        return false;

    auto* fields = result->Fetch();
    return BindingIdentity(job.Account,job.Class,job.Birth,fields[0].Get<uint32>(),
        fields[1].Get<uint8>(),fields[2].Get<uint64>()) && (!player || (player->GetSession()->GetAccountId() ==
            job.Account &&
        player->getClass() == job.Class && player->GetGUID().GetCounter() == job.Guid));
}

bool RetryProof(Job const& job)
{
    return UnusedProof(job) && Identity(job) && FreeTarget(job);
}

void ExpandLoot(uint32 lootId, LootTable const& table, LootTable const& references, uint8 expansion, uint8 source, uint16 mode, std::unordered_set<uint32>& visited, uint32 onlyItem = 0)
{
    if (&table == &references && !visited.insert(lootId).second)
        return;
    auto const found = table.find(lootId);
    if (found == table.end())
        return;
    for (auto const& row : found->second)
    {
        if (!(row.Mode & mode))
            continue;
        if (row.Reference)
            ExpandLoot(row.Reference, references, references, expansion, source, mode, visited,onlyItem);
        else if (row.Item && (!onlyItem || row.Item == onlyItem))
            Sources[row.Item][expansion] |= source;
    }
}

void LoadLootTable(char const* sql, LootTable& rows)
{
    // Constant startup-only world queries. Request data never enters SQL here.
    if (auto result = WorldDatabase.Query(sql))
        do
        {
            auto* fields = result->Fetch();
            rows[fields[0].Get<uint32>()].push_back({fields[1].Get<uint32>(),
                NormalizeLootReference(fields[2].Get<int32>()), fields[3].Get<uint16>()});
        } while (result->NextRow());
}

void CollectEnchants(uint32 spellId, uint8 expansion, uint32 rank, uint8 depth = 0)
{
    auto const* spell = sSpellMgr->GetSpellInfo(spellId);
    if (!spell || depth > 2)
        return;
    for (auto const& effect : spell->GetEffects())
    {
        if (effect.Effect == SPELL_EFFECT_ENCHANT_ITEM)
            EnchantSources[effect.MiscValue].push_back({expansion,rank,spell->EquippedItemClass,uint32(spell->EquippedItemSubClassMask),uint32(spell->EquippedItemInventoryTypeMask),spell->HasAttribute(SPELL_ATTR2_ALLOW_LOW_LEVEL_BUFF) ? 0u : spell->BaseLevel,depth ? spell->MaxLevel : 0u});
        if (HasExplicitCraftOutput(effect.Effect,effect.ItemType))
            if (auto const* item = sObjectMgr->GetItemTemplate(effect.ItemType))
                for (auto const& use : item->Spells)
                    if (use.SpellId > 0)
                        CollectEnchants(use.SpellId,expansion,rank,depth + 1);
    }
}

void LoadSources()
{
    Sources.clear();
    EnchantSources.clear();
    LootTable creatures, objects, references;
    LoadLootTable("SELECT Entry,Item,Reference,LootMode FROM creature_loot_template", creatures);
    LoadLootTable("SELECT Entry,Item,Reference,LootMode FROM gameobject_loot_template", objects);
    LoadLootTable("SELECT Entry,Item,Reference,LootMode FROM reference_loot_template", references);
    auto result = WorldDatabase.Query("SELECT DISTINCT ct.lootid,c.map,0,c.spawnMask,ct.difficulty_entry_1 FROM creature c JOIN creature_template ct ON ct.entry=c.id WHERE ct.lootid<>0 UNION SELECT DISTINCT hc.lootid,c.map,1,c.spawnMask,ct.difficulty_entry_1 FROM creature c JOIN creature_template ct ON ct.entry=c.id JOIN creature_template hc ON hc.entry=ct.difficulty_entry_1 WHERE hc.lootid<>0 AND (c.spawnMask & 2)<>0");
    if (result)
        do
        {
            auto* fields = result->Fetch();
            auto const* map = sMapStore.LookupEntry(fields[1].Get<uint32>());
            if (!map || !map->IsNonRaidDungeon() || map->Expansion() > 2)
                continue;
            bool const heroic = fields[2].Get<uint8>() != 0;
            uint8 const spawnMask = fields[3].Get<uint8>();
            bool const allowNormal = SourceMapAllowed(NormalMaps[map->Expansion()],map->MapID);
            bool const allowHeroic = SourceMapAllowed(HeroicMaps[map->Expansion()],map->MapID);
            std::unordered_set<uint32> visited;
            if ((heroic && allowHeroic) || (!heroic && (spawnMask & 1) && allowNormal))
                ExpandLoot(fields[0].Get<uint32>(), creatures, references, uint8(map->Expansion()), heroic ? Heroic : Normal, 1, visited);
            bool const nativeHeroic = GetMapDifficultyData(map->MapID,DUNGEON_DIFFICULTY_HEROIC) != nullptr;
            if (!heroic && nativeHeroic && allowHeroic && !fields[4].Get<uint32>() && (spawnMask & 2))
            {
                visited.clear();
                ExpandLoot(fields[0].Get<uint32>(), creatures, references, uint8(map->Expansion()), Heroic, 1, visited);
            }
            if (!heroic && nativeHeroic && allowHeroic && !fields[4].Get<uint32>() && (spawnMask & 2))
            {
                visited.clear();
                ExpandLoot(fields[0].Get<uint32>(), creatures, references, uint8(map->Expansion()), Heroic, 2, visited);
            }
        } while (result->NextRow());
    // Encounter credits also cover bosses summoned by native instance scripts
    // (for example Trial of the Champion), which have no creature spawn row.
    result = WorldDatabase.Query("SELECT entry,creditEntry FROM instance_encounters WHERE creditType=0");
    if (result)
        do
        {
            auto* fields = result->Fetch();
            auto const* encounter = sDungeonEncounterStore.LookupEntry(fields[0].Get<uint32>());
            auto const* map = encounter ? sMapStore.LookupEntry(encounter->mapId) : nullptr;
            auto const* creature = sObjectMgr->GetCreatureTemplate(fields[1].Get<uint32>());
            if (!map || !map->IsNonRaidDungeon() || map->Expansion() > 2 || !creature || encounter->difficulty > 1)
                continue;
            bool const heroic = encounter->difficulty == 1;
            auto const& maps = heroic ? HeroicMaps[map->Expansion()] : NormalMaps[map->Expansion()];
            if (!SourceMapAllowed(maps,map->MapID))
                continue;
            if (heroic && creature->DifficultyEntry[0])
                creature = sObjectMgr->GetCreatureTemplate(creature->DifficultyEntry[0]);
            if (!creature)
                continue;
            std::unordered_set<uint32> visited;
            ExpandLoot(creature->lootid,creatures,references,uint8(map->Expansion()),heroic ? Heroic : Normal,1,visited);
        } while (result->NextRow());
    result = WorldDatabase.Query("SELECT DISTINCT gt.data1,g.map,g.spawnMask FROM gameobject g JOIN gameobject_template gt ON gt.entry=g.id WHERE gt.type=3 AND gt.data1<>0");
    if (result)
        do
        {
            auto* fields = result->Fetch();
            auto const* map = sMapStore.LookupEntry(fields[1].Get<uint32>());
            if (!map || !map->IsNonRaidDungeon() || map->Expansion() > 2)
                continue;
            std::unordered_set<uint32> visited;
            uint8 const spawnMask = fields[2].Get<uint8>();
            bool const allowNormal = SourceMapAllowed(NormalMaps[map->Expansion()],map->MapID);
            bool const allowHeroic = SourceMapAllowed(HeroicMaps[map->Expansion()],map->MapID);
            if ((spawnMask & 1) && allowNormal)
                ExpandLoot(fields[0].Get<uint32>(), objects, references, uint8(map->Expansion()), Normal, 1, visited);
            bool const nativeHeroic = GetMapDifficultyData(map->MapID,DUNGEON_DIFFICULTY_HEROIC) != nullptr;
            if (nativeHeroic && allowHeroic && (spawnMask & 2))
            {
                visited.clear();
                ExpandLoot(fields[0].Get<uint32>(), objects, references, uint8(map->Expansion()), Heroic,1,visited);
            }
            if (nativeHeroic && allowHeroic && (spawnMask & 2))
            {
                visited.clear();
                ExpandLoot(fields[0].Get<uint32>(), objects, references, uint8(map->Expansion()), Heroic, 2, visited);
            }
        } while (result->NextRow());
    // Quest/craft/vendor sources supplement only pre-raid. Expansion ceilings
    // exclude later-expansion low-level rewards from level 60/70 profiles.
    auto addSupplement = [](uint32 entry, uint8 source, uint8 expansion)
    {
        auto const* item = sObjectMgr->GetItemTemplate(entry);
        if (!item)
            return;
        Sources[entry][expansion] |= source;
    };
    auto questSources = WorldDatabase.Query("SELECT DISTINCT cq.quest,c.map FROM creature_queststarter cq JOIN creature c ON c.id=cq.id UNION SELECT DISTINCT gq.quest,g.map FROM gameobject_queststarter gq JOIN gameobject g ON g.id=gq.id");
    if (questSources)
        do
    {
        auto* fields = questSources->Fetch();
        auto const* quest = sObjectMgr->GetQuestTemplate(fields[0].Get<uint32>());
        auto const* map = sMapStore.LookupEntry(fields[1].Get<uint32>());
        if (!quest || !map || map->Expansion() > 2 || map->IsRaid())
            continue;
        if (quest->IsRaidQuest(RAID_DIFFICULTY_10MAN_NORMAL))
            continue;
        for (auto entry : quest->RewardItemId)
            addSupplement(entry, Quest,uint8(map->Expansion()));
        for (auto entry : quest->RewardChoiceItemId)
            addSupplement(entry, Quest,uint8(map->Expansion()));
    } while (questSources->NextRow());
    // Scripted relic source anchor v1: Mor Grayhoof is summoned in LBRS, has
    // no creature spawn row and is not an instance_encounters credit. Native
    // boss_mor_grayhoof/blackrock_spire script binding + the actual loot graph
    // prove Idol of Rejuvenation22398; no other item/pool is added by this anchor.
    auto const* relicMap = sMapStore.LookupEntry(229);
    auto const* relicBoss = sObjectMgr->GetCreatureTemplate(16080);
    uint32 const relicScript = sObjectMgr->GetScriptId("boss_mor_grayhoof");
    if (relicMap && relicMap->IsNonRaidDungeon() && relicMap->Expansion() == 0
        && SourceMapAllowed(NormalMaps[0],229)
        && relicBoss && relicScript && relicBoss->ScriptID == relicScript)
    {
        std::unordered_set<uint32> visited;
        ExpandLoot(relicBoss->lootid,creatures,references,0,Normal,1,visited,22398);
    }
    // SkillLineAbility.MinSkillLineRank is 1 for ordinary recipe rows in 3.3.5a;
    // it is not the recipe's profession requirement. Use actual acquisition data.
    std::unordered_map<uint32,uint32> recipeRanks;
    auto rememberRank = [&recipeRanks](uint32 spellId, uint32 rank)
    {
        if (!spellId || !rank)
            return;
        auto found = recipeRanks.find(spellId);
        if (found == recipeRanks.end() || rank < found->second)
            recipeRanks[spellId] = rank;
    };
    if (auto trainers = WorldDatabase.Query("SELECT SpellId,ReqSkillRank FROM trainer_spell WHERE ReqSkillLine<>0 AND ReqSkillRank>0"))
        do
        {
            auto* fields = trainers->Fetch();
            rememberRank(fields[0].Get<uint32>(),fields[1].Get<uint32>());
        } while (trainers->NextRow());
    for (auto const& [entry,item] : *sObjectMgr->GetItemTemplateStore())
        if (item.Class == ITEM_CLASS_RECIPE && item.RequiredSkillRank)
            for (auto const& use : item.Spells)
                if (use.SpellId > 0)
                {
                    rememberRank(use.SpellId,item.RequiredSkillRank);
                    if (auto const* spell = sSpellMgr->GetSpellInfo(use.SpellId))
                        for (auto const& effect : spell->GetEffects())
                            if (effect.Effect == SPELL_EFFECT_LEARN_SPELL)
                                rememberRank(effect.TriggerSpell,item.RequiredSkillRank);
                }
    for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
    {
        auto const* ability = sSkillLineAbilityStore.LookupEntry(i);
        if (!ability)
            continue;
        auto const* skill = sSkillLineStore.LookupEntry(ability->SkillLine);
        if (!skill || skill->categoryId != SKILL_CATEGORY_PROFESSION)
            continue;
        auto const rank = recipeRanks.find(ability->Spell);
        if (rank == recipeRanks.end())
            continue;
        if (auto const* spell = sSpellMgr->GetSpellInfo(ability->Spell))
        {
            uint8 const expansion = rank->second > 375 ? 2 : rank->second > 300 ? 1 : 0;
            CollectEnchants(ability->Spell,expansion,rank->second);
            for (auto const& effect : spell->GetEffects())
                if (HasExplicitCraftOutput(effect.Effect,effect.ItemType))
                    addSupplement(effect.ItemType, Craft,expansion);
        }
    }
    // Only PvE emblem currencies are accepted; honor/arena vendors are excluded.
    // Their cost is NOT charged by a preparation operation.
    if (auto vendors = WorldDatabase.Query("SELECT DISTINCT item,ExtendedCost FROM npc_vendor WHERE item>0"))
        do
        {
            auto* fields = vendors->Fetch();
            auto const* cost = sItemExtendedCostStore.LookupEntry(fields[1].Get<uint32>());
            if (!cost || cost->reqhonorpoints || cost->reqarenapoints || cost->reqpersonalarenarating)
                continue;
            bool valid = false;
            uint8 expansion = 1;
            for (uint32 currency : cost->reqitem)
            {
                if (currency && currency != 29434 && currency != 40752 && currency != 40753 && currency != 45624 && currency != 47241 && currency != 49426)
                {
                    valid = false;
                    break;
                }
                valid |= currency != 0;
                if (currency && currency != 29434)
                    expansion = 2;
            }
            if (valid)
                addSupplement(fields[0].Get<uint32>(), Vendor,expansion);
        } while (vendors->NextRow());
    CraftGems.clear();
    for (auto const& [entry,source] : Sources)
        if (auto const* item = sObjectMgr->GetItemTemplate(entry))
            if (item->GemProperties && ((source[0] | source[1] | source[2]) & Craft))
                CraftGems.push_back(entry);
    std::sort(CraftGems.begin(),CraftGems.end());
    LOG_INFO("module.fastforward", "Prepared provenance catalog for {} items, {} crafted gems and {} enchantments",Sources.size(),CraftGems.size(),EnchantSources.size());
}

bool PlanTalents(Request const& request, std::vector<TalentStep>& result, std::string& error)
{
    if (std::abs(sWorld->getRate(RATE_TALENT) - 1.0f) > .001f)
    {
        error = "Preparation templates require the standard 1.0 talent-point rate. No character changes made.";
        return false;
    }
    auto const& spec = *request.Specialization;
    struct Allocation { TalentEntry const* Talent; uint8 Wanted; };
    std::vector<Allocation> wanted;
    // Start with the actual lower-level build, then finish the same specialization
    // from its higher-level template. Never allocate a level-80 build at level 60.
    for (uint32 level = 60; level <= 80; ++level)
    {
        if (level > request.Level && !wanted.empty() && level != 80)
            continue;
        auto const& rows = sPlayerbotAIConfig.ParsedSpecLinkOrder[spec.Class][spec.Template][level];
        for (auto const& row : rows)
        {
            if (row.size() < 4 || row[3] > 5)
                continue;
            for (uint32 id = 0; id < sTalentStore.GetNumRows(); ++id)
            {
                auto const* talent = sTalentStore.LookupEntry(id);
                if (!talent)
                    continue;
                auto const* tab = sTalentTabStore.LookupEntry(talent->TalentTab);
                if (tab && (tab->ClassMask & (1u << (spec.Class - 1))) && tab->tabpage == row[0] && talent->Row == row[1] && talent->Col == row[2])
                    wanted.push_back({talent,uint8(row[3])});
            }
        }
        // 60/70 templates have priority over their 80 continuation.
    }
    std::unordered_map<uint32,uint8> allocated;
    std::unordered_map<uint32,uint32> treePoints;
    uint32 const budget = request.Level - 9;
    for (uint32 pass = 0; pass < 100 && result.size() < budget; ++pass)
    {
        auto const before = result.size();
        for (auto const& allocation : wanted)
        {
            auto const* talent = allocation.Talent;
            auto& current = allocated[talent->TalentID];
            while (current < allocation.Wanted && result.size() < budget && talent->RankID[current] &&
                treePoints[talent->TalentTab] >= talent->Row * 5 &&
                TalentPrerequisiteSatisfied(talent->DependsOn && sTalentStore.LookupEntry(talent->DependsOn),allocated[talent->DependsOn],talent->DependsOnRank))
            {
                result.push_back({talent->TalentID,current++});
                ++treePoints[talent->TalentTab];
            }
        }
        if (before == result.size())
            break;
    }
    if (result.size() != budget)
    {
        error = Acore::StringFormat("Configured Playerbots PvE template cannot allocate all {} points (planned {}). No changes made.", budget, result.size());
        return false;
    }
    uint32 primary = 0;
    uint8 const expectedTab = spec.Class == 11 && spec.Template == 3 ? 1 : spec.Template;
    for (auto const& [id,points] : treePoints)
        if (auto const* tab = sTalentTabStore.LookupEntry(id))
            if (tab->tabpage == expectedTab)
                primary += points;
    if (primary * 2 <= budget)
    {
        error = "The configured talent template's primary tree does not match the requested specialization.";
        return false;
    }
    return true;
}

bool SlotMatches(uint8 slot, ItemTemplate const& item, Spec const& spec)
{
    static std::array<uint32,19> const types = {INVTYPE_HEAD,INVTYPE_NECK,INVTYPE_SHOULDERS,INVTYPE_BODY,INVTYPE_CHEST,INVTYPE_WAIST,INVTYPE_LEGS,INVTYPE_FEET,INVTYPE_WRISTS,INVTYPE_HANDS,INVTYPE_FINGER,INVTYPE_FINGER,INVTYPE_TRINKET,INVTYPE_TRINKET,INVTYPE_CLOAK,INVTYPE_WEAPONMAINHAND,INVTYPE_WEAPONOFFHAND,INVTYPE_RANGED,INVTYPE_TABARD};
    auto const type = item.InventoryType;
    if (slot == EQUIPMENT_SLOT_CHEST && type == INVTYPE_ROBE)
        return true;
    if (slot == EQUIPMENT_SLOT_MAINHAND)
    {
        bool const shield = spec.Class == 2 && spec.CombatRole != Role::Damage || spec.Class == 1 && spec.CombatRole == Role::Tank || spec.Class == 7 && spec.Caster;
        bool const twoHand = !spec.Caster && !spec.DualWield && !shield;
        if (twoHand)
            return type == INVTYPE_2HWEAPON;
        if (spec.Class == 1 && spec.DualWield)
            return type == INVTYPE_2HWEAPON && TitanGripWeaponSubclass(item.SubClass);
        // Casters use a 1H weapon + offhand (shields for paladin/shaman).
        return type == INVTYPE_WEAPON || type == INVTYPE_WEAPONMAINHAND;
    }
    if (slot == EQUIPMENT_SLOT_OFFHAND)
    {
        if (spec.Class == 1 && spec.CombatRole == Role::Tank || spec.Class == 2 && spec.CombatRole != Role::Damage || spec.Class == 7 && spec.Caster)
            return type == INVTYPE_SHIELD;
        if (spec.DualWield)
        {
            if (spec.Class == 1)
                return type == INVTYPE_2HWEAPON && TitanGripWeaponSubclass(item.SubClass);
            return type == INVTYPE_WEAPON || type == INVTYPE_WEAPONOFFHAND;
        }
        return spec.Caster && type == INVTYPE_HOLDABLE;
    }
    if (slot == EQUIPMENT_SLOT_RANGED)
        return type == INVTYPE_RANGED || type == INVTYPE_RANGEDRIGHT || type == INVTYPE_THROWN || type == INVTYPE_RELIC;
    return type == types[slot];
}

bool ClassEquipment(ItemTemplate const& item, Spec const& spec)
{
    if (!(item.AllowableClass & (1u << (spec.Class - 1))))
        return false;
    if (item.Class == ITEM_CLASS_ARMOR)
    {
        uint32 const armor = spec.Class == 1 || spec.Class == 2 || spec.Class == 6 ? ITEM_SUBCLASS_ARMOR_PLATE :
            spec.Class == 3 || spec.Class == 7 ? ITEM_SUBCLASS_ARMOR_MAIL : spec.Class == 4 || spec.Class == 11 ? ITEM_SUBCLASS_ARMOR_LEATHER : ITEM_SUBCLASS_ARMOR_CLOTH;
        if (RequiresBodyArmorClass(item.InventoryType) && item.SubClass >= ITEM_SUBCLASS_ARMOR_CLOTH && item.SubClass <= ITEM_SUBCLASS_ARMOR_PLATE && item.SubClass != armor)
            return false;
        if (item.InventoryType == INVTYPE_RELIC)
            return (spec.Class == 2 && item.SubClass == ITEM_SUBCLASS_ARMOR_LIBRAM) || (spec.Class == 6 && item.SubClass == ITEM_SUBCLASS_ARMOR_SIGIL) || (spec.Class == 7 && item.SubClass == ITEM_SUBCLASS_ARMOR_TOTEM) || (spec.Class == 11 && item.SubClass == ITEM_SUBCLASS_ARMOR_IDOL);
        return true;
    }
    if (item.Class != ITEM_CLASS_WEAPON)
        return false;
    uint32 mask = 0;
    auto bit = [](uint32 subclass) { return 1u << subclass; };
    switch (spec.Class)
    {
        case 1: mask = 0x7FFFF; break;
        case 2: mask = bit(0)|bit(1)|bit(4)|bit(5)|bit(6)|bit(7)|bit(8); break;
        case 3: mask = bit(0)|bit(1)|bit(2)|bit(3)|bit(6)|bit(7)|bit(8)|bit(10)|bit(13)|bit(15)|bit(18); break;
        case 4: mask = bit(0)|bit(2)|bit(3)|bit(4)|bit(7)|bit(13)|bit(15)|bit(16)|bit(18); break;
        case 5: mask = bit(4)|bit(10)|bit(15)|bit(19); break;
        case 6: mask = bit(0)|bit(1)|bit(4)|bit(5)|bit(6)|bit(7)|bit(8); break;
        case 7: mask = bit(0)|bit(1)|bit(4)|bit(5)|bit(10)|bit(13)|bit(15); break;
        case 8: case 9: mask = bit(7)|bit(10)|bit(15)|bit(19); break;
        case 11: mask = bit(4)|bit(5)|bit(6)|bit(10)|bit(13)|bit(15); break;
    }
    if (!(mask & bit(item.SubClass)))
        return false;
    if (spec.Class == 1 && item.SubClass == ITEM_SUBCLASS_WEAPON_WAND)
        return false;
    if (spec.Class == 4 && (std::string(spec.Name) == "assassination" || std::string(spec.Name) == "subtlety") && item.InventoryType != INVTYPE_THROWN && item.InventoryType != INVTYPE_RANGED && item.InventoryType != INVTYPE_RANGEDRIGHT)
        return item.SubClass == ITEM_SUBCLASS_WEAPON_DAGGER;
    return true;
}

double StatWeight(uint32 type, Spec const& spec);

double PassiveRatingWeight(uint32 mask, Spec const& spec)
{
    if (mask & ((1u << CR_CRIT_TAKEN_MELEE) | (1u << CR_CRIT_TAKEN_RANGED) | (1u << CR_CRIT_TAKEN_SPELL)))
        return -100; // Resilience is not a PvE preparation stat.
    CombatRating const hit = spec.Caster ? CR_HIT_SPELL : spec.Class == 3 ? CR_HIT_RANGED : CR_HIT_MELEE;
    CombatRating const crit = spec.Caster ? CR_CRIT_SPELL : spec.Class == 3 ? CR_CRIT_RANGED : CR_CRIT_MELEE;
    CombatRating const haste = spec.Caster ? CR_HASTE_SPELL : spec.Class == 3 ? CR_HASTE_RANGED : CR_HASTE_MELEE;
    std::array<std::pair<CombatRating,uint32>,9> const ratings = {{{CR_DEFENSE_SKILL,ITEM_MOD_DEFENSE_SKILL_RATING},
        {CR_DODGE,ITEM_MOD_DODGE_RATING},{CR_PARRY,ITEM_MOD_PARRY_RATING},{CR_BLOCK,ITEM_MOD_BLOCK_RATING},
        {hit,ITEM_MOD_HIT_RATING},{crit,ITEM_MOD_CRIT_RATING},{haste,ITEM_MOD_HASTE_RATING},
        {CR_EXPERTISE,ITEM_MOD_EXPERTISE_RATING},{CR_ARMOR_PENETRATION,ITEM_MOD_ARMOR_PENETRATION_RATING}}};
    double weight = 0;
    for (auto const& [rating,type] : ratings)
        if (mask & (1u << rating))
            weight += StatWeight(type,spec);
    return weight;
}

double SpellScore(uint32 spellId, Spec const& spec, uint8 depth = 0)
{
    auto const* spell = sSpellMgr->GetSpellInfo(spellId);
    if (!spell || depth > 3)
        return 0;
    double score = 0;
    for (auto const& effect : spell->GetEffects())
    {
        double weight = 0;
        bool const enemyTarget = effect.TargetA.GetCheckType() == TARGET_CHECK_ENEMY || effect.TargetB.GetCheckType() == TARGET_CHECK_ENEMY;
        switch (effect.ApplyAuraName)
        {
            case SPELL_AURA_MOD_RATING: weight = PassiveRatingWeight(uint32(effect.MiscValue),spec); break;
            case SPELL_AURA_PERIODIC_DAMAGE: weight = OffensiveProcWeight(spec,enemyTarget); break;
            case SPELL_AURA_MOD_SKILL: weight = ValuesDefense(spec) && effect.MiscValue == SKILL_DEFENSE ? 8 : 0; break;
            case SPELL_AURA_MOD_SPELL_CRIT_CHANCE: weight = spec.Caster && spec.CombatRole != Role::Tank ? 12 : 0; break;
            case SPELL_AURA_MOD_WEAPON_CRIT_PERCENT: weight = !spec.Caster && spec.CombatRole == Role::Damage ? 12 : 0; break;
            case SPELL_AURA_MOD_HIT_CHANCE: weight = !spec.Caster && spec.CombatRole == Role::Damage ? 15 : 0; break;
            case SPELL_AURA_MOD_SPELL_HIT_CHANCE: weight = spec.Caster && spec.CombatRole == Role::Damage ? 15 : 0; break;
            case SPELL_AURA_MOD_STAT:
                if (effect.MiscValue == STAT_INTELLECT && spec.Caster) weight = 1.5;
                if (effect.MiscValue == STAT_STAMINA && spec.CombatRole == Role::Tank) weight = 2.4;
                if (effect.MiscValue == STAT_STRENGTH && !spec.Caster && (spec.Class == 1 || spec.Class == 2 || spec.Class == 6)) weight = 2;
                if (effect.MiscValue == STAT_AGILITY && !spec.Caster && (spec.Class == 3 || spec.Class == 4 || spec.Class == 11 || spec.Class == 7)) weight = 2.2;
                if (effect.MiscValue < 0) weight = spec.Caster ? (spec.CombatRole == Role::Heal ? 3.5 : 2) : spec.CombatRole == Role::Tank ? 6 : 3;
                break;
            case SPELL_AURA_MOD_DAMAGE_DONE: weight = spec.Caster && (effect.MiscValue & SPELL_SCHOOL_MASK_MAGIC) ? 3.2 : 0; break;
            case SPELL_AURA_MOD_HEALING_DONE: weight = spec.CombatRole == Role::Heal ? 3.2 : 0; break;
            case SPELL_AURA_MOD_ATTACK_POWER: weight = spec.Class == 3 ? 0 : AttackPowerWeight(spec,false); break;
            case SPELL_AURA_MOD_RANGED_ATTACK_POWER: weight = AttackPowerWeight(spec,true); break;
            case SPELL_AURA_MOD_POWER_REGEN: weight = spec.CombatRole == Role::Heal && effect.MiscValue == POWER_MANA ? 2 : 0; break;
            case SPELL_AURA_MOD_DODGE_PERCENT: weight = spec.CombatRole == Role::Tank ? 10 : 0; break;
            case SPELL_AURA_MOD_PARRY_PERCENT: weight = ValuesParry(spec) ? 10 : 0; break;
            case SPELL_AURA_MOD_BLOCK_PERCENT: weight = spec.CombatRole == Role::Tank && UsesShield(spec) ? 10 : 0; break;
            case SPELL_AURA_MOD_RESISTANCE: weight = spec.CombatRole == Role::Tank && effect.MiscValue == SPELL_SCHOOL_MASK_NORMAL ? .1 : 0; break;
            default: break;
        }
        score += std::max(effect.BasePoints,0) * weight;
        if (effect.Effect == SPELL_EFFECT_SCHOOL_DAMAGE)
            score += std::clamp(effect.BasePoints,0,5000) * OffensiveProcWeight(spec,enemyTarget);
        if (effect.ApplyAuraName == SPELL_AURA_MOD_DAMAGE_TAKEN && spec.CombatRole == Role::Tank)
            score += std::max(-effect.BasePoints,0) * 5;
        if (effect.Effect == SPELL_EFFECT_ADD_EXTRA_ATTACKS && !spec.Caster && spec.CombatRole == Role::Damage)
            score += 500;
        if (effect.TriggerSpell)
            score += SpellScore(effect.TriggerSpell,spec,depth + 1) * .15;
    }
    return score;
}

double StatWeight(uint32 type, Spec const& spec)
{
    switch (type)
    {
        case ITEM_MOD_STAMINA: return spec.CombatRole == Role::Tank ? 2.4 : .25;
        case ITEM_MOD_INTELLECT: return spec.Caster ? 1.5 : 0;
        case ITEM_MOD_SPIRIT: return spec.CombatRole == Role::Heal && spec.Class != 2 && spec.Class != 7 ? 1 : 0;
        case ITEM_MOD_STRENGTH: return !spec.Caster && (spec.Class == 1 || spec.Class == 2 || spec.Class == 6) ? 2 : 0;
        case ITEM_MOD_AGILITY: return !spec.Caster && (spec.Class == 3 || spec.Class == 4 || spec.Class == 11 || spec.Class == 7) ? 2.2 : .1;
        case ITEM_MOD_SPELL_POWER: case ITEM_MOD_SPELL_HEALING_DONE: case ITEM_MOD_SPELL_DAMAGE_DONE: return spec.Caster ? 3.2 : 0;
        case ITEM_MOD_ATTACK_POWER: return AttackPowerWeight(spec,false);
        case ITEM_MOD_RANGED_ATTACK_POWER: return AttackPowerWeight(spec,true);
        case ITEM_MOD_DEFENSE_SKILL_RATING: return ValuesDefense(spec) ? 2.1 : -2;
        case ITEM_MOD_DODGE_RATING: return spec.CombatRole == Role::Tank ? 2.1 : -2;
        case ITEM_MOD_PARRY_RATING: return ValuesParry(spec) ? 2.1 : -2;
        case ITEM_MOD_BLOCK_RATING: case ITEM_MOD_BLOCK_VALUE: return spec.CombatRole == Role::Tank && UsesShield(spec) ? 2.1 : -2;
        case ITEM_MOD_HIT_RATING: case ITEM_MOD_HIT_MELEE_RATING: case ITEM_MOD_HIT_RANGED_RATING: case ITEM_MOD_HIT_SPELL_RATING: return spec.CombatRole != Role::Heal ? 1.5 : 0;
        case ITEM_MOD_EXPERTISE_RATING: return !spec.Caster && spec.Class != 3 ? 1.8 : 0;
        case ITEM_MOD_ARMOR_PENETRATION_RATING: return !spec.Caster && spec.CombatRole == Role::Damage ? 1.2 : 0;
        case ITEM_MOD_HASTE_RATING: case ITEM_MOD_CRIT_RATING: return spec.CombatRole == Role::Tank ? .1 : 1;
        case ITEM_MOD_MANA_REGENERATION: return spec.CombatRole == Role::Heal ? 2.5 : .25;
        case ITEM_MOD_RESILIENCE_RATING: return -100;
        default: return 0;
    }
}

double Score(ItemTemplate const& item, Spec const& spec)
{
    double score = item.ItemLevel * .20;
    bool useful = false;
    for (uint32 i = 0; i < item.StatsCount; ++i)
    {
        auto const type = item.ItemStat[i].ItemStatType;
        double const weight = StatWeight(type,spec);
        if (type == ITEM_MOD_RESILIENCE_RATING)
            return -1;
        score += item.ItemStat[i].ItemStatValue * weight;
        useful |= weight > .3 && item.ItemStat[i].ItemStatValue > 0;
    }
    if (item.Class == ITEM_CLASS_WEAPON && !spec.Caster)
    {
        double dps = 0;
        for (auto const& damage : item.Damage)
            dps += (damage.DamageMin + damage.DamageMax) * 500.0 / std::max(item.Delay, 1u);
        score += dps * (item.InventoryType == INVTYPE_RANGED || item.InventoryType == INVTYPE_RANGEDRIGHT ? (spec.Class == 3 ? 8 : .2) : spec.Class == 3 ? .5 : 8);
        useful |= dps > 0;
    }
    for (auto const& spell : item.Spells)
    {
        double const contribution = SpellScore(spell.SpellId,spec);
        score += contribution;
        useful |= contribution > 0;
    }
    // Unknown triggered-effect trinkets are excluded rather than equipping a
    // melee proc on a healer just because the item level is high.
    return useful || item.InventoryType == INVTYPE_RELIC ? score : -1;
}

double RatingMultiplier(uint8 level, uint8 classId, CombatRating rating)
{
    auto const* base = sGtCombatRatingsStore.LookupEntry(rating * GT_MAX_LEVEL + level - 1);
    auto const* scalar = sGtOCTClassCombatRatingScalarStore.LookupEntry((classId - 1) * GT_MAX_RATING + rating + 1);
    return base && scalar && base->ratio > 0 ? scalar->ratio / base->ratio : 0;
}

void ConfigureTargets(Request const& request, uint8 race, Plan& plan)
{
    auto const& spec = *request.Specialization;
    auto const goals = EncounterGoals(request.Level,plan.EnemyLevel > request.Level ? plan.EnemyLevel - request.Level : 0,spec);
    double hitBonus = race == RACE_DRAENEI ? 1 : 0;
    double expertiseBonus = 0;
    std::map<uint32,uint8> ranks;
    for (auto const& step : plan.Talents)
        ranks[step.Id] = step.Rank;
    for (auto const& [id,rank] : ranks)
        if (auto const* talent = sTalentStore.LookupEntry(id))
            if (auto const* spell = sSpellMgr->GetSpellInfo(talent->RankID[rank]))
                for (auto const& effect : spell->GetEffects())
                {
                    if (effect.ApplyAuraName == (spec.Caster ? SPELL_AURA_MOD_SPELL_HIT_CHANCE : SPELL_AURA_MOD_HIT_CHANCE))
                        hitBonus += std::max(effect.CalcValue(),0);
                    if (effect.ApplyAuraName == SPELL_AURA_MOD_EXPERTISE)
                        expertiseBonus += std::max(effect.CalcValue(),0);
                }
    auto required = [&request,&spec](double goal, CombatRating rating)
    {
        double const multiplier = RatingMultiplier(request.Level,spec.Class,rating);
        return goal > 0 && multiplier > 0 ? uint32(std::ceil(goal / multiplier - .0001)) : 0u;
    };
    plan.HitTarget = required(std::max(goals.HitPercent - hitBonus,0.0),spec.Caster ? CR_HIT_SPELL : spec.Class == 3 ? CR_HIT_RANGED : CR_HIT_MELEE);
    plan.ExpertiseTarget = required(std::max(goals.Expertise - expertiseBonus,0.0),CR_EXPERTISE);
    plan.DefenseTarget = required(std::max(goals.DefenseSkill - request.Level * 5,0.0),CR_DEFENSE_SKILL);
}

struct Ratings { double Hit = 0; double Expertise = 0; double Defense = 0; };

void AddRating(Ratings& result, uint32 type, double amount, Spec const& spec)
{
    if (type == ITEM_MOD_HIT_RATING || type == (spec.Caster ? ITEM_MOD_HIT_SPELL_RATING : spec.Class == 3 ? ITEM_MOD_HIT_RANGED_RATING : ITEM_MOD_HIT_MELEE_RATING)) result.Hit += amount;
    if (type == ITEM_MOD_EXPERTISE_RATING) result.Expertise += amount;
    if (type == ITEM_MOD_DEFENSE_SKILL_RATING) result.Defense += amount;
}

void AddSpellRatings(Ratings& result, uint32 spellId, Request const& request)
{
    if (auto const* spell = sSpellMgr->GetSpellInfo(spellId))
        for (auto const& effect : spell->GetEffects())
        {
            auto const& spec = *request.Specialization;
            double const value = std::max(effect.CalcValue(),0);
            if (effect.ApplyAuraName == SPELL_AURA_MOD_RATING)
            {
                uint32 const mask = uint32(effect.MiscValue);
                CombatRating const hit = spec.Caster ? CR_HIT_SPELL : spec.Class == 3 ? CR_HIT_RANGED : CR_HIT_MELEE;
                if (mask & (1u << hit)) result.Hit += value;
                if (mask & (1u << CR_EXPERTISE)) result.Expertise += value;
                if (mask & (1u << CR_DEFENSE_SKILL)) result.Defense += value;
            }
            if (effect.ApplyAuraName == SPELL_AURA_MOD_SKILL && effect.MiscValue == SKILL_DEFENSE)
                result.Defense += value / RatingMultiplier(request.Level,spec.Class,CR_DEFENSE_SKILL);
            if (effect.ApplyAuraName == (spec.Caster ? SPELL_AURA_MOD_SPELL_HIT_CHANCE : SPELL_AURA_MOD_HIT_CHANCE))
                result.Hit += value / RatingMultiplier(request.Level,spec.Class,spec.Caster ? CR_HIT_SPELL : spec.Class == 3 ? CR_HIT_RANGED : CR_HIT_MELEE);
            if (effect.ApplyAuraName == SPELL_AURA_MOD_EXPERTISE)
                result.Expertise += value / RatingMultiplier(request.Level,spec.Class,CR_EXPERTISE);
        }
}

void AddEnchantRatings(Ratings& result, uint32 enchantId, Request const& request)
{
    if (auto const* enchant = sSpellItemEnchantmentStore.LookupEntry(enchantId))
        for (uint8 i = 0; i < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++i)
        {
            if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_STAT)
                AddRating(result,enchant->spellid[i],enchant->amount[i],*request.Specialization);
            if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL)
                AddSpellRatings(result,enchant->spellid[i],request);
        }
}

Ratings PlanRatings(Request const& request, Plan const& plan)
{
    Ratings result;
    for (auto const& entry : plan.Equipment)
        if (auto const* item = sObjectMgr->GetItemTemplate(entry.Entry))
        {
            for (uint32 i = 0; i < item->StatsCount; ++i)
                AddRating(result,item->ItemStat[i].ItemStatType,item->ItemStat[i].ItemStatValue,*request.Specialization);
            for (auto const& spell : item->Spells)
                if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP)
                    AddSpellRatings(result,spell.SpellId,request);
        }
    for (auto const& enchant : plan.Enhancements)
        AddEnchantRatings(result,enchant.Enchantment,request);
    return result;
}

double Deficit(Plan const& plan, Ratings const& actual)
{
    auto missing = [](uint32 target, double value) { return target ? std::max(double(target) - value,0.0) / target : 0.0; };
    return missing(plan.DefenseTarget,actual.Defense) * 1000 + missing(plan.HitTarget,actual.Hit) * 300 + missing(plan.ExpertiseTarget,actual.Expertise) * 100;
}

using CandidatePools = std::array<std::vector<std::pair<PlannedItem,double>>,EQUIPMENT_SLOT_END>;

void RepairStats(Request const& request, Plan& plan, CandidatePools const& pools)
{
    if (!plan.OptimizeStats)
        return;
    std::unordered_map<uint32,Ratings> cachedRatings;
    auto ratingsFor = [&request,&cachedRatings](uint32 entry)
    {
        auto found = cachedRatings.find(entry);
        if (found != cachedRatings.end())
            return found->second;
        Plan single;
        single.Equipment.push_back({0,entry,Normal});
        auto const ratings = PlanRatings(request,single);
        cachedRatings[entry] = ratings;
        return ratings;
    };
    for (uint8 pass = 0; pass < 24; ++pass)
    {
        auto const actual = PlanRatings(request,plan);
        double const before = Deficit(plan,actual);
        if (before < .01)
            break;
        double bestGain = .001;
        std::size_t bestIndex = 0;
        PlannedItem best{};
        for (std::size_t index = 0; index < plan.Equipment.size(); ++index)
        {
            auto const original = plan.Equipment[index];
            auto const* previous = sObjectMgr->GetItemTemplate(original.Entry);
            auto const oldRatings = ratingsFor(original.Entry);
            double const previousScore = Score(*previous,*request.Specialization);
            std::unordered_set<uint32> otherItems, otherCategories;
            for (std::size_t other = 0; other < plan.Equipment.size(); ++other)
                if (other != index)
                {
                    auto const* equipped = sObjectMgr->GetItemTemplate(plan.Equipment[other].Entry);
                    otherItems.insert(equipped->ItemId);
                    if (equipped->ItemLimitCategory)
                        otherCategories.insert(equipped->ItemLimitCategory);
                }
            for (auto const& [candidate,score] : pools[original.Slot])
            {
                if (candidate.Entry == original.Entry || score < previousScore * .65)
                    continue;
                auto const* item = sObjectMgr->GetItemTemplate(candidate.Entry);
                if (((item->MaxCount == 1 || item->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE)) && otherItems.contains(item->ItemId)) || (item->ItemLimitCategory && otherCategories.contains(item->ItemLimitCategory)))
                    continue;
                auto const add = ratingsFor(candidate.Entry);
                Ratings const trial{actual.Hit - oldRatings.Hit + add.Hit,actual.Expertise - oldRatings.Expertise + add.Expertise,actual.Defense - oldRatings.Defense + add.Defense};
                double const gain = before - Deficit(plan,trial) - std::max(previousScore - score,0.0) * .02;
                if (gain > bestGain)
                {
                    bestGain = gain;
                    bestIndex = index;
                    best = candidate;
                }
            }
        }
        if (!best.Entry)
            break;
        plan.Equipment[bestIndex] = best;
    }
}

bool PlanEquipment(Request const& request, uint8 race, Plan& plan, std::string& error)
{
    auto const& spec = *request.Specialization;
    uint8 const expansion = request.Level == 80 ? 2 : request.Level == 70 ? 1 : 0;
    auto const cap = plan.ItemCap;
    std::unordered_set<uint32> uniqueItems, categories;
    CandidatePools candidates;
    uint32 meleeMask = 0;
    if (!spec.Caster)
        for (auto const& talent : plan.Talents)
        {
            auto const* entry = sTalentStore.LookupEntry(talent.Id);
            auto const* spell = entry ? sSpellMgr->GetSpellInfo(entry->RankID[talent.Rank]) : nullptr;
            constexpr uint32 meleeSubclasses = (1u<<0)|(1u<<1)|(1u<<4)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<8)|(1u<<10)|(1u<<13)|(1u<<15);
            if (spell && spell->EquippedItemClass == ITEM_CLASS_WEAPON && (spell->EquippedItemSubClassMask & meleeSubclasses))
            {
                uint32 const mask = spell->EquippedItemSubClassMask & meleeSubclasses;
                meleeMask = meleeMask ? meleeMask & mask : mask;
            }
        }
    for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
            continue;
        bool const needsOffhand = spec.DualWield || spec.Caster || spec.Class == 1 && spec.CombatRole == Role::Tank || spec.Class == 2 && spec.CombatRole == Role::Tank;
        if (slot == EQUIPMENT_SLOT_OFFHAND && !needsOffhand)
            continue;
        double best = -1;
        ItemTemplate const* selected = nullptr;
        uint8 provenance = 0;
        for (auto const& [entry, item] : *sObjectMgr->GetItemTemplateStore())
        {
            auto const source = Sources.find(entry);
            if (source == Sources.end())
                continue;
            uint8 allowed = request.Equipment == Gear::PreRaid ? source->second[expansion] & plan.SourceMask : source->second[expansion];
            bool const relic = item.InventoryType == INVTYPE_RELIC;
            if (meleeMask && item.Class == ITEM_CLASS_WEAPON && (slot == EQUIPMENT_SLOT_MAINHAND || slot == EQUIPMENT_SLOT_OFFHAND) && !(meleeMask & (1u << item.SubClass)))
                continue;
            if (relic && !RelicAllowed(spec,entry))
                continue;
            if (relic && !EligibleSource(allowed,request.Equipment))
            {
                uint8 auxiliary = 0;
                for (uint8 era = 0; era <= expansion; ++era)
                    auxiliary |= source->second[era] & (Quest | Vendor);
                if (auxiliary)
                    allowed = auxiliary | AuxiliaryRelic;
            }
            if ((!EligibleSource(allowed, request.Equipment) && !(allowed & AuxiliaryRelic)) || item.RequiredLevel > request.Level || item.ItemLevel > cap || item.Quality > ITEM_QUALITY_EPIC || item.Quality < ITEM_QUALITY_UNCOMMON ||
                !(item.AllowableRace & (1u << (race - 1))) || item.RequiredSkill || item.RequiredSpell || item.RequiredReputationFaction || item.RequiredHonorRank || item.RequiredCityRank || item.ScalingStatDistribution || item.RandomProperty || item.RandomSuffix || item.HolidayId || item.Map || item.Area ||
                !ClassEquipment(item, spec) || !SlotMatches(slot, item, spec))
                continue;
            double const score = Score(item, spec);
            if (score < 0)
                continue;
            candidates[slot].push_back({{slot,entry,allowed},score});
            if (((item.MaxCount == 1 || item.HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE)) && uniqueItems.contains(entry)) || (item.ItemLimitCategory && categories.contains(item.ItemLimitCategory)))
                continue;
            if (score > best || score == best && selected && entry < selected->ItemId)
            {
                best = score;
                selected = &item;
                provenance = allowed;
            }
        }
        if (!selected && slot == EQUIPMENT_SLOT_RANGED && spec.Class == 6 && request.Level < 80)
            continue; // Vanilla/TBC content contains no death knight sigils.
        if (!selected)
        {
            error = Acore::StringFormat("No source-verified {} item for slot {} at level {} for {} {}. No changes made; review profile caps/catalog.", GearName(request.Equipment), slot, request.Level, spec.ClassName, spec.Name);
            return false;
        }
        plan.Equipment.push_back({slot,selected->ItemId,provenance});
        uniqueItems.insert(selected->ItemId);
        if (selected->ItemLimitCategory)
            categories.insert(selected->ItemLimitCategory);
    }
    for (auto& pool : candidates)
    {
        std::sort(pool.begin(),pool.end(),[](auto const& first, auto const& second) { return first.second > second.second || (first.second == second.second && first.first.Entry < second.first.Entry); });
        if (pool.size() > 128)
            pool.resize(128);
    }
    RepairStats(request,plan,candidates);
    return true;
}

void CaptureConfiguration(Request const& request, Plan& plan)
{
    uint8 const expansion = request.Level == 80 ? 2 : request.Level == 70 ? 1 : 0;
    plan.ItemCap = request.Equipment == Gear::Normal ? NormalCaps[expansion] : request.Equipment == Gear::Heroic ? HeroicCaps[expansion] : PreRaidCaps[expansion];
    plan.SourceMask = PreRaidSources;
    plan.Riding = Riding;
    plan.SkipDeathKnightIntro = SkipDeathKnightIntro;
    plan.Travel.Policy = 1;
    plan.Travel.Mounts = Mounts;
    plan.Travel.Taxis = TaxiProfile;
    plan.Travel.Relocate = Relocate;
    plan.Gems = Gems;
    plan.Enchants = Enchants;
    plan.OptimizeStats = OptimizeStats;
    plan.RequireStatCaps = RequireStatCaps;
    plan.EnemyLevel = request.Level + EnemyDifferences[uint8(request.Equipment)];
    if (auto const found = EnhancementProfiles.find({request.Level,request.Equipment,request.Specialization->Legacy}); found != EnhancementProfiles.end())
    {
        plan.Gems = found->second.Gems;
        plan.Enchants = found->second.Enchants;
        plan.EnchantRankCap = found->second.EnchantCap;
        plan.GemQuality = found->second.GemQuality;
        plan.GemItemLevel = found->second.GemLevel;
    }
}

void HashPlan(Plan& plan)
{
    // Stable FNV-1a, for operator comparison only (not a security digest).
    uint64 hash = 14695981039346656037ull;
    auto add = [&hash](uint32 value)
    {
        for (uint8 i = 0; i < 4; ++i)
        {
            hash ^= (value >> (i * 8)) & 255;
            hash *= 1099511628211ull;
        }
    };
    for (auto const& step : plan.Talents) { add(step.Id); add(step.Rank); }
    for (auto const& item : plan.Equipment) { add(item.Slot); add(item.Entry); add(item.Source); }
    add(plan.ItemCap);
    add(plan.SourceMask);
    add(plan.Riding);
    add(plan.SkipDeathKnightIntro);
    if (plan.Version >= 2)
    {
        add(plan.Gems); add(plan.Enchants); add(plan.OptimizeStats); add(plan.RequireStatCaps);
        add(plan.EnchantRankCap); add(plan.GemQuality); add(plan.GemItemLevel);
        add(plan.EnemyLevel); add(plan.HitTarget); add(plan.ExpertiseTarget); add(plan.DefenseTarget);
        add(plan.ActualHit); add(plan.ActualExpertise); add(plan.ActualDefense);
        for (auto const& enchant : plan.Enhancements) { add(enchant.Slot); add(enchant.EnchantmentSlot); add(enchant.Enchantment); add(enchant.Gem); }
    }
    if (plan.Version >= 3)
    {
        auto const& travel = plan.Travel;
        add(travel.Policy); add(travel.Mounts); add(travel.Taxis); add(travel.Relocate);
        add(travel.Race); add(uint8(travel.City)); add(travel.Spells.size());
        for (auto spell : travel.Spells) add(spell);
        add(travel.Nodes.size());
        for (auto node : travel.Nodes) add(node);
    }
    plan.Fingerprint = hash;
}

bool PlanEnhancements(Request const& request, Plan& plan, std::string& error);

void FinalizeRatings(Request const& request, Plan& plan)
{
    auto const ratings = PlanRatings(request,plan);
    plan.ActualHit = uint32(std::max(std::floor(ratings.Hit + .01),0.0));
    plan.ActualExpertise = uint32(std::max(std::floor(ratings.Expertise + .01),0.0));
    plan.ActualDefense = uint32(std::max(std::floor(ratings.Defense + .01),0.0));
}

bool StatReady(Plan const& plan)
{
    return plan.ActualHit >= plan.HitTarget && plan.ActualExpertise >= plan.ExpertiseTarget && plan.ActualDefense >= plan.DefenseTarget;
}

bool EnchantAllowed(uint32 id, ItemTemplate const& item, Request const& request, Plan const& plan)
{
    auto const* enchant = sSpellItemEnchantmentStore.LookupEntry(id);
    if (!enchant || enchant->requiredLevel > request.Level || enchant->GemID || enchant->EnchantmentCondition)
        return false;
    if (id == 3368 || id == 3847)
        return request.Specialization->Class == 6 && NativeRuneforgeAvailable(request.Level,id)
            && item.Class == ITEM_CLASS_WEAPON && (id != 3847 || item.InventoryType == INVTYPE_2HWEAPON);
    if (enchant->requiredSkill)
        return false;
    auto const found = EnchantSources.find(id);
    if (found == EnchantSources.end())
        return false;
    uint8 const expansion = request.Level == 80 ? 2 : request.Level == 70 ? 1 : 0;
    for (auto const& source : found->second)
        if (source.Expansion <= expansion && source.Rank <= plan.EnchantRankCap && (source.ItemClass < 0 || uint32(source.ItemClass) == item.Class) &&
            (!source.Subclasses || (source.Subclasses & (1u << item.SubClass))) && (!source.InventoryTypes || (source.InventoryTypes & (1u << item.InventoryType))) &&
            (item.RequiredLevel ? item.RequiredLevel : item.ItemLevel) >= source.MinimumLevel && (!source.MaximumItemLevel || item.ItemLevel <= source.MaximumItemLevel))
            return true;
    return false;
}

double EnhancementScore(uint32 id, Request const& request, Plan const& plan)
{
    auto const* enchant = sSpellItemEnchantmentStore.LookupEntry(id);
    if (!enchant)
        return -1;
    auto const& spec = *request.Specialization;
    auto const current = PlanRatings(request,plan);
    double score = 0;
    for (uint8 i = 0; i < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++i)
    {
        if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_STAT)
        {
            uint32 const type = enchant->spellid[i];
            double weight = StatWeight(type,spec);
            if (plan.OptimizeStats)
            {
                if (type == ITEM_MOD_HIT_RATING) weight = current.Hit < plan.HitTarget ? 3 : .1;
                if (type == ITEM_MOD_EXPERTISE_RATING) weight = current.Expertise < plan.ExpertiseTarget ? 3 : .1;
                if (type == ITEM_MOD_DEFENSE_SKILL_RATING) weight = ValuesDefense(spec) ? (current.Defense < plan.DefenseTarget ? 5 : .1) : -2;
            }
            if (type == ITEM_MOD_RESILIENCE_RATING)
                return -1;
            score += enchant->amount[i] * weight;
        }
        if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL || enchant->type[i] == ITEM_ENCHANTMENT_TYPE_COMBAT_SPELL)
            score += SpellScore(enchant->spellid[i],spec);
        if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_DAMAGE && !spec.Caster)
            score += enchant->amount[i] * (spec.Class == 3 ? 8 : 4);
    }
    return score;
}

bool GemAllowed(uint32 id, Request const& request)
{
    auto const* item = sObjectMgr->GetItemTemplate(id);
    auto const found = Sources.find(id);
    constexpr uint32 playableRaces = 0x6FF; // All ten playable 3.3.5a races.
    if (!item || !item->GemProperties || item->RequiredLevel > request.Level || item->RequiredSkill || item->RequiredSpell || item->RequiredReputationFaction || item->HolidayId || item->Map || item->Area || !(item->AllowableClass & (1u << (request.Specialization->Class - 1))) || (item->AllowableRace & playableRaces) != playableRaces || found == Sources.end())
        return false;
    auto const* properties = sGemPropertiesStore.LookupEntry(item->GemProperties);
    auto const* enchant = properties ? sSpellItemEnchantmentStore.LookupEntry(properties->spellitemenchantement) : nullptr;
    if (!enchant || enchant->requiredLevel > request.Level || enchant->requiredSkill)
        return false;
    uint8 const expansion = request.Level == 80 ? 2 : 1;
    for (uint8 era = 0; era <= expansion; ++era)
        if (found->second[era] & Craft)
            return true;
    return false;
}

uint32 BestGem(uint32 color, Request const& request, Plan const& plan)
{
    double best = -1;
    uint32 selected = 0;
    for (uint32 id : CraftGems)
    {
        auto const* item = sObjectMgr->GetItemTemplate(id);
        if (!item || item->Quality != plan.GemQuality || item->ItemLevel != plan.GemItemLevel || !GemAllowed(id,request))
            continue;
        auto const* properties = sGemPropertiesStore.LookupEntry(item->GemProperties);
        if (!properties || properties->color & 1 || !(properties->color & color) || item->ItemLimitCategory || item->MaxCount == 1 || item->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE))
            continue;
        double const score = EnhancementScore(properties->spellitemenchantement,request,plan);
        if (score > best || (score == best && id < selected))
        {
            best = score;
            selected = id;
        }
    }
    return selected;
}

std::array<uint32,4> GemColors(Plan const& plan)
{
    std::array<uint32,4> result{};
    for (auto const& enhancement : plan.Enhancements)
        if (auto const* item = sObjectMgr->GetItemTemplate(enhancement.Gem))
            if (auto const* properties = sGemPropertiesStore.LookupEntry(item->GemProperties))
                for (uint8 bit = 0; bit < 4; ++bit)
                    result[bit] += (properties->color & (1u << bit)) != 0;
    return result;
}

double MetaPenalty(Plan const& plan)
{
    auto const colors = GemColors(plan);
    double penalty = 0;
    for (auto const& enhancement : plan.Enhancements)
        if (auto const* enchant = sSpellItemEnchantmentStore.LookupEntry(enhancement.Enchantment))
            if (auto const* condition = sSpellItemEnchantmentConditionStore.LookupEntry(enchant->EnchantmentCondition))
            {
                std::vector<MetaRule> rules;
                for (uint8 i = 0; i < 5; ++i)
                    if (condition->Color[i])
                        rules.push_back({condition->Color[i],condition->Comparator[i],condition->CompareColor[i],condition->Value[i]});
                if (MetaFits(colors,rules))
                    continue;
                for (uint8 i = 0; i < 5; ++i)
                {
                    uint8 const color = condition->Color[i];
                    if (!color)
                        continue;
                    if (color > 4 || condition->CompareColor[i] > 4)
                    {
                        penalty += 1000;
                        continue;
                    }
                    double const actual = colors[color - 1];
                    double const required = condition->CompareColor[i] ? colors[condition->CompareColor[i] - 1] : condition->Value[i];
                    if (condition->Comparator[i] == 2) penalty += std::max(actual - required + 1,0.0);
                    if (condition->Comparator[i] == 3) penalty += std::max(required - actual + 1,0.0);
                    if (condition->Comparator[i] == 5) penalty += std::max(required - actual,0.0);
                    if (condition->Comparator[i] != 2 && condition->Comparator[i] != 3 && condition->Comparator[i] != 5) penalty += 1000;
                }
            }
    return penalty;
}

std::vector<uint32> MetaCandidates(Request const& request, Plan const& plan)
{
    std::vector<std::pair<uint32,double>> candidates;
    for (uint32 gem : CraftGems)
    {
        auto const* item = sObjectMgr->GetItemTemplate(gem);
        auto const* properties = item ? sGemPropertiesStore.LookupEntry(item->GemProperties) : nullptr;
        if (!item || !properties || !(properties->color & 1) || item->Quality != ITEM_QUALITY_RARE
            || item->ItemLevel != request.Level || !GemAllowed(gem,request))
            continue;
        double const score = EnhancementScore(properties->spellitemenchantement,request,plan);
        if (score > 0)
            candidates.emplace_back(gem,score);
    }
    std::sort(candidates.begin(),candidates.end(),[](auto const& left, auto const& right)
        { return left.second > right.second || (left.second == right.second && left.first < right.first); });
    std::vector<uint32> result;
    for (auto const& [gem,score] : candidates)
        if (result.size() < 64)
            result.push_back(gem);
    return result;
}

bool RepairMeta(Request const& request, Plan& plan)
{
    for (uint8 pass = 0; pass < 24 && MetaPenalty(plan) > 0; ++pass)
    {
        double const before = MetaPenalty(plan);
        double bestPenalty = before;
        double bestCost = 1e30;
        std::size_t bestIndex = 0;
        PlannedEnhancement best{};
        std::vector<uint32> gems = {BestGem(2,request,plan),BestGem(4,request,plan),BestGem(8,request,plan),request.Level == 80 ? 49110u : 22459u};
        for (std::size_t index = 0; index < plan.Enhancements.size(); ++index)
        {
            auto const original = plan.Enhancements[index];
            auto const* oldItem = sObjectMgr->GetItemTemplate(original.Gem);
            auto const* oldProperties = oldItem ? sGemPropertiesStore.LookupEntry(oldItem->GemProperties) : nullptr;
            if (!oldProperties || oldProperties->color & 1)
                continue;
            for (uint32 gem : gems)
            {
                if (!gem || gem == original.Gem || !GemAllowed(gem,request))
                    continue;
                auto const* candidate = sObjectMgr->GetItemTemplate(gem);
                bool unique = true;
                for (std::size_t other = 0; other < plan.Enhancements.size(); ++other)
                    if (other != index && plan.Enhancements[other].Gem == gem && (candidate->MaxCount == 1 || candidate->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE) || candidate->ItemLimitCategory))
                        unique = false;
                if (!unique)
                    continue;
                auto const* properties = sGemPropertiesStore.LookupEntry(candidate->GemProperties);
                plan.Enhancements[index] = {original.Slot,original.EnchantmentSlot,properties->spellitemenchantement,gem};
                double const penalty = MetaPenalty(plan);
                double const cost = EnhancementScore(original.Enchantment,request,plan) - EnhancementScore(properties->spellitemenchantement,request,plan);
                plan.Enhancements[index] = original;
                if (penalty < bestPenalty || (penalty == bestPenalty && penalty < before && cost < bestCost))
                {
                    bestPenalty = penalty; bestCost = cost; bestIndex = index;
                    best = {original.Slot,original.EnchantmentSlot,properties->spellitemenchantement,gem};
                }
            }
        }
        if (!best.Gem)
        {
            return false;
        }
        plan.Enhancements[bestIndex] = best;
    }
    if (MetaPenalty(plan) > 0)
    {
        return false;
    }
    return true;
}

bool PlanEnhancements(Request const& request, Plan& plan, std::string& error)
{
    plan.Enhancements.clear();
    if (plan.Enchants)
        for (auto const& entry : plan.Equipment)
        {
            if (entry.Slot != EQUIPMENT_SLOT_CHEST && entry.Slot != EQUIPMENT_SLOT_WRISTS && entry.Slot != EQUIPMENT_SLOT_HANDS && entry.Slot != EQUIPMENT_SLOT_FEET && entry.Slot != EQUIPMENT_SLOT_BACK && entry.Slot != EQUIPMENT_SLOT_LEGS && entry.Slot != EQUIPMENT_SLOT_MAINHAND && entry.Slot != EQUIPMENT_SLOT_OFFHAND && !(entry.Slot == EQUIPMENT_SLOT_RANGED && request.Specialization->Class == 3))
                continue;
            auto const* item = sObjectMgr->GetItemTemplate(entry.Entry);
            double best = 0;
            uint32 selected = 0;
            for (auto const& [id,sources] : EnchantSources)
            {
                if (!EnchantAllowed(id,*item,request,plan))
                    continue;
                double const score = EnhancementScore(id,request,plan);
                if (score > best || (score == best && id < selected))
                {
                    best = score;
                    selected = id;
                }
            }
            // Native DK runeforges are class abilities, not auction enchants.
            if (request.Specialization->Class == 6 && request.Level >= 70 && item->Class == ITEM_CLASS_WEAPON)
            {
                uint32 const rune = request.Specialization->CombatRole == Role::Tank ? 3847 : 3368;
                if (EnchantAllowed(rune,*item,request,plan))
                    selected = rune;
            }
            if (selected)
                plan.Enhancements.push_back({entry.Slot,PERM_ENCHANTMENT_SLOT,selected,0});
        }
    if (plan.Gems && request.Level >= 70)
        for (auto const& entry : plan.Equipment)
        {
            auto const* item = sObjectMgr->GetItemTemplate(entry.Entry);
            for (uint8 socket = 0; socket < MAX_ITEM_PROTO_SOCKETS; ++socket)
            {
                uint32 const color = item->Socket[socket].Color;
                if (!color)
                    continue;
                uint32 gem = 0;
                if (color & 1)
                {
                    auto const candidates = MetaCandidates(request,plan);
                    if (!candidates.empty())
                        gem = candidates.front();
                }
                else
                    gem = BestGem(color,request,plan);
                if (!gem)
                {
                    error = Acore::StringFormat("No source-verified gem in the frozen level/quality package for item {} socket {}.",entry.Entry,socket);
                    return false;
                }
                auto const* properties = sGemPropertiesStore.LookupEntry(sObjectMgr->GetItemTemplate(gem)->GemProperties);
                plan.Enhancements.push_back({entry.Slot,uint8(SOCK_ENCHANTMENT_SLOT + socket),properties->spellitemenchantement,gem});
            }
        }
    auto const frozenColors = plan.Enhancements;
    if (!RepairMeta(request,plan))
    {
        bool repaired = false;
        uint32 attempts = 0;
        auto const candidates = MetaCandidates(request,plan);
        for (std::size_t index = 0; index < frozenColors.size() && !repaired; ++index)
        {
            auto const* oldItem = sObjectMgr->GetItemTemplate(frozenColors[index].Gem);
            auto const* oldProperties = oldItem ? sGemPropertiesStore.LookupEntry(oldItem->GemProperties) : nullptr;
            if (!oldProperties || !(oldProperties->color & 1))
                continue;
            for (uint32 gem : candidates)
            {
                if (++attempts > 64)
                    break;
                Plan alternative = plan;
                alternative.Enhancements = frozenColors;
                auto const* properties = sGemPropertiesStore.LookupEntry(sObjectMgr->GetItemTemplate(gem)->GemProperties);
                alternative.Enhancements[index].Gem = gem;
                alternative.Enhancements[index].Enchantment = properties->spellitemenchantement;
                if (RepairMeta(request,alternative))
                {
                    plan.Enhancements = std::move(alternative.Enhancements);
                    repaired = true;
                    break;
                }
            }
        }
        if (!repaired)
        {
            error = "No source-verified role meta can be activated by this loadout's native sockets and frozen gem package.";
            return false;
        }
    }
    if (plan.Gems)
        for (auto const& entry : plan.Equipment)
        {
            auto const* item = sObjectMgr->GetItemTemplate(entry.Entry);
            bool matches = item->socketBonus != 0;
            bool hasSocket = false;
            for (uint8 socket = 0; socket < MAX_ITEM_PROTO_SOCKETS; ++socket)
                if (item->Socket[socket].Color)
                {
                    hasSocket = true;
                    auto found = std::find_if(plan.Enhancements.begin(),plan.Enhancements.end(),[&entry,socket](auto const& enhancement) { return enhancement.Slot == entry.Slot && enhancement.EnchantmentSlot == SOCK_ENCHANTMENT_SLOT + socket; });
                    auto const* gem = found != plan.Enhancements.end() ? sObjectMgr->GetItemTemplate(found->Gem) : nullptr;
                    auto const* properties = gem ? sGemPropertiesStore.LookupEntry(gem->GemProperties) : nullptr;
                    matches &= properties && (properties->color & item->Socket[socket].Color);
                }
            if (matches && hasSocket)
                plan.Enhancements.push_back({entry.Slot,BONUS_ENCHANTMENT_SLOT,item->socketBonus,0});
        }
    return true;
}

bool ResolveTravel(Request const& request, uint8 race, Plan& plan, std::string& error)
{
    auto& travel = plan.Travel;
    if (plan.Version < 3 || !travel.Policy)
        return true;
    if (travel.Policy != 1 || !PlayableRace(race) || (travel.Mounts && !plan.Riding))
    {
        error = "Travel policy/race is invalid, or Mounts is enabled without Riding. No changes made.";
        return false;
    }
    travel.Race = race;
    travel.City = travel.Relocate ? LevelCapital(request.Level,race) : Capital::None;
    travel.Spells = travel.Mounts ? ProfileMounts(request.Level,race,request.Specialization->Class) : std::vector<uint32>{};
    for (auto spell : travel.Spells)
        if (!sSpellMgr->GetSpellInfo(spell))
        {
            error = "A frozen profile mount spell is unavailable in this core's DBC.";
            return false;
        }
    static std::unordered_set<uint32> const normalNodes = []
    {
        std::unordered_set<uint32> nodes;
        for (auto const* path : sTaxiPathStore)
            if (path->price)
            {
                nodes.insert(path->from);
                nodes.insert(path->to);
            }
        return nodes;
    }();
    travel.Nodes.clear();
    if (travel.Taxis)
        for (uint32 id = 1; id <= TaxiMaskSize * 32; ++id)
        {
            auto const* node = sTaxiNodesStore.LookupEntry(id);
            if (!node)
                continue;
            uint32 const field = (id - 1) / 32;
            uint32 const bit = 1u << ((id - 1) % 32);
            bool const native = sTaxiNodesMask[field] & bit;
            bool const faction = (AllianceRace(race) ? sAllianceTaxiNodesMask[field] : sHordeTaxiNodesMask[field]) & bit;
            if (ProfileTaxi(request.Level,id,node->map_id,native,faction,sOldContinentsNodesMask[field] & bit,
                request.Specialization->Class,normalNodes.contains(id)))
                travel.Nodes.push_back(id);
        }
    return true;
}

bool ValidateTravel(Request const& request, uint8 race, Plan const& plan, std::string& error)
{
    if (plan.Version < 3)
        return true;
    Plan expected = plan;
    if (!ResolveTravel(request,race,expected,error))
        return false;
    auto const& first = plan.Travel;
    auto const& second = expected.Travel;
    if (first.Race != second.Race || first.City != second.City || first.Spells != second.Spells || first.Nodes != second.Nodes)
    {
        error = "Stored travel profile no longer matches the character race or native travel data. Create a new request.";
        return false;
    }
    return true;
}

bool BuildPlan(Request const& request, uint8 race, Plan& plan, std::string& error, bool enhanced = false)
{
    CaptureConfiguration(request,plan);
    if (enhanced)
        plan.Gems = plan.Enchants = true;
    if (!ResolveTravel(request,race,plan,error) || !PlanTalents(request,plan.Talents,error))
        return false;
    ConfigureTargets(request,race,plan);
    if (!PlanEquipment(request,race,plan,error) || !PlanEnhancements(request,plan,error))
        return false;
    FinalizeRatings(request,plan);
    if (plan.RequireStatCaps && !StatReady(plan))
    {
        error = "The allowed source pool cannot meet all encounter stat goals without compromising the profile. RequireStatCaps is enabled; no job queued.";
        return false;
    }
    HashPlan(plan);
    return true;
}

bool ValidateSnapshot(Request const& request, uint8 race, Plan const& plan, std::string& error)
{
    if (!ValidateTravel(request,race,plan,error))
        return false;
    std::unordered_map<uint32,uint8> ranks;
    std::unordered_map<uint32,uint32> treePoints;
    if (plan.Talents.size() != request.Level - 9)
    {
        error = "Stored talent point budget is incomplete.";
        return false;
    }
    for (auto const& step : plan.Talents)
    {
        auto const* talent = sTalentStore.LookupEntry(step.Id);
        auto const* tab = talent ? sTalentTabStore.LookupEntry(talent->TalentTab) : nullptr;
        if (!talent || !tab || !(tab->ClassMask & (1u << (request.Specialization->Class - 1))) || step.Rank != ranks[step.Id] ||
            !talent->RankID[step.Rank] || treePoints[talent->TalentTab] < talent->Row * 5 ||
            !TalentPrerequisiteSatisfied(talent->DependsOn && sTalentStore.LookupEntry(talent->DependsOn),ranks[talent->DependsOn],talent->DependsOnRank))
        {
            error = "Stored talent plan no longer satisfies this core's DBC class/rank/prerequisite rules.";
            return false;
        }
        ++ranks[step.Id];
        ++treePoints[talent->TalentTab];
    }
    std::set<uint8> slots;
    for (auto const& entry : plan.Equipment)
    {
        auto const* item = sObjectMgr->GetItemTemplate(entry.Entry);
        auto const source = Sources.find(entry.Entry);
        uint8 const expansion = request.Level == 80 ? 2 : request.Level == 70 ? 1 : 0;
        uint8 eligible = 0;
        if (source != Sources.end())
        {
            eligible = source->second[expansion];
            if (entry.Source & AuxiliaryRelic)
            {
                eligible = 0;
                for (uint8 era = 0; era <= expansion; ++era)
                    eligible |= source->second[era] & (Quest | Vendor);
            }
        }
        if (!item || !slots.insert(entry.Slot).second || item->RequiredLevel > request.Level || item->ItemLevel > plan.ItemCap ||
            !(item->AllowableRace & (1u << (race - 1))) || !ClassEquipment(*item,*request.Specialization) || !SlotMatches(entry.Slot,*item,*request.Specialization) ||
            !(eligible & entry.Source) || (item->InventoryType == INVTYPE_RELIC && !RelicAllowed(*request.Specialization,entry.Entry)))
        {
            error = "Stored loadout no longer satisfies its frozen item/source/class/race profile. No replacement was silently selected.";
            return false;
        }
    }
    auto const& spec = *request.Specialization;
    bool const offhand = spec.DualWield || spec.Caster || spec.Class == 1 && spec.CombatRole == Role::Tank || spec.Class == 2 && spec.CombatRole == Role::Tank;
    for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
        if (slot != EQUIPMENT_SLOT_BODY && slot != EQUIPMENT_SLOT_TABARD && !(slot == EQUIPMENT_SLOT_OFFHAND && !offhand) &&
            !(slot == EQUIPMENT_SLOT_RANGED && spec.Class == 6 && request.Level < 80) && !slots.contains(slot))
        {
            error = "Stored loadout has a missing mandatory slot.";
            return false;
        }
    for (auto const& enhancement : plan.Enhancements)
    {
        auto found = std::find_if(plan.Equipment.begin(),plan.Equipment.end(),[&enhancement](auto const& item) { return item.Slot == enhancement.Slot; });
        auto const* item = found != plan.Equipment.end() ? sObjectMgr->GetItemTemplate(found->Entry) : nullptr;
        auto const* enchant = sSpellItemEnchantmentStore.LookupEntry(enhancement.Enchantment);
        bool valid = item && enchant && enchant->requiredLevel <= request.Level;
        if (valid && enhancement.Gem)
        {
            auto const* gem = sObjectMgr->GetItemTemplate(enhancement.Gem);
            auto const* properties = gem ? sGemPropertiesStore.LookupEntry(gem->GemProperties) : nullptr;
            uint8 const socket = enhancement.EnchantmentSlot >= SOCK_ENCHANTMENT_SLOT ? enhancement.EnchantmentSlot - SOCK_ENCHANTMENT_SLOT : 255;
            valid = plan.Gems && GemAllowed(enhancement.Gem,request) && properties && properties->spellitemenchantement == enhancement.Enchantment && socket < MAX_ITEM_PROTO_SOCKETS && item->Socket[socket].Color && bool(item->Socket[socket].Color & 1) == bool(properties->color & 1);
        }
        else if (valid && enhancement.EnchantmentSlot == PERM_ENCHANTMENT_SLOT)
            valid = plan.Enchants && EnchantAllowed(enhancement.Enchantment,*item,request,plan);
        else if (valid)
            valid = plan.Gems && enhancement.EnchantmentSlot == BONUS_ENCHANTMENT_SLOT && enhancement.Enchantment == item->socketBonus;
        if (!valid)
        {
            error = "Stored gem/enchant no longer satisfies its frozen recipe, class, level or socket package.";
            return false;
        }
    }
    if (MetaPenalty(plan) > 0)
    {
        error = "Stored meta gem requirements are not active.";
        return false;
    }
    if (plan.Version >= 2)
    {
        Plan current = plan;
        ConfigureTargets(request,race,current);
        FinalizeRatings(request,current);
        if (current.HitTarget != plan.HitTarget || current.ExpertiseTarget != plan.ExpertiseTarget || current.DefenseTarget != plan.DefenseTarget || current.ActualHit != plan.ActualHit || current.ActualExpertise != plan.ActualExpertise || current.ActualDefense != plan.ActualDefense)
        {
            error = "Item/talent/race rating data changed after this blueprint was frozen. Create a new request; the old plan was not silently altered.";
            return false;
        }
    }
    return true;
}

std::string Describe(Request const& request, Plan const& plan);

std::unique_ptr<FFClassHandler> ClassHandler(uint8 level, FFSpec* spec)
{
    switch (spec->ffclass)
    {
        case CLASS_WARRIOR: return std::make_unique<FFWarriorClassHandler>(level,spec);
        case CLASS_PALADIN: return std::make_unique<FFPaladinClassHandler>(level,spec);
        case CLASS_HUNTER: return std::make_unique<FFHunterClassHandler>(level,spec);
        case CLASS_ROGUE: return std::make_unique<FFRogueClassHandler>(level,spec);
        case CLASS_PRIEST: return std::make_unique<FFPriestClassHandler>(level,spec);
        case CLASS_DEATH_KNIGHT: return std::make_unique<FFDeathKnightClassHandler>(level,spec);
        case CLASS_SHAMAN: return std::make_unique<FFShamanClassHandler>(level,spec);
        case CLASS_MAGE: return std::make_unique<FFMageClassHandler>(level,spec);
        case CLASS_WARLOCK: return std::make_unique<FFWarlockClassHandler>(level,spec);
        case CLASS_DRUID: return std::make_unique<FFDruidClassHandler>(level,spec);
        default: return {};
    }
}

bool Safe(Player* player, Request const& request, bool skipDK, std::string& error)
{
#ifdef FF_HAS_DUNGEON_MASTER
    auto* session = sDungeonMasterMgr->GetSessionByPlayer(player->GetGUID());
    if ((session && (session->IsActive() || session->IsComplete())) || sRoguelikeMgr->IsPlayerInRun(player->GetGUID()))
    {
        error = "Finish or abandon the active Dungeon Master/Roguelike run before preparing this character (including temporarily exited runs).";
        return false;
    }
#endif
    if (!player->IsAlive() || player->IsInCombat() || player->IsNonMeleeSpellCast(false) || player->IsBeingTeleported() || player->IsInFlight() || player->GetTransport() || player->GetTradeData() || player->InBattleground() || player->GetLootGUID() || (player->GetMap()->IsDungeon() && !(skipDK && player->GetMapId() == 609)))
        error = "Character must be alive, out of combat, outside all instances, without travel, trade or open loot. Leave/suspend the Dungeon Master expedition first.";
    else if (sPlayerbotsMgr.GetPlayerbotAI(player) && (!AllowBots || sRandomPlayerbotMgr.IsRandomBot(player)))
        error = "Bot preparation is disabled, or this is an autonomous random bot whose factory owns its spec/gear. Only explicitly enabled managed alt bots can be prepared.";
    else if (player->GetPet() || player->GetTemporaryUnsummonedPetNumber())
        error = "Dismiss your pet before preparation (including temporarily unsummoned pets). Stable pets and their records are preserved.";
    else if (!CanAdvance(player->GetLevel(), request.Level))
        error = "Down-leveling is disabled. Create a new character for lower-level tests.";
    else if (player->getClass() != request.Specialization->Class)
        error = "Character class changed since request creation.";
    else if (player->GetMapId() == 609 && !skipDK)
        error = "Finish the death knight introduction first, or explicitly enable FastForward.Preparation.SkipDeathKnightIntro.";
    else
        return true;
    return false;
}

void DiscardChanges(Player* player)
{
    auto const guid = player->GetGUID().GetCounter();
    auto const guildId = player->GetGuildId();
    auto* session = player->GetSession();
    // Kick alone eventually invokes LogoutPlayer(true), which would SAVE the
    // failed in-memory preparation. Explicitly discard before disconnecting.
    session->LogoutPlayer(false);
    sCharacterCache->RefreshCacheEntry(guid);
    if (auto* guild = sGuildMgr->GetGuildById(guildId))
        if (auto* member = guild->GetMember(ObjectGuid::Create<HighGuid::Player>(guid)))
            if (auto const* character = sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(guid)))
                member->SetLevel(character->Level);
    session->KickPlayer("FastForward validation/transaction failure");
}

bool AuthorizedJob(ChatHandler* handler, Job const& job)
{
    auto* session = handler->GetSession();
    if (!session)
        return true;

    if (!job.Guid)
        return session->GetSecurity() >= SEC_ADMINISTRATOR;

    if (session->GetAccountId() == job.Account)
        return true;

    std::string name;
    bool const exists = AccountMgr::GetName(job.Account,name);
    return JobAccess(false,session->GetSecurity() >= SEC_ADMINISTRATOR,true,false,exists,
        exists && session->GetSecurity() > AccountMgr::GetSecurity(job.Account,realm.Id.Realm));
}

void RecordItem(CharacterDatabaseTransaction transaction, uint32 jobId, Item const* item, uint8 slot, uint8 origin)
{
    // Same typed-numeric exception as the completion marker: this journal must
    // share Player::SaveToDB's transaction, never a separate module connection.
    transaction->Append("INSERT INTO ff_preparation_items (job_id,item_guid,item_entry,slot,origin) VALUES ({},{},{},{},{})",jobId,item->GetGUID().GetCounter(),item->GetEntry(),slot,origin);
}

bool GrantClassSupplies(Player* player, Request const& request, uint32 jobId, CharacterDatabaseTransaction transaction, std::vector<std::unique_ptr<MailDelivery>>& deliveries)
{
    std::vector<std::pair<uint32,uint32>> supplies;
    uint32 ammo = 0;
    if (player->getClass() == CLASS_SHAMAN)
        for (uint32 entry : {5175,5176,5177,5178})
            if (!player->HasItemCount(entry,1,true))
                supplies.emplace_back(entry,1);
    if (player->getClass() == CLASS_HUNTER)
    {
        auto* ranged = player->GetItemByPos(INVENTORY_SLOT_BAG_0,EQUIPMENT_SLOT_RANGED);
        if (ranged)
        {
            bool const bullets = ranged->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_GUN;
            ammo = request.Level == 80 ? (bullets ? 41164 : 41165) : request.Level == 70 ? (bullets ? 34582 : 34581) : (bullets ? 15997 : 18042);
            auto const* item = sObjectMgr->GetItemTemplate(ammo);
            if (!item || item->RequiredLevel > request.Level)
                return false;
            if (!player->HasItemCount(ammo,1))
                supplies.emplace_back(ammo,std::min(item->GetMaxStackSize(),1000u));
        }
    }
    MailDraft retrieval("FastForward: class supplies","Your inventory was full. Make room and retrieve these class supplies before combat.");
    bool mailed = false;
    for (auto const& [entry,count] : supplies)
    {
        // Item::CreateItem aborts on a missing template; it does not return null.
        // Bad module/class data must produce a rollback, not terminate the realm.
        auto const* prototype = sObjectMgr->GetItemTemplate(entry);
        if (!prototype || !prototype->GetMaxStackSize() || count > prototype->GetMaxStackSize())
            return false;
        auto* item = Item::CreateItem(entry,count,player);
        if (!item)
            return false;
        RecordItem(transaction,jobId,item,NULL_SLOT,2);
        ItemPosCountVec destination;
        if (player->CanStoreItem(NULL_BAG,NULL_SLOT,destination,item,false) == EQUIP_ERR_OK)
            player->StoreItem(destination,item,true);
        else
        {
            item->SaveToDB(transaction);
            retrieval.AddItem(item);
            mailed = true;
        }
    }
    if (mailed)
    {
        std::unique_ptr<MailDelivery> delivery;
        retrieval.SendMailTo(transaction,player,MailSender(player,MAIL_STATIONERY_GM),MAIL_CHECK_MASK_COPIED,0,0,false,true,&delivery);
        if (!delivery)
            return false;
        deliveries.push_back(std::move(delivery));
    }
    if (ammo && player->HasItemCount(ammo,1))
        player->SetAmmo(ammo);
    return true;
}

void Prepare(Job& job, Player* player)
{
    std::string error;
    Plan plan;
    if (!DecodeBlueprint(job.Snapshot,plan))
    {
        State(job,"failed","Stored preparation blueprint is invalid. No changes made.");
        return;
    }
    if (!Safe(player, job.Preparation,plan.SkipDeathKnightIntro,error))
    {
        // A busy character is retriable; no mutation, no repeated SQL each tick.
        std::string const wait = player->IsBeingTeleported() ? "teleport" : player->IsInCombat() ? "combat" :
            player->GetTradeData() || player->GetLootGUID() ? "trade_or_loot" :
            player->GetPet() || player->GetTemporaryUnsummonedPetNumber() ? "pet" :
            player->GetMap()->IsDungeon() ? "instance" : "target_busy";
        if (job.Error != error || job.Wait != wait)
            State(job,"queued",error,wait);
        return;
    }
    // A reservation knows the actual race only at first login. Its talent build,
    // cap, source policy and utilities were already frozen when reserved.
    bool const completeReservation = plan.Equipment.empty();
    auto const originalHash = plan.Fingerprint;
    if (completeReservation)
        ConfigureTargets(job.Preparation,player->getRace(),plan);
    if (completeReservation && (!PlanEquipment(job.Preparation,player->getRace(),plan,error) || !PlanEnhancements(job.Preparation,plan,error)))
    {
        State(job,"failed",error);
        return;
    }
    if (completeReservation)
    {
        FinalizeRatings(job.Preparation,plan);
        if (!ResolveTravel(job.Preparation,player->getRace(),plan,error))
        {
            State(job,"failed",error);
            return;
        }
    }
    if (plan.RequireStatCaps && !StatReady(plan))
    {
        State(job,"failed","Allowed source pool cannot meet all encounter stat goals with RequireStatCaps enabled.");
        return;
    }
    HashPlan(plan);
    if (!completeReservation && originalHash != plan.Fingerprint)
    {
        State(job,"failed","Stored preparation blueprint checksum mismatch. No changes made.");
        return;
    }
    if (!ValidateSnapshot(job.Preparation,player->getRace(),plan,error))
    {
        State(job,"failed",error);
        return;
    }
    std::vector<std::pair<uint8,std::unique_ptr<Item>>> items;
    for (auto const& entry : plan.Equipment)
    {
        // A restart/update can remove an item retained by an old blueprint.
        // Keep this guard adjacent to the factory as well as in ValidateSnapshot.
        auto const* prototype = sObjectMgr->GetItemTemplate(entry.Entry);
        if (!prototype || !prototype->GetMaxStackSize())
        {
            State(job,"failed","Frozen equipment item no longer exists or has an invalid stack definition. No changes made.");
            return;
        }
        std::unique_ptr<Item> item(Item::CreateItem(entry.Entry,1,player));
        if (!item)
        {
            State(job,"failed","Cannot allocate the validated gear set; no character changes made.");
            return;
        }
        items.emplace_back(entry.Slot,std::move(item));
    }
    Job resolved = job;
    resolved.Report = Describe(job.Preparation,plan);
    resolved.Snapshot = EncodeBlueprint(plan);
    if (!Persist(job,std::move(resolved),"plan_resolved") || !State(job,"applying"))
        return;

    auto* lockCheck = Jobs.GetPreparedStatement(SelectRequest);
    lockCheck->SetData(0,job.Preparation.RequestId);
    lockCheck->SetData(1,"0");
    auto locked = Jobs.Query(lockCheck);
    if (!locked || locked->Fetch()[9].Get<std::string>() != "applying" || locked->Fetch()[13].Get<std::string>() != EncodeBlueprint(plan))
    {
        State(job,"failed","Could not verify the durable apply lock and frozen blueprint. No character changes made.");
        return;
    }
    MutationGuard mutation(Mutating,player->GetGUID().GetCounter());
    auto transaction = CharacterDatabase.BeginTransaction();
    std::vector<std::unique_ptr<MailDelivery>> deliveries;
    auto original = std::make_unique<MailDraft>("FastForward: original equipment", "Your original equipment is preserved here. FastForward does not destroy your items.");
    uint8 attachments = 0;
    // Remove every replaced combat slot, including an old offhand replaced by a
    // two-hander. Mail is batched at the client's real 12-attachment limit.
    for (uint8 slot = 0; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
            continue;
        if (auto* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0,slot))
        {
            player->MoveItemFromInventory(INVENTORY_SLOT_BAG_0,slot,true);
            item->DeleteFromInventoryDB(transaction);
            item->SaveToDB(transaction);
            original->AddItem(item);
            RecordItem(transaction,job.Id,item,slot,0);
            if (++attachments == MAX_MAIL_ITEMS)
            {
                std::unique_ptr<MailDelivery> delivery;
                original->SendMailTo(transaction,player,MailSender(player,MAIL_STATIONERY_GM),MAIL_CHECK_MASK_COPIED,0,0,false,true,&delivery);
                if (!delivery)
                {
                    State(job,"failed","A mail hook vetoed equipment preservation. Preparation rolled back; original items remain in the database.");
                    deliveries.clear();
                    DiscardChanges(player);
                    return;
                }
                deliveries.push_back(std::move(delivery));
                original = std::make_unique<MailDraft>("FastForward: original equipment", "Your remaining original equipment.");
                attachments = 0;
            }
        }
    }
    if (attachments)
    {
        std::unique_ptr<MailDelivery> delivery;
        original->SendMailTo(transaction,player,MailSender(player,MAIL_STATIONERY_GM),MAIL_CHECK_MASK_COPIED,0,0,false,true,&delivery);
        if (!delivery)
        {
            State(job,"failed","A mail hook vetoed equipment preservation. Preparation rolled back; original items remain in the database.");
            deliveries.clear();
            DiscardChanges(player);
            return;
        }
        deliveries.push_back(std::move(delivery));
    }
    std::unique_ptr<FFSpec> legacySpec(FFSpecMgr::GetSpecInfo(job.Preparation.Specialization->Legacy,player->getClass()));
    auto handler = ClassHandler(job.Preparation.Level,legacySpec.get());
    bool const skipIntro = player->getClass() == CLASS_DEATH_KNIGHT && player->GetMapId() == 609 && plan.SkipDeathKnightIntro;
    if (skipIntro)
        handler->HandleClassFeatures(player);
    // Reset before GiveLevel: its internal InitTalentForLevel must never enter
    // the legacy non-deferred reset path for an inconsistent old talent count.
    player->resetTalents(true,true);
    player->GiveLevel(job.Preparation.Level);
    if (player->GetLevel() != job.Preparation.Level || player->CalculateTalentsPoints() != plan.Talents.size())
    {
        State(job,"failed","Core rejected the requested level or this character has a nonstandard talent budget. No character changes saved.");
        deliveries.clear();
        DiscardChanges(player);
        return;
    }
    handler->SetUtilityProgression(plan.Riding);
    handler->LearnSkills(player);
    if (player->getClass() != CLASS_DEATH_KNIGHT)
        handler->HandleClassFeatures(player);
    // The core's deferred-persistence reset leaves pets/DB flags alone and does
    // not auto-mail an old offhand. Every original combat slot is already staged.
    player->InitTalentForLevel();
    for (auto const& step : plan.Talents)
    {
        player->LearnTalent(step.Id,step.Rank);
        auto const* talent = sTalentStore.LookupEntry(step.Id);
        if (!player->HasTalent(talent->RankID[step.Rank],player->GetActiveSpec()))
        {
            State(job,"failed",Acore::StringFormat("Core rejected talent {} rank {}. No character changes saved.",step.Id,step.Rank + 1));
            deliveries.clear();
            DiscardChanges(player);
            return;
        }
    }
    if (player->GetFreeTalentPoints())
    {
        State(job,"failed","Talent application was rejected by the core. Character disconnected without saving; review template/talent budget.");
        deliveries.clear();
        DiscardChanges(player);
        return;
    }
    // Talent-granted abilities now exist; train only their legitimate higher
    // ranks. The class adapter skips an unowned talent's first-rank chain.
    handler->LearnSkills(player);
    for (auto& [slot,item] : items)
    {
        for (auto const& enchant : plan.Enhancements)
            if (enchant.Slot == slot)
                item->SetEnchantment(EnchantmentSlot(enchant.EnchantmentSlot),enchant.Enchantment,0,0);
        uint16 destination = 0;
        InventoryResult const equipResult = player->CanEquipItem(slot,destination,item.get(),false,false);
        if (equipResult != EQUIP_ERR_OK)
        {
            State(job,"failed",Acore::StringFormat("Core loadout validation rejected item {} in slot {}: equip-error={} subclass={} dual-wield={} titan-grip={}. Disconnected without saving.",item->GetEntry(),slot,uint32(equipResult),item->GetTemplate()->SubClass,player->CanDualWield(),player->CanTitanGrip()));
            deliveries.clear();
            DiscardChanges(player);
            return;
        }
        RecordItem(transaction,job.Id,item.get(),slot,1);
        player->EquipItem(destination,item.release(),true);
    }
    if (!GrantClassSupplies(player,job.Preparation,job.Id,transaction,deliveries))
    {
        State(job,"failed","Cannot prepare class supplies or their retrieval mail; no character changes saved.");
        deliveries.clear();
        DiscardChanges(player);
        return;
    }
    player->UpdateSkillsToMaxSkillsForLevel();
    player->SetFullHealth();
    player->SetPower(POWER_MANA,player->GetMaxPower(POWER_MANA));
    player->SendTalentsInfoData(false);
    for (auto spell : plan.Travel.Spells)
        player->learnSpell(spell);
    for (auto node : plan.Travel.Nodes)
        player->m_taxi.SetTaximaskNode(node); // Validated 1..TaxiMaskSize*32 before mutation.
    player->SaveToDB(transaction,false,false);
    bool const relocation = plan.Travel.Relocate || skipIntro;
    auto const city = plan.Travel.Relocate ? plan.Travel.City :
        (player->GetTeamId() == TEAM_ALLIANCE ? Capital::Stormwind : Capital::Orgrimmar);
    auto const arrival = CityArrival(city);
    WorldLocation const capital(arrival.Map,arrival.X,arrival.Y,arrival.Z,arrival.O);
    if (relocation)
        Player::SavePositionInDB(capital,arrival.Zone,player->GetGUID(),transaction);
    // Gear completion and destination are atomic. Relocating is durable and is
    // never recovered as applying/queued; retries can only finish the journey.
    std::string const savedState = relocation ? "relocating" : "completed";
    transaction->Append("INSERT INTO ff_preparation_events (job_id,revision,attempt,event_code,from_s"
        "tate,to_state,actor_kind,source) VALUES ({},{},{},'character_saved','applyin"
        "g','{}','system','worker')",
        job.Id,job.Revision + 1,job.Attempts,savedState);
    transaction->Append("UPDATE ff_preparation_jobs SET state='{}',error='',wait_reason_code='',plan_"
        "hash={},revision=revision+1,used_at=CURRENT_TIMESTAMP,state_changed_at=CURRE"
        "NT_TIMESTAMP,completed_at=IF({}=1,CURRENT_TIMESTAMP,NULL),updated_at=CURRENT"
        "_TIMESTAMP WHERE id={} AND revision={} AND state='applying'",
        savedState,plan.Fingerprint,relocation ? 0 : 1,job.Id,job.Revision);
    if (!relocation)
        transaction->Append("DELETE FROM ff_preparation_target_locks WHERE job_id={}",job.Id);

    // A single bounded job is committed before returning to the world loop, so
    // a concurrent logout/autosave cannot save an uncommitted in-memory result.
    // The SOAP command itself has already returned its durable queued ACK.
    // Native character/item/mail prepared statements are ASYNC-only in the core.
    // Execute on that DB worker, then wait before yielding the world job; using
    // DirectCommitTransaction on its synchronous connection would assert.
    auto persistence = CharacterDatabase.AsyncCommitTransaction(transaction);
    bool const saved = persistence.m_future.get();
    auto* verify = Jobs.GetPreparedStatement(SelectRequest);
    verify->SetData(0,job.Preparation.RequestId);
    verify->SetData(1,"0");
    auto committed = Jobs.Query(verify);
    auto const persistenceOutcome = ResolvePersistenceOutcome(saved,
        committed && committed->Fetch()[9].Get<std::string>() == savedState);
    if (persistenceOutcome != PersistenceOutcome::Failed)
    {
        if (persistenceOutcome == PersistenceOutcome::CompletedDiagnosticWarning)
            LOG_ERROR("module", "FastForward: job {} character transaction committed, but diagnostic marker read failed or differed. Keeping confirmed completion; inspect database connectivity/marker without replaying the job.",job.Id);
        for (auto& delivery : deliveries)
            delivery->Publish();
        if (committed)
            job = ReadJob(committed->Fetch());
        else
        {
            ++job.Revision;
            job.Used = uint64(std::time(nullptr));
        }
        job.State = savedState;
        job.Snapshot = EncodeBlueprint(plan);
        job.Error.clear();
        sCharacterCache->RefreshCacheEntry(player->GetGUID().GetCounter());
        auto* botAi = sPlayerbotsMgr.GetPlayerbotAI(player);
        if (ShouldRefreshManagedBotStrategies(persistenceOutcome,botAi != nullptr,
            botAi && IsSelfBot(player),botAi && sRandomPlayerbotMgr.IsRandomBot(player)))
            // Same API as Playerbots' native talent switch/apply command. This
            // is intentionally after the character transaction's commit ACK.
            botAi->ResetStrategies();
        ChatHandler(player->GetSession()).SendSysMessage("FastForward preparation saved. Check ff status for pending travel. Original equipment is in your mailbox.");
        if (player->getClass() == CLASS_SHAMAN)
            ChatHandler(player->GetSession()).SendSysMessage("Retrieve any existing totem tools stored in your bank before combat. Full-bag class supplies were mailed; unique totems are not duplicated.");
        if (player->getClass() == CLASS_HUNTER)
            ChatHandler(player->GetSession()).SendSysMessage("Ammunition is equipped when present in your bags. If your bags were full, retrieve your class-supply mail before combat.");
        if (!StatReady(plan))
            ChatHandler(player->GetSession()).SendSysMessage("This source-correct set still has an encounter stat-cap shortfall. Check ff status for hit/expertise/defense targets; completion does not claim raid readiness.");
        if (relocation)
        {
            if (skipIntro)
                player->SetPhaseMask(1,true);
            // No access to player after TeleportTo: hooks may disconnect it.
            if (!player->TeleportTo(capital))
            {
                LOG_ERROR("module.fastforward", "Job {} saved; relocation rejected. Reconnect at the saved destination.",job.Id);
                if (auto* connected = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(job.Guid)))
                    DiscardChanges(connected);
            }
        }
    }
    else
    {
        State(job,"failed","Character transaction failed. Disconnected without saving. Inspect durable job state before retrying.");
        DiscardChanges(player);
    }
}

void FinishRelocation(Job& job, Player* player)
{
    Plan plan;
    if (!DecodeBlueprint(job.Snapshot,plan))
    {
        // Never re-run gear if a post-commit blueprint is damaged.
        LOG_ERROR("module.fastforward", "Job {} relocation blueprint invalid; manual inspection required",job.Id);
        return;
    }
    uint64 const storedHash = plan.Fingerprint;
    HashPlan(plan);
    if (storedHash != plan.Fingerprint || (plan.Travel.Relocate &&
        (plan.Travel.Policy != 1 || plan.Travel.Race != player->getRace() ||
            plan.Travel.City != LevelCapital(job.Preparation.Level,player->getRace()))))
    {
        std::string const error = "Saved travel blueprint differs from the committed character profile; manual inspection required.";
        if (job.Error != error)
            State(job,"relocating",error);
        return;
    }
    auto const city = plan.Travel.Relocate ? plan.Travel.City :
        (player->GetTeamId() == TEAM_ALLIANCE ? Capital::Stormwind : Capital::Orgrimmar);
    auto const arrival = CityArrival(city);
    if (player->IsBeingTeleported())
        return;
    if (player->GetMapId() == arrival.Map && player->GetDistance(arrival.X,arrival.Y,arrival.Z) < 30.0f)
    {
        // Read back completion before removing the retry entry from memory.
        State(job,"completed");
        auto* query = Jobs.GetPreparedStatement(SelectRequest);
        query->SetData(0,job.Preparation.RequestId);
        query->SetData(1,"0");
        auto stored = Jobs.Query(query);
        if (!stored || stored->Fetch()[9].Get<std::string>() != "completed")
            job.State = "relocating";
        return;
    }
    std::string error;
    if (!Safe(player,job.Preparation,plan.SkipDeathKnightIntro,error))
        return;
    WorldLocation const destination(arrival.Map,arrival.X,arrival.Y,arrival.Z,arrival.O);
    auto transaction = CharacterDatabase.BeginTransaction();
    Player::SavePositionInDB(destination,arrival.Zone,player->GetGUID(),transaction);
    auto persistence = CharacterDatabase.AsyncCommitTransaction(transaction);
    if (!persistence.m_future.get())
        return;
    if (!player->TeleportTo(destination))
        if (auto* connected = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(job.Guid)))
            DiscardChanges(connected);
}

bool Ready(ChatHandler* handler, bool json)
{
    if (Enabled && DatabaseReady && !Sources.empty())
        return true;
    Reply(handler,json,false,"unavailable","Preparation is disabled or its additive migration/source catalog is unavailable. Check worldserver logs.");
    return false;
}

bool Resolve(ChatHandler* handler, std::string const& args, bool reserve, Request& request, uint32& account, uint32& guid, uint8& race)
{
    std::istringstream input(args);
    std::string target;
    input >> target;
    CharacterCacheEntry const* character = nullptr;
    if (!reserve)
    {
        if (!normalizePlayerName(target) || !(character = sCharacterCache->GetCharacterCacheByName(target)))
        {
            Reply(handler,args.find("--format json") != std::string::npos,false,"invalid","Character not found.");
            return false;
        }
        guid = character->Guid.GetCounter();
        account = character->AccountId;
        race = character->Race;
        if ((!handler->GetSession() || handler->GetSession()->GetAccountId() != character->AccountId) && handler->HasLowerSecurity(nullptr,character->Guid,true))
            return false;
    }
    else
    {
        std::transform(target.begin(),target.end(),target.begin(),[](unsigned char ch) { return char(std::toupper(ch)); });
        account = AccountMgr::GetId(target);
        if (!account)
        {
            Reply(handler,args.find("--format json") != std::string::npos,false,"invalid","Account not found.");
            return false;
        }
        // New-character reservations are administrator-only, including in-game.
        if (handler->GetSession() && handler->GetSession()->GetSecurity() < SEC_ADMINISTRATOR)
        {
            Reply(handler,false,false,"forbidden","Account reservations require administrator security.");
            return false;
        }
    }
    std::string error;
    if (!Parse(args, character ? character->Class : 0,reserve,request,error))
    {
        Reply(handler,args.find("--format json") != std::string::npos,false,"invalid",error);
        return false;
    }
    if (character && !CanAdvance(character->Level,request.Level))
    {
        Reply(handler,request.Json,false,"invalid","Down-leveling is disabled. Create a new character for lower-level tests.");
        return false;
    }
    if (!sFastForward->IsLevelAllowed(request.Level))
    {
        Reply(handler,request.Json,false,"invalid","Requested level is disabled by FastForward.MinAllowableLevel/MaxAllowableLevel.");
        return false;
    }
    return Ready(handler,request.Json);
}

std::string Describe(Request const& request, Plan const& plan)
{
    std::string report = Acore::StringFormat("level={} role={} spec={} gear={} raid={} talent-points={} plan={} package=v{} enchant-rank={} gem-quality={} enemy-level={} hit={}/{} expertise={}/{} defense-rating={}/{} stat-ready={} items=",request.Level,RoleName(request.Specialization->CombatRole),request.Specialization->Name,GearName(request.Equipment),request.Raid,plan.Talents.size(),plan.Fingerprint,plan.Version,plan.EnchantRankCap,plan.GemQuality,plan.EnemyLevel,plan.ActualHit,plan.HitTarget,plan.ActualExpertise,plan.ExpertiseTarget,plan.ActualDefense,plan.DefenseTarget,StatReady(plan) ? "yes" : "NO: allowed source pool has a cap shortfall");
    for (auto const& item : plan.Equipment)
        report += Acore::StringFormat("{}:{}[source={}] ",item.Slot,item.Entry,item.Source);
    report += " talents=";
    for (auto const& talent : plan.Talents)
        report += Acore::StringFormat("{}:{} ",talent.Id,talent.Rank + 1);
    report += " enhancements=";
    for (auto const& enchant : plan.Enhancements)
        report += Acore::StringFormat("{}:{}:{}[gem={}] ",enchant.Slot,enchant.EnchantmentSlot,enchant.Enchantment,enchant.Gem);
    if (request.Specialization->Class == 6 && request.Level < 80)
        report += " Native Vanilla/TBC sources contain no DK sigil; ranged slot intentionally empty.";
    if (request.Specialization->Class == 7)
        report += " Existing unique totem tools in your bank must be retrieved before combat; they are not duplicated.";
    report += Acore::StringFormat(" travel-policy={} riding={} mounts={} taxi-nodes={} destination={} homebind=preserved",
        plan.Travel.Policy,plan.Riding,plan.Travel.Spells.size(),plan.Travel.Nodes.size(),CityArrival(plan.Travel.City).Name);
    return report;
}

bool BeginAdmission(uint32 account, uint32 guid, std::vector<CharacterAdmissionMgr::Ticket>& tickets)
{
    auto& manager = CharacterAdmissionMgr::Instance();
    if (!manager.IsActive())
        return true;
    if (guid)
    {
        auto character = manager.BeginLoad(guid, account);
        if (!character)
            return false;
        tickets.push_back(std::move(character));
    }
    auto capacity = manager.BeginAccountChange(account);
    if (!capacity)
        return false;
    tickets.push_back(std::move(capacity));
    return true;
}

bool Submit(ChatHandler* handler, char const* args, bool reserve)
{
    Request request;
    uint32 account = 0, guid = 0;
    uint8 race = 1;
    if (!Resolve(handler, args ? args : "", reserve, request, account, guid, race))
        return true;
    if (request.RequestId.empty())
    {
        // An explicit key is required for SOAP/console to make transport retries
        // safe. In-game operators receive a generated key in the ACK.
        if (!handler->GetSession())
        {
            Reply(handler,request.Json,false,"invalid","Console/SOAP mutations require --request-id <unique-key>.");
            return true;
        }
        static uint32 sequence = 0;
        request.RequestId = Acore::StringFormat("gm-{}-{}-{}",handler->GetSession()->GetAccountId(),std::chrono::system_clock::now().time_since_epoch().count(),++sequence);
    }
    auto* query = Jobs.GetPreparedStatement(SelectRequest);
    query->SetData(0,request.RequestId);
    query->SetData(1,"0");
    std::string const payload = request.Payload(account,guid);
    if (auto result = Jobs.Query(query))
    {
        auto const previous = ReadJob(result->Fetch());
        bool const same = previous.Payload == payload;
        if (same)
            ReplyJob(handler,previous,request.Json);
        else
            Reply(handler,request.Json,false,"conflict","request-id already belongs to a different payload.",previous.Id);
        return true;
    }
    std::vector<CharacterAdmissionMgr::Ticket> admission;
    if (!BeginAdmission(account, guid, admission))
    {
        Reply(handler, request.Json, false, "busy",
              "Target has a coordinated offline operation. No preparation queued.");
        return true;
    }
    // Validate talent availability for reservations too. Race-dependent gear is
    // resolved only after the actual matching character logs in.
    Plan plan;
    std::string error;
    CaptureConfiguration(request,plan);
    if (!(reserve ? PlanTalents(request,plan.Talents,error) : BuildPlan(request,race,plan,error)))
    {
        Reply(handler,request.Json,false,"invalid",error);
        return true;
    }
    if (reserve)
        ConfigureTargets(request,0,plan);
    HashPlan(plan);
    uint64 birth = 0;
    std::string characterName;
    if (guid)
    {
        auto* identity = Jobs.GetPreparedStatement(SelectIdentity);
        identity->SetData(0,guid);
        auto row = Jobs.Query(identity);
        if (!row || row->Fetch()[0].Get<uint32>() != account || row->Fetch()[1].Get<uint8>() !=
            request.Specialization->Class)
        {
            Reply(handler,request.Json,false,"failed","Target identity cannot be verified. No changes made.");
            return true;
        }
        birth = row->Fetch()[2].Get<uint64>();
        characterName = row->Fetch()[3].Get<std::string>();
    }
    auto transaction = std::make_shared<Transaction<Connection>>();
    auto* insert = Jobs.GetPreparedStatement(InsertJob);
    insert->SetData(0,request.RequestId);
    insert->SetData(1,payload);
    insert->SetData(2,account);
    insert->SetData(3,guid);
    insert->SetData(4,request.Specialization->Class);
    insert->SetData(5,request.Level);
    insert->SetData(6,uint8(request.Equipment));
    insert->SetData(7,request.Specialization->Name);
    insert->SetData(8,reserve ? "reserved" : "queued");
    insert->SetData(9,handler->GetSession() ? "gm-account:" + std::to_string(handler->GetSession()->GetAccountId()) : "authenticated-core-console-or-soap");
    insert->SetData(10,EncodeBlueprint(plan));
    insert->SetData(11,reserve ? "reservation" : "apply");
    std::string accountName;
    AccountMgr::GetName(account,accountName);
    insert->SetData(12,accountName);
    insert->SetData(13,characterName);
    insert->SetData(14,birth);
    insert->SetData(15,guid);
    transaction->Append(insert);
    auto const actor = Operator(handler);
    auto* audit = Jobs.GetPreparedStatement(InsertCreatedEvent);
    audit->SetData(0,actor.Kind);
    audit->SetData(1,actor.Account);
    audit->SetData(2,actor.Source);
    audit->SetData(3,request.RequestId);
    transaction->Append(audit);
    auto* slot = Jobs.GetPreparedStatement(InsertCreatedLock);
    slot->SetData(0,request.RequestId);
    transaction->Append(slot);
    bool const acknowledged = Commit(transaction);
    query = Jobs.GetPreparedStatement(SelectRequest);
    query->SetData(0,request.RequestId);
    query->SetData(1,"0");
    auto stored = Jobs.Query(query);
    if (!stored || !acknowledged)
    {
        Reply(handler,request.Json,false,"conflict",
            "Request was not acknowledged; the target/request-id may already be owned. Qu"
            "ery status before retrying.");
        return true;
    }
    auto job = ReadJob(stored->Fetch());
    if (job.Payload != payload)
    {
        Reply(handler,request.Json,false,"conflict","request-id was concurrently used for another payload.");
        return true;
    }
    ReplyJob(handler,job,request.Json);
    return true;
}

class PreparationWorld final : public WorldScript
{
public:
    PreparationWorld() : WorldScript("FastForwardPreparationWorld") { }
    void OnAfterConfigLoad(bool /*reload*/) override
    {
        Enabled = sConfigMgr->GetOption<bool>("FastForward.Enable",false) && sConfigMgr->GetOption<bool>("FastForward.Preparation.Enable",true);
        AllowBots = sConfigMgr->GetOption<bool>("FastForward.Preparation.AllowBots",false);
        SkipDeathKnightIntro = sConfigMgr->GetOption<bool>("FastForward.Preparation.SkipDeathKnightIntro",false);
        Riding = sConfigMgr->GetOption<bool>("FastForward.Preparation.Riding",false);
        Mounts = sConfigMgr->GetOption<bool>("FastForward.Preparation.Mounts",false);
        auto const taxiMode = sConfigMgr->GetOption<std::string>("FastForward.Preparation.TaxiNodes","none");
        auto const cityMode = sConfigMgr->GetOption<std::string>("FastForward.Preparation.Relocation","none");
        TaxiProfile = taxiMode == "profile";
        Relocate = cityMode == "level-capital";
        if ((taxiMode != "none" && !TaxiProfile) || (cityMode != "none" && !Relocate) || (Mounts && !Riding))
        {
            Enabled = false;
            LOG_ERROR("module.fastforward", "Invalid preparation travel configuration; check Riding/Mounts/TaxiNodes/Relocation");
        }
        Gems = sConfigMgr->GetOption<bool>("FastForward.Preparation.Gems",false);
        Enchants = sConfigMgr->GetOption<bool>("FastForward.Preparation.Enchants",false);
        OptimizeStats = sConfigMgr->GetOption<bool>("FastForward.Preparation.OptimizeStats",true);
        RequireStatCaps = sConfigMgr->GetOption<bool>("FastForward.Preparation.RequireStatCaps",false);
        EnemyDifferences[0] = std::clamp(sConfigMgr->GetOption<uint8>("FastForward.Preparation.NormalEnemyLevelDifference",2),uint8(0),uint8(3));
        EnemyDifferences[1] = std::clamp(sConfigMgr->GetOption<uint8>("FastForward.Preparation.HeroicEnemyLevelDifference",2),uint8(0),uint8(3));
        EnemyDifferences[2] = std::clamp(sConfigMgr->GetOption<uint8>("FastForward.Preparation.PreRaidEnemyLevelDifference",3),uint8(0),uint8(3));
        JobsPerTick = std::clamp(sConfigMgr->GetOption<uint32>("FastForward.Preparation.JobsPerSecond",1),1u,10u);
        auto const legacyWindow = sConfigMgr->GetOption<uint32>("FastForward.Preparation.MaxQueuedJobs",128,false);
        MaxLoadedJobs = sConfigMgr->GetOption<uint32>("FastForward.Preparation.MaxLoadedJobs",legacyWindow,false);
        if (!MaxLoadedJobs || MaxLoadedJobs > 10000)
        {
            MaxLoadedJobs = 128;
            LOG_ERROR("module.fastforward", "MaxLoadedJobs must be 1..10000; using default 128");
        }
        for (uint8 i = 0; i < 3; ++i)
        {
            std::string const level = i == 0 ? "60" : i == 1 ? "70" : "80";
            NormalCaps[i] = sConfigMgr->GetOption<uint32>("FastForward.Preparation.NormalCap" + level,NormalCaps[i]);
            HeroicCaps[i] = i ? sConfigMgr->GetOption<uint32>("FastForward.Preparation.HeroicCap" + level,HeroicCaps[i]) : 0;
            PreRaidCaps[i] = sConfigMgr->GetOption<uint32>("FastForward.Preparation.PreRaidCap" + level,PreRaidCaps[i]);
            auto parseMaps = [i,&level](std::array<std::unordered_set<uint32>,3>& maps, char const* mode)
            {
                maps[i].clear();
                auto text = sConfigMgr->GetOption<std::string>("FastForward.Preparation." + std::string(mode) + "Maps" + level,"");
                std::replace(text.begin(),text.end(),',',' ');
                std::istringstream input(text);
                std::string token;
                while (input >> token)
                {
                    uint32 map = 0;
                    if (Number(token,map))
                        maps[i].insert(map);
                    else
                        LOG_ERROR("module.fastforward","Invalid {} map id in level {} profile: {}",mode,level,token);
                }
            };
            parseMaps(NormalMaps,"Normal");
            if (i)
                parseMaps(HeroicMaps,"Heroic");
            else
                HeroicMaps[i].clear();
        }
        PreRaidSources = Normal | Heroic;
        if (sConfigMgr->GetOption<bool>("FastForward.Preparation.PreRaid.Quests",true)) PreRaidSources |= Quest;
        if (sConfigMgr->GetOption<bool>("FastForward.Preparation.PreRaid.Crafting",true)) PreRaidSources |= Craft;
        if (sConfigMgr->GetOption<bool>("FastForward.Preparation.PreRaid.EmblemVendors",true)) PreRaidSources |= Vendor;
        EnhancementProfiles.clear();
        for (auto const& spec : Specs())
            for (uint8 level : {60,70,80})
                for (auto gear : {Gear::Normal,Gear::Heroic,Gear::PreRaid})
                {
                    std::string const group = "." + std::to_string(level) + "." + GearName(gear);
                    std::string const suffix = group + "." + spec.ClassName + "." + spec.Name;
                    auto option = [&group,&suffix](char const* name, auto fallback)
                    {
                        return sConfigMgr->GetOption(std::string("FastForward.Preparation.") + name + suffix,sConfigMgr->GetOption(std::string("FastForward.Preparation.") + name + group,fallback,false),false);
                    };
                    uint32 const rank = level == 60 ? (gear == Gear::Normal ? 285 : 300) : level == 70 ? (gear == Gear::Normal ? 330 : gear == Gear::Heroic ? 350 : 375) : (gear == Gear::Normal ? 400 : gear == Gear::Heroic ? 425 : 450);
                    uint32 const quality = gear == Gear::Normal ? 2 : gear == Gear::Heroic || level == 70 ? 3 : 4;
                    uint32 const gemLevel = level == 70 ? (gear == Gear::Normal ? 60 : 70) : (gear == Gear::Normal ? 70 : 80);
                    EnhancementProfiles[{level,gear,spec.Legacy}] = {option("Gems",Gems),option("Enchants",Enchants),std::clamp(option("EnchantRankCap",rank),1u,450u),std::clamp(option("GemQuality",quality),2u,4u),std::clamp(option("GemItemLevel",gemLevel),1u,80u)};
                }
    }
    void OnStartup() override
    {
        CharacterAdmissionMgr::Instance().RegisterCheck(
            "fastforward.persistence",
            [](uint32 guid)
            {
                if (!DatabaseReady)
                    return Acore::AdmissionFailure::Saving;
                for (auto const& [id, job] : Active)
                    if (job.Guid == guid && (job.State == "applying" || job.State == "relocating"))
                        return Acore::AdmissionFailure::Saving;
                return Acore::AdmissionFailure::None;
            });
        Jobs.SetConnectionInfo(sConfigMgr->GetOption<std::string>("CharacterDatabaseInfo", ""), 0, 1);
        if (Jobs.Open() || !Jobs.PrepareStatements())
        {
            LOG_ERROR("module.fastforward",
                      "Preparation database unavailable. Apply additive ff_preparation_jobs migration; legacy base SQL "
                      "must not be reimported.");
            return;
        }
        DatabaseReady = true;
        // An applying marker without a character_saved event cannot have committed
        // its native character transaction. Legacy unknown outcomes remain failed.
        while (auto rows = Jobs.Query(Jobs.GetPreparedStatement(SelectInterrupted)))
        {
            bool progressed = false;
            do
            {
                auto job = ReadJob(rows->Fetch());
                Job next = job;
                bool const unused = job.HistoryComplete && !job.Used && !HasItems(job);
                next.State = unused ? "queued" : "failed";
                next.Error = unused ? "Recovered after worldserver restart." :
                    "Legacy interrupted outcome is unproven; inspect manually.";
                progressed |= Persist(job,std::move(next),"recovered_after_restart",{},"worldserver restart",{},{},
                    unused);
            } while (rows->NextRow());
            if (!progressed)
                break;
        }
        if (Enabled)
            LoadSources();
    }
    void OnUpdate(uint32 diff) override
    {
        if (!Enabled || !DatabaseReady || Sources.empty() || (Tick += diff) < 1000)
            return;
        Tick = 0;
        LoadJobs();
        ProcessWorkerWindow(Active,WorkerCursor,JobsPerTick,[](Job& job)
        {
            auto* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(job.Guid));
            if (!job.Preparation.Specialization || !Identity(job,player))
            {
                auto const message = "Target is missing, replaced, transferred or its legacy binding identity is u"
                    "nproven. Manual inspection required.";
                if (job.Error != message)
                    State(job,job.State == "relocating" ? "relocating" : "failed",message);
                return false;
            }
            if (!player)
                return false;

            if (job.State == "relocating")
                FinishRelocation(job,player);
            else if (job.State == "queued")
                Prepare(job,player);

            return job.State != "queued";
        });
        Active.clear();
    }
    void OnShutdown() override
    {
        CharacterAdmissionMgr::Instance().UnregisterCheck("fastforward.persistence");
        if (DatabaseReady)
            Jobs.Close();
        DatabaseReady = false;
    }
};

class PreparationPlayer final : public PlayerScript
{
public:
    PreparationPlayer() : PlayerScript("FastForwardPreparationPlayer") { }
    bool OnPlayerCanGiveMailRewardAtGiveLevel(Player* player, uint8 /*level*/) override
    {
        return AllowsAutomaticRewards(Mutating,player->GetGUID().GetCounter());
    }
    bool OnPlayerBeforeAchievementComplete(Player* player, AchievementEntry const* /*achievement*/) override
    {
        // Core achievement completion may claim a realm-first and send reward
        // mail in its own transaction. Administrative preparation must never
        // perform those side effects before its character transaction commits.
        return AllowsAutomaticRewards(Mutating,player->GetGUID().GetCounter());
    }
    void OnPlayerFirstLogin(Player* player) override
    {
        if (!Enabled || !DatabaseReady)
            return;
        if (player->GetTotalPlayedTime())
            return;

        auto* query = Jobs.GetPreparedStatement(SelectReserved);
        query->SetData(0,player->GetSession()->GetAccountId());
        query->SetData(1,player->getClass());
        auto row = Jobs.Query(query);
        if (!row)
            return;

        auto job = ReadJob(row->Fetch());
        if (!FirstLoginMatches(player->GetSession()->GetAccountId(),player->getClass(),player->GetTotalPlayedTime(),
            job.Account,job.Class))
            return;

        auto* identity = Jobs.GetPreparedStatement(SelectIdentity);
        identity->SetData(0,player->GetGUID().GetCounter());
        auto character = Jobs.Query(identity);
        if (!character)
            return;

        Job next = job;
        next.Guid = player->GetGUID().GetCounter();
        next.Birth = character->Fetch()[2].Get<uint64>();
        next.CharacterName = character->Fetch()[3].Get<std::string>();
        next.State = "queued";
        next.Wait = "worker";
        Persist(job,std::move(next),"character_bound",Actor{"system",0,"first_login"});
    }
};
}

bool Preview(ChatHandler* handler, char const* args)
{
    Request request;
    uint32 account = 0, guid = 0;
    uint8 race = 1;
    if (!Resolve(handler,args ? args : "",false,request,account,guid,race))
        return true;
    Plan plan;
    std::string error;
    if (!BuildPlan(request,race,plan,error))
        Reply(handler,request.Json,false,"invalid",error);
    else
    {
        Job preview;
        preview.Guid = guid;
        preview.Preparation = request;
        preview.State = "preview";
        preview.Report = Describe(request,plan) + " Existing equipment will be mailed. Only active spec is replaced. Travel follows the frozen profile; gold, reputation and homebind are preserved.";
        preview.Snapshot = EncodeBlueprint(plan);
        ReplyJob(handler,preview,request.Json);
    }
    return true;
}

bool Apply(ChatHandler* handler, char const* args) { return Submit(handler,args,false); }
bool Reserve(ChatHandler* handler, char const* args) { return Submit(handler,args,true); }

namespace
{
std::string Option(ManagementOptions const& options, std::string const& name)
{
    auto const found = options.Values.find(name);
    return found == options.Values.end() ? "" : found->second;
}

bool ManagementReady(ChatHandler* handler, bool json)
{
    if (DatabaseReady && Jobs.Query(Jobs.GetPreparedStatement(SelectHealth)))
        return true;

    Reply(handler,json,false,"DB_FAILURE","Preparation database/schema is unavailable. No success can be confirmed.");
    return false;
}

bool Options(ChatHandler* handler, char const* args, ManagementOptions& options)
{
    std::string error;
    if (!ParseManagement(args ? args : "",options,error))
    {
        Reply(handler,args && std::string(args).find("--format json") != std::string::npos,false,"invalid",error);
        return false;
    }
    return ManagementReady(handler,options.Json);
}

bool Lookup(ChatHandler* handler, ManagementOptions const& options, Job& job)
{
    auto const explicitId = Option(options,"--job-id");
    auto const explicitRequest = Option(options,"--request-id");
    auto const key = !explicitRequest.empty() ? explicitRequest : options.Key;
    uint32 const id = !explicitId.empty() ? JobNumber(explicitId) : !options.Key.empty() ? JobNumber(key) : 0;
    if (key.empty() && !id)
    {
        Reply(handler,options.Json,false,"invalid","Use --job-id ID or --request-id KEY.");
        return false;
    }
    auto* query = Jobs.GetPreparedStatement(SelectRequest);
    query->SetData(0,key);
    query->SetData(1,id);
    auto result = Jobs.Query(query);
    if (!result)
    {
        if (ManagementReady(handler,options.Json))
            Reply(handler,options.Json,false,"not-found","No accessible preparation job/request-id.");
        return false;
    }
    if (result->GetRowCount() > 1)
    {
        Reply(handler,options.Json,false,"AMBIGUOUS_REFERENCE",
            "Numeric request-id matches another job ID; use --job-id or --request-id.");
        return false;
    }
    job = ReadJob(result->Fetch());
    if (!AuthorizedJob(handler,job))
    {
        Reply(handler,options.Json,false,"not-found","No accessible preparation job/request-id.");
        return false;
    }
    return true;
}

bool Mutate(ChatHandler* handler, char const* args, std::string const& action)
{
    ManagementOptions options;
    Job job;
    if (!Options(handler,args,options) || !Lookup(handler,options,job))
        return true;

    auto operation = Option(options, "--operation-id");
    auto reason = Option(options, "--reason");
    if (reason.empty())
        reason = action == "cancel" ? "manual_cancel" : action;

    if (operation.empty() && action != "cancel")
    {
        if (!handler->GetSession())
        {
            Reply(handler,options.Json,false,"invalid","Console/SOAP retry and restore require --operation-id KEY.",
                job.Id);
            return true;
        }
        static uint32 sequence = 0;
        operation = Acore::StringFormat("gm-{}-{}-{}",handler->GetSession()->GetAccountId(),
            std::chrono::system_clock::now().time_since_epoch().count(),++sequence);
    }
    auto const actor = Operator(handler);
    std::string const payload = Acore::StringFormat("{}:{}:{}:{}:{}",action,job.Id,actor.Kind,actor.Account,reason);
    if (!operation.empty())
    {
        auto* query = Jobs.GetPreparedStatement(SelectOperation);
        query->SetData(0,operation);
        if (auto row = Jobs.Query(query))
        {
            bool const same = row->Fetch()[0].Get<uint32>() == job.Id && row->Fetch()[1].Get<std::string>() == payload;
            if (same)
                ReplyJob(handler,job,options.Json,operation);
            else
                Reply(handler,options.Json,false,"conflict",
                    "operation-id already belongs to another operation payload.",job.Id);
            return true;
        }
    }
    if (action == "cancel" && job.State == "cancelled")
    {
        ReplyJob(handler,job,options.Json);
        return true;
    }
    std::vector<CharacterAdmissionMgr::Ticket> admission;
    if (!BeginAdmission(job.Account, job.Guid, admission))
    {
        Reply(handler, options.Json, false, "busy", "Target has a coordinated offline operation. No job changed.",
              job.Id);
        return true;
    }
    bool const unused = UnusedProof(job);
    bool const restore = RestoreProof(job);
    bool const allowed = action == "cancel"  ? CanCancel(job.State) || unused
                         : action == "retry" ? RetryProof(job)
                                             : restore;
    if (!allowed)
    {
        Reply(handler, options.Json, false, "invalid",
              "Transition denied: target, state or proof of unused preparation is unsuitable.", job.Id);
        return true;
    }
    Job next = job;
    next.State = action == "cancel" ? "cancelled" : action == "restore" ? "reserved" : "queued";
    next.Error.clear();
    next.Wait = action == "restore" ? "new_character" : action == "retry" ? "worker" : "";
    std::string const event = action == "cancel" ? "cancelled" : action == "restore" ?
        "restored_from_legacy_expiry" : "retry_requested";
    if (Persist(job,std::move(next),event,actor,reason,operation,payload,unused || restore))
    {
        ReplyJob(handler,job,options.Json,operation);
    }
    else
        Reply(handler,options.Json,false,"conflict",
            "Mutation was not acknowledged; inspect status/history before retrying. Anoth"
            "er job may own the target.",job.Id);
    return true;
}
}

bool Status(ChatHandler* handler, char const* args)
{
    ManagementOptions options;
    Job job;
    if (Options(handler,args,options) && Lookup(handler,options,job))
        ReplyJob(handler,job,options.Json);

    return true;
}

bool Cancel(ChatHandler* handler, char const* args) { return Mutate(handler,args,"cancel"); }
bool Retry(ChatHandler* handler, char const* args) { return Mutate(handler,args,"retry"); }
bool Restore(ChatHandler* handler, char const* args) { return Mutate(handler,args,"restore"); }

bool List(ChatHandler* handler, char const* args)
{
    ManagementOptions options;
    if (!Options(handler,args,options))
        return true;

    if (!options.Key.empty() || !Option(options,"--job-id").empty() || !Option(options,"--request-id").empty())
    {
        Reply(handler,options.Json,false,"invalid",
            "List needs no identifier. Use optional --account, --state, --kind, --class o"
            "r --character filters.");
        return true;
    }
    auto const state = Option(options,"--state");
    auto const kind = Option(options,"--kind");
    auto const account = Option(options,"--account");
    auto const character = Option(options,"--character");
    auto const classFilter = Option(options,"--class");
    if ((!state.empty() && state != "all" && state != "open" && state != "reserved" && state != "queued" &&
        state != "applying" && state != "relocating" && state != "completed" && state != "failed" && state !=
            "cancelled" && state != "expired") ||
        (!kind.empty() && kind != "all" && kind != "reservation" && kind != "apply" && kind != "unknown"))
    {
        Reply(handler,options.Json,false,"invalid","Unknown state or origin filter.");
        return true;
    }
    uint32 accountId = 0;
    if (!account.empty())
    {
        accountId = JobNumber(account);
        if (!accountId)
        {
            auto name = account;
            accountId = AccountMgr::GetId(name);
        }
        if (!accountId)
        {
            Reply(handler,options.Json,false,"invalid",
                "Account filter does not identify an account; numeric IDs also support delete"
                "d accounts.");
            return true;
        }
    }
    uint8 classId = 0;
    if (!classFilter.empty())
    {
        for (auto const& spec : Specs())
            if (classFilter == spec.ClassName || JobNumber(classFilter) == spec.Class)
                classId = spec.Class;

        if (!classId)
        {
            Reply(handler,options.Json,false,"invalid","Unknown class filter.");
            return true;
        }
    }
    uint32 characterId = JobNumber(character);
    if (!character.empty() && !characterId)
        characterId = sCharacterCache->GetCharacterGuidByName(character).GetCounter();

    if (!character.empty() && !characterId)
    {
        Reply(handler,options.Json,false,"invalid",
            "Character filter is unknown; use its numeric GUID for a deleted target.");
        return true;
    }
    std::vector<Job> page;
    std::map<std::string,uint32> counts;
    uint32 total = 0, cursor = UINT32_MAX;
    bool more = false;
    for (;;)
    {
        auto* query = Jobs.GetPreparedStatement(SelectPage);
        query->SetData(0,cursor);
        auto rows = Jobs.Query(query);
        if (!rows)
            break;

        do
        {
            auto job = ReadJob(rows->Fetch());
            cursor = job.Id;
            if (!AuthorizedJob(handler,job) || (accountId && job.Account != accountId) ||
                (classId && job.Class != classId) || (!character.empty() && job.Guid != characterId) ||
                (!kind.empty() && kind != "all" && job.Origin != kind) ||
                (state == "open" ? !JobOpen(job.State) : !state.empty() && state != "all" && state != job.State))
                continue;

            ++total;
            ++counts[job.State];
            if (job.Id < options.Before)
            {
                if (page.size() < options.Limit)
                    page.push_back(std::move(job));
                else
                    more = true;
            }
        } while (rows->NextRow());
        if (rows->GetRowCount() < 100)
            break;
    }
    if (!ManagementReady(handler,options.Json))
        return true;

    std::string summary = "{";
    for (auto const& [name,count] : counts)
        summary += (summary.size() > 1 ? "," : "") + std::string("\"") + JsonEscape(name) + "\":" +
            std::to_string(count);

    summary += '}';
    if (options.Json)
    {
        std::string result =
            Acore::StringFormat("{{\"ok\":true,\"total\":{},\"states\":{},\"limit\":{},\"hasMore\":{},\"nextB"
            "efore\":{},\"jobs\":[",
            total,summary,options.Limit,more ? "true" : "false",more && !page.empty() ?
                std::to_string(page.back().Id) : "null");
        bool first = true;
        for (auto const& job : page)
        {
            auto const* spec = job.Preparation.Specialization;
            if (!first)
                result += ',';

            first = false;
            result += Acore::StringFormat("{{\"jobId\":{},\"requestId\":\"{}\",\"status\":\"{}\",\"characterGuid\":{},"
                "\"level\":{},\"gear\":\"{}\",\"spec\":\"{}\",\"role\":\"{}\",\"raid\":\"{}\""
                ",\"error\":\"{}\",{}}}",
                job.Id,JsonEscape(job.Preparation.RequestId),job.State,job.Guid,job.Preparation.Level,
                GearName(job.Preparation.Equipment),JsonEscape(job.Spec),spec ? RoleName(spec->CombatRole) : "",
                JsonEscape(job.Preparation.Raid),JsonEscape(job.Error),JobMetadata(job));
        }
        handler->SendSysMessage(result + "]}");
    }
    else
    {
        handler->SendSysMessage(Acore::StringFormat("FastForward: {} matching jobs; states={} shown={} hasMore={} nextBefore={}",
            total,summary,page.size(),more,more && !page.empty() ? page.back().Id : 0));
        if (page.empty())
            handler->SendSysMessage("No matching jobs on this page.");

        for (auto const& job : page)
            ReplySummary(handler,job);
    }
    return true;
}

bool History(ChatHandler* handler, char const* args)
{
    ManagementOptions options;
    Job job;
    if (!Options(handler,args,options) || !Lookup(handler,options,job))
        return true;

    auto* query = Jobs.GetPreparedStatement(SelectHistory);
    query->SetData(0,job.Id);
    query->SetData(1,options.Before);
    query->SetData(2,options.Limit + 1);
    auto rows = Jobs.Query(query);
    if (!rows)
    {
        Reply(handler,options.Json,false,"DB_FAILURE",
            "Audit history is missing or unavailable; inspect the schema.",job.Id);
        return true;
    }
    bool const more = rows->GetRowCount() > options.Limit;
    uint32 count = 0, cursor = 0;
    std::string events;
    do
    {
        if (count++ >= options.Limit)
            break;

        auto* fields = rows->Fetch();
        cursor = fields[0].Get<uint32>();
        auto const time = Timestamp(fields[6].Get<uint64>());
        if (options.Json)
        {
            if (!events.empty())
                events += ',';

            events += Acore::StringFormat("{{\"eventId\":{},\"revision\":{},\"attempt\":{},\"event\":\"{}\",\"from\":\""
                "{}\",\"to\":\"{}\",\"at\":{},\"actor\":\"{}\",\"actorAccountId\":{},\"source"
                "\":\"{}\",\"reason\":\"{}\",\"operationId\":{}}}",
                cursor,fields[1].Get<uint32>(),fields[2].Get<uint32>(),JsonEscape(fields[3].Get<std::string>()),
                fields[4].Get<std::string>(),fields[5].Get<std::string>(),time,fields[7].Get<std::string>(),
                fields[8].IsNull() ? "null" : std::to_string(fields[8].Get<uint32>()),fields[9].Get<std::string>(),
                JsonEscape(fields[10].Get<std::string>()),fields[11].IsNull() ? "null" : '"' +
                    JsonEscape(fields[11].Get<std::string>()) + '"');
        }
        else
            handler->SendSysMessage(Acore::StringFormat("FF #{} event={} rev={} {} {} -> {} at={} actor={} source={} reason={} operat"
                "ion-id={}",
                job.Id,cursor,fields[1].Get<uint32>(),fields[3].Get<std::string>(),fields[4].Get<std::string>(),
                fields[5].Get<std::string>(),time,fields[7].Get<std::string>(),fields[9].Get<std::string>(),
                fields[10].Get<std::string>(),fields[11].IsNull() ? "" : fields[11].Get<std::string>()));
    } while (rows->NextRow());
    if (options.Json)
        handler->SendSysMessage(Acore::StringFormat("{{\"ok\":true,\"jobId\":{},\"historyComplete\":{},\"historyAvailableFrom\":{"
            "},\"hasMore\":{},\"nextBefore\":{},\"events\":[{}]}}",
            job.Id,job.HistoryComplete ? "true" : "false",Timestamp(job.HistoryFrom),more ? "true" : "false",
            more ? std::to_string(cursor) : "null",events));
    else
        handler->SendSysMessage(Acore::StringFormat("History complete={} availableFrom={} hasMore={} nextBefore={}",
            job.HistoryComplete,Timestamp(job.HistoryFrom),more,more ? cursor : 0));

    return true;
}

bool ListSpecs(ChatHandler* handler, char const* args)
{
    std::string filter = args ? args : "";
    if (auto const* character = sCharacterCache->GetCharacterCacheByName(filter))
        for (auto const& spec : Specs())
            if (spec.Class == character->Class)
                filter = spec.ClassName;
    for (auto const& spec : Specs())
        if (filter.empty() || filter == spec.ClassName)
            handler->SendSysMessage(Acore::StringFormat("{}: --role {} --spec {} (configured Playerbots PvE template {})",spec.ClassName,RoleName(spec.CombatRole),spec.Name,spec.Template));
    return true;
}

bool ListProfiles(ChatHandler* handler, char const* args)
{
    std::string const mode = args ? args : "";
    if (mode == "audit" || mode == "audit enhanced")
    {
        if (!Ready(handler,false))
            return true;
        uint32 passed = 0, total = 0, statWarnings = 0;
        for (auto const& spec : Specs())
            for (uint8 level : {60,70,80})
                for (auto gear : {Gear::Normal,Gear::Heroic,Gear::PreRaid})
                {
                    if (level == 60 && gear == Gear::Heroic)
                        continue;
                    Request request;
                    request.Level = level;
                    request.Equipment = gear;
                    request.Specialization = &spec;
                    if (gear == Gear::PreRaid)
                        request.Raid = level == 80 ? "icc" : level == 70 ? "karazhan" : "molten-core";
                    uint8 const race = spec.Class == 11 ? RACE_NIGHTELF : spec.Class == 7 ? RACE_DRAENEI : spec.Class == 3 ? RACE_DWARF : RACE_HUMAN;
                    Plan plan;
                    std::string error;
                    ++total;
                    if (BuildPlan(request,race,plan,error,mode == "audit enhanced"))
                    {
                        ++passed;
                        statWarnings += !StatReady(plan);
                    }
                    else
                        handler->SendSysMessage(Acore::StringFormat("PROFILE FAIL {} {} level={} gear={}: {}",spec.ClassName,spec.Name,level,GearName(gear),error));
                }
        handler->SendSysMessage(Acore::StringFormat("FastForward profile audit: {}/{} source/DBC loadout and talent plans complete; {} have explicit stat-cap shortfalls. No characters changed.",passed,total,statWarnings));
        return true;
    }
    handler->SendSysMessage("FastForward levels: 60 / 70 / 80. normal: normal dungeon loot; heroic: heroic dungeon loot (70/80 only); pre-raid: non-raid dungeon/quest/crafting/PvE emblem-vendor sources. Targets: 60 molten-core, 70 karazhan, 80 icc. Preview validates the complete equipment and active talent plan before a job can be queued.");
    return true;
}

void RegisterScripts()
{
    new PreparationWorld();
    new PreparationPlayer();
}
}
