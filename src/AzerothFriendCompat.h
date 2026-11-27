#pragma once

#include "Common.h"
#include "Config/Config.h"
#include "Log.h"
#include "fmt/core.h"
#include <string>
#include <type_traits>

#ifndef HAVE_TORTOISEBOTS
#define HAVE_TORTOISEBOTS 0
#endif

#ifndef SEC_GAMEMASTER
#define SEC_GAMEMASTER SEC_DEVELOPER
#endif

namespace AzerothFriendCompat
{
    inline bool GetConfigBool(char const* key, bool def)
    {
        return sConfig.GetBoolDefault(key, def);
    }

    inline uint32 GetConfigUInt32(char const* key, uint32 def)
    {
        int32 val = sConfig.GetIntDefault(key, static_cast<int32>(def));
        return val < 0 ? 0u : static_cast<uint32>(val);
    }

    inline int32 GetConfigInt32(char const* key, int32 def)
    {
        return sConfig.GetIntDefault(key, def);
    }

    inline float GetConfigFloat(char const* key, float def)
    {
        return sConfig.GetFloatDefault(key, def);
    }

    inline std::string GetConfigString(char const* key, char const* def)
    {
        return sConfig.GetStringDefault(key, def ? def : "");
    }

    inline std::string GetConfigString(char const* key, std::string const& def)
    {
        return sConfig.GetStringDefault(key, def.c_str());
    }
}

#define AF_LOG_INFO(...)  sLog.outBasic("%s", fmt::format(__VA_ARGS__).c_str())
#define AF_LOG_WARN(...)  sLog.outBasic("%s", fmt::format(__VA_ARGS__).c_str())
#define AF_LOG_ERROR(...) sLog.outError("%s", fmt::format(__VA_ARGS__).c_str())
#define AF_LOG_DEBUG(...) sLog.outDebug("%s", fmt::format(__VA_ARGS__).c_str())
