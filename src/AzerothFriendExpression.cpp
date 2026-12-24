#include "AzerothFriendExpression.h"
#include "Server/Packets/Misc.h"
#include "AzerothFriendCompat.h"
#include "AzerothFriendConfig.h"
#include "AzerothFriendUtilities.h"
#include "Database/DBCStores.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Objects/Player.h"
#include "Opcodes.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_map>

namespace
{
    bool IsBotPlayer(Player* player)
    {
        if (!player)
            return false;
        if (player->GetSession() && player->GetSession()->IsHeadless())
            return true;
        return sScriptMgr.IsBotManaged(player);
    }

    std::string ToLower(std::string v)
    {
        for (char& c : v)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return v;
    }

    std::string NormalizeEmoteWord(std::string const& raw)
    {
        std::string s = ToLower(raw);
        std::string letters;
        letters.reserve(s.size());
        for (char c : s)
            if (std::isalpha(static_cast<unsigned char>(c)))
                letters.push_back(c);

        if (letters.size() > 4 && letters.compare(letters.size() - 3, 3, "ing") == 0)
            return letters.substr(0, letters.size() - 3);
        if (letters.size() > 3 && letters.back() == 's')
            return letters.substr(0, letters.size() - 1);

        return letters;
    }

    std::unordered_map<std::string, uint32_t> const& EmoteNameTable()
    {
        static std::unordered_map<std::string, uint32_t> const table = {
            { "wave", TEXTEMOTE_WAVE },           { "hello", TEXTEMOTE_HELLO },
            { "hi", TEXTEMOTE_HELLO },            { "greet", TEXTEMOTE_GREET },
            { "hail", TEXTEMOTE_HAIL },           { "welcome", TEXTEMOTE_WELCOME },
            { "bow", TEXTEMOTE_BOW },             { "curtsey", TEXTEMOTE_CURTSEY },
            { "salute", TEXTEMOTE_SALUTE },       { "thank", TEXTEMOTE_THANK },
            { "bye", TEXTEMOTE_BYE },             { "farewell", TEXTEMOTE_BYE },
            { "introduce", TEXTEMOTE_INTRODUCE }, { "congratulate", TEXTEMOTE_CONGRATULATE },
            { "grats", TEXTEMOTE_CONGRATULATE },  { "praise", TEXTEMOTE_PRAISE },
            { "commend", TEXTEMOTE_COMMEND },     { "highfive", TEXTEMOTE_CONGRATULATE },
            { "goodluck", TEXTEMOTE_GOODLUCK },   { "encourage", TEXTEMOTE_ENCOURAGE },
            { "toast", TEXTEMOTE_TOAST },
            { "nod", TEXTEMOTE_NOD },             { "agree", TEXTEMOTE_AGREE },
            { "yes", TEXTEMOTE_AGREE },           { "no", TEXTEMOTE_NO },
            { "disagree", TEXTEMOTE_DISAGREE },   { "shake", TEXTEMOTE_SHAKE },
            { "shrug", TEXTEMOTE_SHRUG },         { "veto", TEXTEMOTE_VETO },
            { "doubt", TEXTEMOTE_DOUBT },         { "ready", TEXTEMOTE_READY },
            { "laugh", TEXTEMOTE_LAUGH },         { "chuckle", TEXTEMOTE_CHUCKLE },
            { "giggle", TEXTEMOTE_GIGGLE },       { "cackle", TEXTEMOTE_CACKLE },
            { "guffaw", TEXTEMOTE_GUFFAW },       { "rofl", TEXTEMOTE_ROFL },
            { "snicker", TEXTEMOTE_SNICKER },     { "smirk", TEXTEMOTE_SMIRK },
            { "grin", TEXTEMOTE_GRIN },           { "smile", TEXTEMOTE_SMILE },
            { "joke", TEXTEMOTE_JOKE },           { "jk", TEXTEMOTE_JK },
            { "tease", TEXTEMOTE_TEASE },         { "wink", TEXTEMOTE_WINK },
            { "happy", TEXTEMOTE_HAPPY },         { "cheer", TEXTEMOTE_CHEER },
            { "applaud", TEXTEMOTE_APPLAUD },     { "clap", TEXTEMOTE_CLAP },
            { "golfclap", TEXTEMOTE_CLAP },   { "dance", TEXTEMOTE_DANCE },
            { "flex", TEXTEMOTE_FLEX },           { "victory", TEXTEMOTE_VICTORY },
            { "gloat", TEXTEMOTE_GLOAT },
            { "cry", TEXTEMOTE_CRY },             { "sigh", TEXTEMOTE_SIGH },
            { "mourn", TEXTEMOTE_MOURN },         { "groan", TEXTEMOTE_GROAN },
            { "whine", TEXTEMOTE_WHINE },         { "moan", TEXTEMOTE_MOAN },
            { "panic", TEXTEMOTE_PANIC },         { "cower", TEXTEMOTE_COWER },
            { "cringe", TEXTEMOTE_CRINGE },       { "plead", TEXTEMOTE_PLEAD },
            { "beg", TEXTEMOTE_BEG },             { "grovel", TEXTEMOTE_GROVEL },
            { "apologize", TEXTEMOTE_APOLOGIZE }, { "sorry", TEXTEMOTE_APOLOGIZE },
            { "comfort", TEXTEMOTE_COMFORT },     { "soothe", TEXTEMOTE_SOOTHE },
            { "pity", TEXTEMOTE_PITY },           { "scared", TEXTEMOTE_SCARED },
            { "surrender", TEXTEMOTE_SURRENDER }, { "helpme", TEXTEMOTE_PANIC },
            { "faint", TEXTEMOTE_SLEEP },         { "facepalm", TEXTEMOTE_SIGH },
            { "blame", TEXTEMOTE_BLAME },         { "fail", TEXTEMOTE_SIGH },
            { "embarrass", TEXTEMOTE_EMBARRASS }, { "blush", TEXTEMOTE_BLUSH },
            { "bashful", TEXTEMOTE_BASHFUL },     { "shy", TEXTEMOTE_SHY },
            { "angry", TEXTEMOTE_ANGRY },         { "glare", TEXTEMOTE_GLARE },
            { "growl", TEXTEMOTE_GROWL },         { "snarl", TEXTEMOTE_SNARL },
            { "roar", TEXTEMOTE_ROAR },           { "threaten", TEXTEMOTE_THREATEN },
            { "taunt", TEXTEMOTE_TAUNT },         { "mock", TEXTEMOTE_MOCK },
            { "insult", TEXTEMOTE_INSULT },       { "rude", TEXTEMOTE_RUDE },
            { "spit", TEXTEMOTE_SPIT },           { "snub", TEXTEMOTE_SNUB },
            { "challenge", TEXTEMOTE_ROAR }, { "brandish", TEXTEMOTE_BRANDISH },
            { "enemy", TEXTEMOTE_ENEMY },         { "charge", TEXTEMOTE_ROAR },
            { "slap", TEXTEMOTE_SLAP },           { "shoo", TEXTEMOTE_SHOO },
            { "stare", TEXTEMOTE_STARE },         { "frown", TEXTEMOTE_FROWN },
            { "glower", TEXTEMOTE_FROWN },
            { "ponder", TEXTEMOTE_PONDER },       { "think", TEXTEMOTE_PONDER },
            { "confused", TEXTEMOTE_CONFUSED },   { "puzzle", TEXTEMOTE_PUZZLE },
            { "boggle", TEXTEMOTE_BOGGLE },       { "curious", TEXTEMOTE_CURIOUS },
            { "peer", TEXTEMOTE_PEER },           { "listen", TEXTEMOTE_LISTEN },
            { "point", TEXTEMOTE_POINT },         { "beckon", TEXTEMOTE_BECKON },
            { "talk", TEXTEMOTE_TALK },           { "amaze", TEXTEMOTE_AMAZE },
            { "awe", TEXTEMOTE_AMAZE },             { "gasp", TEXTEMOTE_GASP },
            { "surprised", TEXTEMOTE_SURPRISED }, { "eyebrow", TEXTEMOTE_EYEBROW },
            { "lost", TEXTEMOTE_LOST },           { "serious", TEXTEMOTE_SERIOUS },
            { "badfeeling", TEXTEMOTE_SHRUG },
            { "tired", TEXTEMOTE_TIRED },         { "yawn", TEXTEMOTE_YAWN },
            { "sleep", TEXTEMOTE_SLEEP },         { "bored", TEXTEMOTE_BORED },
            { "hungry", TEXTEMOTE_HUNGRY },       { "thirsty", TEXTEMOTE_THIRSTY },
            { "cold", TEXTEMOTE_COLD },           { "drink", TEXTEMOTE_DRINK },
            { "eat", TEXTEMOTE_EAT },             { "oom", TEXTEMOTE_SIGH },
            { "healme", TEXTEMOTE_BEG },       { "work", TEXTEMOTE_WORK },
            { "pray", TEXTEMOTE_PRAY },           { "kneel", TEXTEMOTE_KNEEL },
            { "stand", TEXTEMOTE_STAND },         { "sit", TEXTEMOTE_SIT },
            { "calm", TEXTEMOTE_CALM },           { "brb", TEXTEMOTE_BRB },
            { "wait", TEXTEMOTE_STAND },           { "follow", TEXTEMOTE_BECKON },
            { "flee", TEXTEMOTE_PANIC },           { "incoming", TEXTEMOTE_POINT },
            { "cough", TEXTEMOTE_COUGH },         { "whistle", TEXTEMOTE_WHISTLE },
            { "shiver", TEXTEMOTE_SHIVER },       { "scratch", TEXTEMOTE_SCRATCH },
            { "crack", TEXTEMOTE_CRACK },         { "raise", TEXTEMOTE_RAISE },
            { "ding", TEXTEMOTE_CHEER },
            { "rolleyes", TEXTEMOTE_EYE },   { "eyeroll", TEXTEMOTE_EYE },
            { "scoff", TEXTEMOTE_FROWN },         { "snort", TEXTEMOTE_FROWN },
            { "grunt", TEXTEMOTE_FROWN },         { "scowl", TEXTEMOTE_FROWN },
            { "pout", TEXTEMOTE_FROWN },           { "crossarms", TEXTEMOTE_STARE },
            { "foldarms", TEXTEMOTE_STARE },  { "shakefist", TEXTEMOTE_THREATEN },
            { "warn", TEXTEMOTE_THREATEN },           { "scold", TEXTEMOTE_THREATEN }
        };
        return table;
    }

    uint8 StandStateForEmoteAnim(uint32 anim)
    {
        switch (anim)
        {
            case EMOTE_STATE_SIT:
            case EMOTE_STATE_SIT_CHAIR_MED:
                return UNIT_STAND_STATE_SIT;
            case EMOTE_STATE_SLEEP:
                return UNIT_STAND_STATE_SLEEP;
            case EMOTE_STATE_KNEEL:
                return UNIT_STAND_STATE_KNEEL;
            default:
                return UNIT_STAND_STATE_STAND;
        }
    }

    class BotClearEmoteStateEvent : public BasicEvent
    {
    public:
        BotClearEmoteStateEvent(ObjectGuid guid, uint8 stand, uint32 state)
            : m_guid(guid), m_stand(stand), m_state(state) { }

        bool Execute(uint64 /*e_time*/, uint32 /*p_time*/) override
        {
            Player* bot = sObjectAccessor.FindPlayer(m_guid);
            if (!bot || !bot->IsInWorld() || !bot->IsAlive())
                return true;

            if (m_stand != UNIT_STAND_STATE_STAND && bot->GetStandState() == m_stand)
                bot->SetStandState(UNIT_STAND_STATE_STAND);

            if (m_state != 0 && bot->GetUInt32Value(UNIT_NPC_EMOTESTATE) == m_state)
                bot->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);

            return true;
        }

    private:
        ObjectGuid m_guid;
        uint8      m_stand;
        uint32     m_state;
    };

    class BotExpressionEvent : public BasicEvent
    {
    public:
        BotExpressionEvent(ObjectGuid guid, ObjectGuid target, uint32 emote)
            : m_guid(guid), m_target(target), m_emote(emote) { }

        bool Execute(uint64 /*e_time*/, uint32 /*p_time*/) override
        {
            Player* bot = sObjectAccessor.FindPlayer(m_guid);
            if (!bot || !bot->IsInWorld() || !bot->IsAlive())
                return true;

            if (!m_target.IsEmpty())
            {
                if (Player* target = sObjectAccessor.FindPlayer(m_target))
                {
                    if (IsSafeForFacing(bot))
                    {
                        bot->SetFacingToObject(target);
                        bot->SetOrientation(bot->GetAngle(target));
                    }
                }
            }

            if (m_emote != 0)
                BotPlayTextEmote(bot, m_emote, m_target);

            return true;
        }

    private:
        ObjectGuid m_guid;
        ObjectGuid m_target;
        uint32     m_emote;
    };
}

uint32_t LookupTextEmoteId(std::string const& name)
{
    std::string const key = NormalizeEmoteWord(name);
    if (key.empty())
        return 0;

    auto const& table = EmoteNameTable();
    auto it = table.find(key);
    return it == table.end() ? 0u : it->second;
}

std::string LookupTextEmoteName(uint32_t id)
{
    if (!id)
        return "";

    for (auto const& [name, value] : EmoteNameTable())
        if (value == id)
            return name;

    return "";
}

uint32_t ExtractEmoteTag(std::string& response)
{
    uint32_t found = 0;
    static std::string const open = "[emote:";
    for (;;)
    {
        size_t start = response.find(open);
        if (start == std::string::npos)
            break;
        size_t close = response.find(']', start);
        if (close == std::string::npos)
        {
            response.erase(start);
            break;
        }

        size_t const nameStart = start + open.size();
        std::string word = response.substr(nameStart, close - nameStart);
        if (!found)
            found = LookupTextEmoteId(word);
        response.erase(start, close - start + 1);
    }

    for (;;)
    {
        size_t start = response.find('*');
        if (start == std::string::npos)
            break;
        size_t close = response.find('*', start + 1);
        if (close == std::string::npos)
        {
            response.erase(start, 1);
            break;
        }

        std::string word = response.substr(start + 1, close - start - 1);
        uint32_t em = LookupTextEmoteId(word);
        if (em)
        {
            if (!found)
                found = em;
            response.erase(start, close - start + 1);
        }
        else
            break;
    }

    for (size_t scanFrom = 0; ; )
    {
        size_t const slash = response.find('/', scanFrom);
        if (slash == std::string::npos)
            break;

        size_t end = slash + 1;
        while (end < response.size() &&
               std::isalpha(static_cast<unsigned char>(response[end])))
            ++end;

        std::string const word = response.substr(slash + 1, end - slash - 1);
        uint32_t const em = LookupTextEmoteId(word);
        if (!em)
        {
            scanFrom = slash + 1;
            continue;
        }

        if (!found)
            found = em;
        response.erase(slash, end - slash);
        scanFrom = slash;
    }

    while (!response.empty() && std::isspace(static_cast<unsigned char>(response.front())))
        response.erase(response.begin());
    while (!response.empty() && std::isspace(static_cast<unsigned char>(response.back())))
        response.pop_back();

    return found;
}

std::string Expression_BuildGesturePrompt()
{
    return " You may end your reply with a single gesture tag such as [emote:wave], [emote:nod], [emote:shrug] when one genuinely fits.";
}

bool IsSafeForFacing(Player* bot)
{
    if (!bot || !bot->IsInWorld() || !bot->IsAlive())
        return false;
    if (!bot->IsStopped() || bot->IsInCombat())
        return false;
    if (bot->IsTaxiFlying() || bot->GetTransport())
        return false;
    if (bot->IsBeingTeleported())
        return false;
    if (bot->IsNonMeleeSpellCasted(false))
        return false;

    MotionMaster* mm = bot->GetMotionMaster();
    return mm && mm->GetCurrentMovementGeneratorType() == IDLE_MOTION_TYPE;
}

void BotPlayTextEmote(Player* bot, uint32_t textEmoteId, ObjectGuid targetGuid)
{
    if (!bot || !textEmoteId || !bot->IsInWorld() || !bot->IsAlive())
        return;

    WorldSession* session = bot->GetSession();
    if (!session)
        return;

    WorldPackets::Misc::TextEmote data;
    data.textEmote = textEmoteId;
    data.guid = targetGuid;

    session->HandleTextEmoteOpcode(data);

    uint8 appliedStand = UNIT_STAND_STATE_STAND;
    if (EmotesTextEntry const* em = sEmotesTextStore.LookupEntry(textEmoteId))
    {
        uint8 const wanted = StandStateForEmoteAnim(em->textid);
        if (wanted != UNIT_STAND_STATE_STAND && bot->GetStandState() == UNIT_STAND_STATE_STAND)
        {
            bot->SetStandState(wanted);
            appliedStand = wanted;
        }
    }

    uint32 const emoteState = bot->GetUInt32Value(UNIT_NPC_EMOTESTATE);
    if (emoteState != 0 || appliedStand != UNIT_STAND_STATE_STAND)
    {
        bot->m_Events.AddEvent(
            new BotClearEmoteStateEvent(bot->GetObjectGuid(), appliedStand, emoteState),
            bot->m_Events.CalculateTime(3000));
    }
}

void ScheduleBotExpression(Player* bot, ObjectGuid targetGuid, uint32_t textEmoteId, uint32_t delayMs)
{
    if (!bot)
        return;

    bot->m_Events.AddEvent(
        new BotExpressionEvent(bot->GetObjectGuid(), targetGuid, textEmoteId),
        bot->m_Events.CalculateTime(delayMs));
}

uint32_t GetMirrorEmote(uint32_t inbound)
{
    switch (inbound)
    {
        case TEXTEMOTE_WAVE:         return TEXTEMOTE_WAVE;
        case TEXTEMOTE_HELLO:        return TEXTEMOTE_HELLO;
        case TEXTEMOTE_GREET:        return TEXTEMOTE_GREET;
        case TEXTEMOTE_HAIL:         return TEXTEMOTE_WAVE;
        case TEXTEMOTE_BOW:          return TEXTEMOTE_BOW;
        case TEXTEMOTE_CURTSEY:      return TEXTEMOTE_BOW;
        case TEXTEMOTE_SALUTE:       return TEXTEMOTE_SALUTE;
        case TEXTEMOTE_NOD:          return TEXTEMOTE_NOD;
        case TEXTEMOTE_AGREE:        return TEXTEMOTE_AGREE;
        case TEXTEMOTE_CHEER:        return TEXTEMOTE_CHEER;
        case TEXTEMOTE_APPLAUD:      return TEXTEMOTE_CLAP;
        case TEXTEMOTE_CLAP:         return TEXTEMOTE_CLAP;
        case TEXTEMOTE_LAUGH:        return TEXTEMOTE_CHUCKLE;
        case TEXTEMOTE_DANCE:        return TEXTEMOTE_DANCE;
        case TEXTEMOTE_THANK:        return TEXTEMOTE_BOW;
        case TEXTEMOTE_CONGRATULATE: return TEXTEMOTE_THANK;
        case TEXTEMOTE_HUG:          return TEXTEMOTE_HUG;
        case TEXTEMOTE_TOAST:        return TEXTEMOTE_TOAST;
        case TEXTEMOTE_BYE:          return TEXTEMOTE_WAVE;
        default:                      return 0;
    }
}

uint32_t GetCounterEmote(uint32_t inbound)
{
    switch (inbound)
    {
        case TEXTEMOTE_FLEX:      return TEXTEMOTE_LAUGH;
        case TEXTEMOTE_RUDE:      return TEXTEMOTE_GLARE;
        case TEXTEMOTE_SPIT:      return TEXTEMOTE_ANGRY;
        case TEXTEMOTE_INSULT:    return TEXTEMOTE_SNARL;
        case TEXTEMOTE_MOCK:      return TEXTEMOTE_FROWN;
        case TEXTEMOTE_TAUNT:     return TEXTEMOTE_THREATEN;
        case TEXTEMOTE_THREATEN:  return TEXTEMOTE_BRANDISH;
        case TEXTEMOTE_POKE:      return TEXTEMOTE_EYEBROW;
        case TEXTEMOTE_TICKLE:    return TEXTEMOTE_GIGGLE;
        case TEXTEMOTE_KISS:      return TEXTEMOTE_BLUSH;
        case TEXTEMOTE_FLIRT:     return TEXTEMOTE_BASHFUL;
        case TEXTEMOTE_CRY:       return TEXTEMOTE_COMFORT;
        case TEXTEMOTE_MOURN:     return TEXTEMOTE_COMFORT;
        case TEXTEMOTE_PLEAD:     return TEXTEMOTE_PONDER;
        case TEXTEMOTE_BEG:       return TEXTEMOTE_SHRUG;
        case TEXTEMOTE_PANIC:    return TEXTEMOTE_READY;
        case TEXTEMOTE_SIGH:       return TEXTEMOTE_NOD;
        case TEXTEMOTE_PONDER:    return TEXTEMOTE_SHRUG;
        case TEXTEMOTE_STARE:     return TEXTEMOTE_EYEBROW;
        case TEXTEMOTE_ROAR:      return TEXTEMOTE_CHEER;
        default:                   return 0;
    }
}

AzerothFriendEmoteScript::AzerothFriendEmoteScript()
    : PlayerScript("AzerothFriendEmoteScript", { PLAYERHOOK_ON_TEXT_EMOTE })
{
}

void AzerothFriendEmoteScript::OnTextEmote(Player* player, uint32 textEmote, uint32 /*emoteNum*/, ObjectGuid guid)
{
    if (!player || guid.IsEmpty() || !sAzerothFriendConfig->enable)
        return;

    if (IsBotPlayer(player))
        return;

    Player* bot = sObjectAccessor.FindPlayer(guid);
    if (!bot || bot == player || !bot->IsInWorld())
        return;

    if (!IsBotPlayer(bot))
        return;

    if (bot->IsInCombat() || player->GetMap() != bot->GetMap())
        return;

    if (bot->GetDistance(player) > 30.0f)
        return;

    uint32_t reactEmote = GetMirrorEmote(textEmote);
    if (!reactEmote)
        reactEmote = GetCounterEmote(textEmote);

    if (reactEmote)
        ScheduleBotExpression(bot, player->GetObjectGuid(), reactEmote, 500);
}
