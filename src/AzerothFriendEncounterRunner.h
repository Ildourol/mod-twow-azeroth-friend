#ifndef MOD_AZEROTH_FRIEND_ENCOUNTER_RUNNER_H
#define MOD_AZEROTH_FRIEND_ENCOUNTER_RUNNER_H

#include "Common.h"
#include <cstdint>
#include <string>
#include <vector>

class Player;

namespace AzerothFriendEncounterRunner
{
    constexpr uint32 kMaxRulesPerList = 32;
    constexpr float kDefaultMoveOutYards = 10.0f;
    constexpr float kMaxMoveOutYards = 60.0f;
    constexpr float kKillFirstRangeYards = 40.0f;
    constexpr float kEncounterScanRangeYards = 60.0f;

    constexpr uint32 kDefaultRunDurationSeconds = 300;
    constexpr uint32 kMinRunDurationSeconds = 15;
    constexpr uint32 kMaxRunDurationSeconds = 1800;
    constexpr uint32 kDefaultMaxSteps = 10;
    constexpr uint32 kMinMaxSteps = 1;
    constexpr uint32 kMaxMaxSteps = 50;
    constexpr uint32 kDefaultStepTimeoutSeconds = 90;
    constexpr uint32 kMinStepTimeoutSeconds = 15;
    constexpr uint32 kMaxStepTimeoutSeconds = 300;

    enum class RunnerPhase : uint8
    {
        Idle = 0,
        Preflight = 1,
        Staging = 2,
        Progressing = 3,
        InEncounter = 4,
        RestGate = 5,
        Completed = 6,
        Aborted = 7
    };

    struct SpellRef
    {
        uint32 id = 0;
        std::string name;

        bool IsEmpty() const { return id == 0 && name.empty(); }
        std::string Describe() const;
    };

    struct MoveOutRule
    {
        SpellRef castSpell;
        SpellRef groundSpell;
        float yards = kDefaultMoveOutYards;
    };

    struct EncounterRuleSet
    {
        std::string name;
        std::vector<uint32> triggerEntries;
        std::vector<uint32> killFirst;
        std::vector<uint32> neverTarget;
        std::vector<SpellRef> interrupt;
        std::vector<SpellRef> dispel;
        std::vector<SpellRef> noDispel;
        std::vector<MoveOutRule> moveOut;

        bool IsEmpty() const;
        bool Validate(std::string& outError) const;
        std::string Summary() const;
    };

    struct RunnerStartRequest
    {
        std::string planName;
        uint32 legIndex = 0;
        bool hasLegIndex = false;
        uint32 stepIndex = 0;
        bool hasStepIndex = false;
        uint32 maxSteps = kDefaultMaxSteps;
        bool hasMaxSteps = false;
        uint32 durationSeconds = kDefaultRunDurationSeconds;
        bool hasDuration = false;
        uint32 stepTimeoutSeconds = kDefaultStepTimeoutSeconds;
        bool hasStepTimeout = false;
        bool autoStrategies = true;
        EncounterRuleSet encounter;
    };

    // Parse encounter rules from JSON or key=value text; returns false with outError on invalid syntax/bounds.
    bool ParseEncounterRules(std::string const& paramsJson, EncounterRuleSet& outRules, std::string& outError);

    // Owner-authorized bounded dungeon/raid runner lifecycle (world thread).
    bool StartRun(Player* issuer, Player* bot, RunnerStartRequest const& req, std::string& outMessage);
    bool StopRun(Player* issuer, Player* bot, std::string const& reason, std::string& outMessage);
    bool GetStatus(Player* issuer, Player* bot, std::string& outMessage);

    // Dynamic encounter rules management (can be used standalone or alongside a run).
    bool SetEncounterRules(Player* issuer, Player* bot, EncounterRuleSet const& rules, std::string& outMessage);
    bool ClearEncounterRules(Player* issuer, Player* bot, std::string& outMessage);

    // Strategy, boss-tactics, and dungeon-plan reachability audit & listing.
    bool AuditReachability(Player* issuer, Player* bot, std::string& outMessage);
    bool ListPlans(Player* issuer, Player* bot, bool allMaps, std::string& outMessage);
    bool ApplyDungeonStrategy(Player* issuer, Player* bot, std::string const& strategySpec, std::string& outMessage);
    bool ExecuteRaidTactic(Player* issuer, Player* bot, std::string const& tactic,
                           std::string const& paramsJson, std::string& outMessage);

    // Cleanly abort an active runner when superseded by stop/stay/follow/mode/plan orders.
    bool CancelRunnerForOrder(Player* bot, std::string const& reason, bool restoreStrategies);

    // Active-state query and world-thread tick/cleanup hooks.
    bool HasActiveRunner(uint32 botGuid);
    bool HasActiveEncounterRules(uint32 botGuid);
    char const* PhaseName(RunnerPhase phase);
    std::string RaidStrategyForMap(uint32 mapId, bool customRaidsEnabled);

    void Update(uint32 diffMs);
    void ClearBot(uint32 botGuid);
    void ClearAll();
}

#endif // MOD_AZEROTH_FRIEND_ENCOUNTER_RUNNER_H
