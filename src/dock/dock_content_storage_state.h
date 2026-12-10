#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace snowdesktop::dock_content_storage
{
enum class MovePhase { Copying, Copied, Committed };

struct Move
{
    std::string source;
    std::string target;
    std::string stagingDirectory;
    std::string home;
    std::string sourceStamp;
    std::string targetStamp;
    bool storing = false;
    MovePhase phase = MovePhase::Copying;
};

// UTF-8 paths are persisted alongside the layout that references them.
struct State
{
    std::map<std::string, std::string> homes;
    std::optional<Move> move;
    std::vector<Move> deferredMoves;
    std::optional<bool> reconciledEnabled = false;
    int completed = 0;
    int total = 0;
    // The host uses these deadlines only while it is running.
    std::uint64_t retryAfter = 0;
    std::uint64_t nextDirectoryCheck = 0;
    std::unordered_set<std::string> inaccessiblePaths;
};
}
