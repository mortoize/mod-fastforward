#ifndef FF_JOB_POLICY_H
#define FF_JOB_POLICY_H

#include <charconv>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace FFPreparation
{
inline bool JobOpen(std::string_view state)
{
    return state == "reserved" || state == "queued" || state == "applying" ||
        state == "relocating" || state == "failed";
}

inline bool JobUsed(std::string_view state, uint64_t usedAt)
{
    return usedAt || state == "completed" || state == "relocating";
}

inline bool JobUnusedProof(std::string_view state, uint64_t usedAt, bool completeHistory, bool hasItems)
{
    return state == "failed" && !JobUsed(state,usedAt) && completeHistory && !hasItems;
}

inline bool JobTransition(std::string_view from, std::string_view to, bool unusedProof = false)
{
    if (from == to)
        return from == "queued" || from == "relocating";

    if (from == "reserved")
        return to == "queued" || to == "cancelled";

    if (from == "queued")
        return to == "applying" || to == "cancelled" || to == "failed";

    if (from == "applying")
        return to == "relocating" || to == "completed" || to == "failed" || (to == "queued" && unusedProof);

    if (from == "relocating")
        return to == "completed";

    if (from == "failed" && unusedProof)
        return to == "queued" || to == "cancelled";

    return from == "expired" && to == "reserved" && unusedProof;
}

inline bool FirstLoginMatches(uint32_t account, uint8_t playerClass, uint32_t played,
    uint32_t reservedAccount, uint8_t reservedClass)
{
    // Deliberately no wall-clock input: reservations never expire.
    return played == 0 && account == reservedAccount && playerClass == reservedClass;
}

inline bool JobAccess(bool console, bool administrator, bool bound, bool owner,
    bool accountExists, bool higherSecurity)
{
    if (console)
        return true;

    if (!bound)
        return administrator;

    return owner || (accountExists ? higherSecurity : administrator);
}

inline bool BindingIdentity(uint32_t account, uint8_t playerClass, uint64_t birth,
    uint32_t currentAccount, uint8_t currentClass, uint64_t currentBirth)
{
    return birth && account == currentAccount && playerClass == currentClass && birth == currentBirth;
}

// Advance only over candidates actually visited. A rate-limited or blocked
// relocation must not skip the rest of the fetched page on every wraparound.
template<class Jobs, class Process>
void ProcessWorkerWindow(Jobs& jobs, uint32_t& cursor, uint32_t budget, Process process)
{
    uint32_t processed = 0;
    for (auto& [id,job] : jobs)
    {
        cursor = id;
        if (process(job) && ++processed >= budget)
            break;
    }
}

inline uint32_t JobNumber(std::string const& text)
{
    uint32_t result = 0;
    auto const parsed = std::from_chars(text.data(),text.data() + text.size(),result);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? result : 0;
}

struct ManagementOptions
{
    std::map<std::string,std::string> Values;
    std::string Key;
    bool Json = false;
    uint32_t Limit = 20;
    uint32_t Before = UINT32_MAX;
};

inline bool ParseManagement(std::string_view text, ManagementOptions& options, std::string& error)
{
    options = {};
    std::vector<std::string> tokens;
    std::string token;
    char quote = 0;
    bool started = false;
    for (size_t i = 0; i < text.size(); ++i)
    {
        char const ch = text[i];
        if (ch == '\\' && quote && i + 1 < text.size() && (text[i + 1] == quote || text[i + 1] == '\\'))
            token += text[++i];
        else if (quote)
        {
            if (ch == quote)
                quote = 0;
            else
                token += ch;
        }
        else if (ch == '"' || ch == '\'')
        {
            quote = ch;
            started = true;
        }
        else if (ch == ' ' || ch == '\t')
        {
            if (started)
            {
                tokens.push_back(token);
                token.clear();
                started = false;
            }
        }
        else
        {
            token += ch;
            started = true;
        }
    }
    if (quote)
    {
        error = "Unclosed quoted argument.";
        return false;
    }
    if (started)
        tokens.push_back(token);

    for (size_t i = 0; i < tokens.size(); ++i)
    {
        auto const& name = tokens[i];
        if (!name.starts_with("--"))
        {
            if (i || !options.Key.empty())
            {
                error = "Unexpected positional argument.";
                return false;
            }
            options.Key = name;
            continue;
        }
        if (i + 1 == tokens.size() || tokens[i + 1].starts_with("--") ||
            !options.Values.emplace(name,tokens[i + 1]).second)
        {
            error = "Missing or duplicate option value.";
            return false;
        }
        ++i;
    }
    auto get = [&options](char const* key)
    {
        auto const found = options.Values.find(key);
        return found == options.Values.end() ? std::string{} : found->second;
    };
    for (auto const& [name,value] : options.Values)
        if (name != "--job-id" && name != "--request-id" && name != "--format" && name != "--state" &&
            name != "--account" && name != "--character" && name != "--class" && name != "--kind" &&
            name != "--limit" && name != "--before" && name != "--reason" && name != "--operation-id")
        {
            error = "Unknown management option: " + name;
            return false;
        }
    if ((!get("--job-id").empty() && !JobNumber(get("--job-id"))) ||
        ((!get("--job-id").empty() + !get("--request-id").empty() + !options.Key.empty()) > 1))
    {
        error = "Use exactly one unambiguous job-id/request-id reference.";
        return false;
    }
    auto const format = get("--format");
    if (!format.empty() && format != "json" && format != "text")
    {
        error = "Format must be json or text.";
        return false;
    }
    options.Json = format == "json";
    if (!get("--limit").empty())
        options.Limit = JobNumber(get("--limit"));

    if (!get("--before").empty())
        options.Before = JobNumber(get("--before"));

    if (!options.Limit || options.Limit > 100 || !options.Before || get("--reason").size() > 512 ||
        get("--operation-id").size() > 64)
    {
        error = "Limit must be 1..100, cursor positive, reason at most 512 bytes, operation-id at most 64 bytes.";
        return false;
    }
    for (unsigned char ch : get("--operation-id"))
        if (!(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') && !(ch >= '0' && ch <= '9') &&
            ch != '-' && ch != '_' && ch != '.')
        {
            error = "Operation-id must use ASCII letters, digits, dot, underscore or dash.";
            return false;
        }
    return true;
}
}
#endif
