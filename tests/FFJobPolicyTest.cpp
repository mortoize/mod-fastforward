#include "FFJobPolicy.h"
#include <gtest/gtest.h>

using namespace FFPreparation;

TEST(FFJobPolicy, ReservationHasNoClockBoundaryAndOnlyExactFirstLoginCanClaim)
{
    EXPECT_TRUE(FirstLoginMatches(7,5,0,7,5));
    EXPECT_FALSE(FirstLoginMatches(8,5,0,7,5));
    EXPECT_FALSE(FirstLoginMatches(7,2,0,7,5));
    EXPECT_FALSE(FirstLoginMatches(7,5,1,7,5));
    EXPECT_TRUE(JobTransition("reserved","queued"));
    EXPECT_FALSE(JobTransition("reserved","expired"));
}

TEST(FFJobPolicy, UsedRelocationAndCompletedJobsCannotGrantOrCancelAgain)
{
    for (auto const* state : {"relocating","completed"})
    {
        EXPECT_TRUE(JobUsed(state,0));
        EXPECT_FALSE(JobTransition(state,"queued",true));
        EXPECT_FALSE(JobTransition(state,"cancelled",true));
        EXPECT_FALSE(JobUnusedProof(state,0,true,false));
    }
    EXPECT_TRUE(JobTransition("relocating","completed"));
    EXPECT_TRUE(JobUsed("failed",123));
}

TEST(FFJobPolicy, RetryAndLegacyRestoreRequirePositiveUnusedEvidence)
{
    EXPECT_TRUE(JobUnusedProof("failed",0,true,false));
    EXPECT_FALSE(JobUnusedProof("failed",1,true,false));
    EXPECT_FALSE(JobUnusedProof("failed",0,false,false));
    EXPECT_FALSE(JobUnusedProof("failed",0,true,true));
    EXPECT_FALSE(JobTransition("failed","queued"));
    EXPECT_TRUE(JobTransition("failed","queued",true));
    EXPECT_FALSE(JobTransition("expired","reserved"));
    EXPECT_TRUE(JobTransition("expired","reserved",true));
    EXPECT_FALSE(JobTransition("cancelled","reserved",true));
}

TEST(FFJobPolicy, ClaimCancelAndRestartTransitionsRespectMutationBoundary)
{
    EXPECT_TRUE(JobTransition("reserved","cancelled"));
    EXPECT_TRUE(JobTransition("queued","cancelled"));
    EXPECT_TRUE(JobTransition("queued","applying"));
    EXPECT_FALSE(JobTransition("applying","cancelled",true));
    EXPECT_FALSE(JobTransition("applying","queued"));
    EXPECT_TRUE(JobTransition("applying","queued",true));
    EXPECT_TRUE(JobTransition("applying","failed"));
    EXPECT_FALSE(JobTransition("completed","failed",true));
    EXPECT_FALSE(JobTransition("cancelled","queued",true));
}

TEST(FFJobPolicy, ManagementParserPreservesQuotedReasonAndExplicitNumericRequestId)
{
    ManagementOptions options;
    std::string error;
    ASSERT_TRUE(ParseManagement("--request-id 12 --reason \"teves profil\" --format json",options,error)) << error;
    EXPECT_EQ(options.Values.at("--request-id"),"12");
    EXPECT_EQ(options.Values.at("--reason"),"teves profil");
    EXPECT_TRUE(options.Json);
    EXPECT_EQ(options.Limit,20u);
    EXPECT_EQ(options.Before,UINT32_MAX);
    EXPECT_TRUE(options.Key.empty());
}

TEST(FFJobPolicy, ManagementParserRejectsAmbiguousSelectorsAndMalformedInput)
{
    for (auto const* args : {"12 --request-id other","--job-id 1 --request-id 2","--job-id 0",
        "--job-id 1x","--job-id 4294967296","--reason \"unclosed","--limit 20 --limit 30",
        "--format xml","--unknown 1","--operation-id bad:key","--state"})
    {
        ManagementOptions options;
        std::string error;
        EXPECT_FALSE(ParseManagement(args,options,error)) << args;
        EXPECT_FALSE(error.empty()) << args;
    }
}

TEST(FFJobPolicy, ManagementPaginationAcceptsBoundariesAndRejectsOutsideRange)
{
    for (auto const* args : {"","--limit 1 --before 1","--limit 100 --before 4294967295"})
    {
        ManagementOptions options;
        std::string error;
        EXPECT_TRUE(ParseManagement(args,options,error)) << error;
    }
    for (auto const* args : {"--limit 0","--limit 101","--before 0","--before 4294967296"})
    {
        ManagementOptions options;
        std::string error;
        EXPECT_FALSE(ParseManagement(args,options,error)) << args;
    }
}

TEST(FFJobPolicy, GeneralListIncludesEveryOriginAndTerminalHistoryByDefault)
{
    ManagementOptions options;
    std::string error;
    ASSERT_TRUE(ParseManagement("",options,error));
    EXPECT_TRUE(options.Values.empty());
    for (auto const* state : {"reserved","queued","applying","relocating","failed"})
        EXPECT_TRUE(JobOpen(state)) << state;
    for (auto const* state : {"completed","cancelled","expired"})
        EXPECT_FALSE(JobOpen(state)) << state;
}

TEST(FFJobPolicy, ManagementAccessProtectsUnboundForeignAndDeletedAccounts)
{
    EXPECT_TRUE(JobAccess(true,false,false,false,false,false));
    EXPECT_FALSE(JobAccess(false,false,false,true,true,true));
    EXPECT_TRUE(JobAccess(false,true,false,false,true,false));
    EXPECT_TRUE(JobAccess(false,false,true,true,true,false));
    EXPECT_TRUE(JobAccess(false,false,true,false,true,true));
    EXPECT_FALSE(JobAccess(false,false,true,false,true,false));
    EXPECT_FALSE(JobAccess(false,false,true,false,false,true));
    EXPECT_TRUE(JobAccess(false,true,true,false,false,false));
}

TEST(FFJobPolicy, DeletedOrReusedGuidCannotTransferOriginalBinding)
{
    EXPECT_TRUE(BindingIdentity(7,5,1000,7,5,1000));
    EXPECT_FALSE(BindingIdentity(7,5,1000,7,5,1001));
    EXPECT_FALSE(BindingIdentity(7,5,1000,8,5,1000));
    EXPECT_FALSE(BindingIdentity(7,5,1000,7,2,1000));
    EXPECT_FALSE(BindingIdentity(7,5,0,7,5,0));
}

TEST(FFJobPolicy, BlockedRelocationCannotStarveLaterJobsInTheSamePage)
{
    std::map<uint32_t,std::string> jobs{{10,"relocating"},{20,"queued"},{30,"queued"}};
    uint32_t cursor = 0;
    std::vector<std::string> visited;
    auto process = [&visited](std::string const& state)
    {
        visited.push_back(state);
        return true; // A relocation attempt uses the one-job budget even while still pending.
    };
    ProcessWorkerWindow(jobs,cursor,1,process);
    EXPECT_EQ(cursor,10u);
    ASSERT_EQ(visited.size(),1u);
    EXPECT_EQ(visited[0],"relocating");
    // The repository's exclusive id>cursor page resumes at the first unvisited job.
    std::map<uint32_t,std::string> next(jobs.upper_bound(cursor),jobs.end());
    ProcessWorkerWindow(next,cursor,1,process);
    EXPECT_EQ(cursor,20u);
    ASSERT_EQ(visited.size(),2u);
    EXPECT_EQ(visited[1],"queued");
}

TEST(FFJobPolicy, OfflineOrBusyCandidatesDoNotSpendExecutionBudget)
{
    std::map<uint32_t,bool> jobs{{10,false},{20,false},{30,true},{40,true}};
    uint32_t cursor = 0;
    std::vector<uint32_t> attempted;
    uint32_t sequence = 0;
    ProcessWorkerWindow(jobs,cursor,1,[&attempted,&sequence](bool ready)
    {
        attempted.push_back(++sequence);
        return ready;
    });
    EXPECT_EQ(cursor,30u);
    EXPECT_EQ(attempted,(std::vector<uint32_t>{1,2,3}));
}
