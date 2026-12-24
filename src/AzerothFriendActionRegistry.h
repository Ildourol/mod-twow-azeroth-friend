#ifndef MOD_AZEROTH_FRIEND_ACTION_REGISTRY_H
#define MOD_AZEROTH_FRIEND_ACTION_REGISTRY_H

#include "Common.h"
#include <string>
#include <vector>

namespace AzerothFriendActionRegistry
{
    enum class ActionAuthority : uint8
    {
        Autonomous = 0,
        OwnerCommand = 1,
        GmManual = 2
    };

    enum class AFQueuedMode : uint8
    {
        None = 0,
        Immediate = 1,
        Deferred = 2
    };

    struct QueuedActionSpec
    {
        std::string name;
        AFQueuedMode mode = AFQueuedMode::None;
        bool allowAutonomous = false;
        bool allowOwnerCommand = false;
        std::string paramsContract;
        std::string outcomeContract;
    };

    struct ActionInfo
    {
        std::string name;
        std::string category;
        std::string params;
        std::string description;
        std::string playerbotAction;
        bool passthrough;
        uint8 apiVersion = 1;
        std::string paramsJsonSchema;
        std::string resultJsonSchema;
        std::string bindingKind;
        std::string authority;
        std::string preconditions;
        std::string completionPolicy;
        bool queueSupported = false;
        std::string queueExecutionMode = "none";
    };

    std::vector<ActionInfo> const& Curated();
    ActionInfo const* Find(std::string const& name);
    bool IsCurated(std::string const& name);
    ActionAuthority RequiredAuthority(std::string const& name);
    char const* AuthorityName(ActionAuthority authority);
    bool IsAuthorized(std::string const& name, std::string const& grantedAuthority,
                      uint32 originSourceGuid, uint32 masterGuid);

    std::vector<QueuedActionSpec> const& QueuedCatalog();
    QueuedActionSpec const* FindQueued(std::string const& name);
    bool IsQueuedSupported(std::string const& name, std::string const& authority);
    std::string QueuedSqlInList(std::string const& authority);
    std::string QueuedCatalogJson();

    std::string CuratedJson();
    std::string CuratedPromptList();
}

#endif // MOD_AZEROTH_FRIEND_ACTION_REGISTRY_H
