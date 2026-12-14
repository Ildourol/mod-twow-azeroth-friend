#ifndef MOD_AZEROTH_FRIEND_PLAYERBOT_H
#define MOD_AZEROTH_FRIEND_PLAYERBOT_H

#include "AzerothFriendCompat.h"

#if HAVE_TORTOISEBOTS
    #include "ai/playerbot/BotState.h"
    #include "ai/playerbot/PlayerbotAI.h"
    #include "ai/playerbot/RandomBotFacade.h"
    #include "ai/playerbot/strategy/Action.h"
    #include "ai/playerbot/strategy/AiObjectContext.h"
    #include "ai/playerbot/strategy/Event.h"
    #include "runtime/BotActivityLease.h"
    #include "runtime/BotManager.h"
    #include "runtime/HireLifecycle.h"
    #include "runtime/PlayerbotAIStorage.h"
    #define AF_HAS_PLAYERBOTS 1
#else
    class PlayerbotAI;
    #define AF_HAS_PLAYERBOTS 0
#endif

#endif // MOD_AZEROTH_FRIEND_PLAYERBOT_H
