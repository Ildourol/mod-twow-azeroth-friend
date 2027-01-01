#pragma once

#include "Common.h"
#include "Config/Config.h"
#include "Database/DBCStructure.h"
#include "Log.h"
#include "Maps/Map.h"
#include "Maps/MapManager.h"
#include "Objects/ItemPrototype.h"
#include "Objects/TradeData.h"
#include "Spells/SpellDefines.h"
#include <array>
#include <charconv>
#include <functional>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

#ifndef HAVE_TORTOISEBOTS
#define HAVE_TORTOISEBOTS 0
#endif

#ifndef SEC_GAMEMASTER
#define SEC_GAMEMASTER SEC_DEVELOPER
#endif

// VMaNGOS compatibility aliases previously supplied by TortoiseBots's cmangos-compat-shim.h
#if HAVE_TORTOISEBOTS
#ifndef TORTOISEBOTS_VMANGOS_HOST
#define TORTOISEBOTS_VMANGOS_HOST 1
#endif
#ifndef MANGOSBOT_ZERO
#define MANGOSBOT_ZERO 1
#endif
#ifndef CMANGOS
#define CMANGOS 1
#endif
#include "ai/botpch.h"
#else
using AreaTableEntry = AreaEntry;

#ifndef AREA_FLAG_CAPITAL
#define AREA_FLAG_CAPITAL AREA_FLAG_LINKED_CHAT
#endif
#endif

#ifndef ITEM_FLAG_HAS_LOOT
#define ITEM_FLAG_HAS_LOOT ITEM_FLAG_LOOTABLE
#endif

#ifndef SPELL_ATTR_OUTDOORS_ONLY
#define SPELL_ATTR_OUTDOORS_ONLY SPELL_ATTR_ONLY_OUTDOORS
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

    void EmitWarnLog(std::string const& message);
    void EmitErrorLog(std::string const& message);
    void EmitDebugLog(std::string const& message);

    inline size_t ParseFormatNumber(std::string_view text)
    {
        size_t number = 0;
        auto const result = std::from_chars(text.data(), text.data() + text.size(), number);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
            throw std::invalid_argument("Invalid format number");
        return number;
    }

    template <typename T>
    void AppendFormatValue(std::ostringstream& out, T const& value, std::string_view spec)
    {
        if (spec.empty())
        {
            if constexpr (std::is_same_v<T, signed char> || std::is_same_v<T, unsigned char>)
                out << static_cast<int>(value);
            else if constexpr (std::is_floating_point_v<T>)
            {
                char buffer[64];
                auto const result = std::to_chars(buffer, buffer + sizeof(buffer), value);
                if (result.ec != std::errc{})
                    throw std::invalid_argument("Unable to format floating-point value");
                out.write(buffer, result.ptr - buffer);
            }
            else
                out << value;
            return;
        }

        auto const flags = out.flags();
        if constexpr (std::is_floating_point_v<T>)
        {
            if (spec.size() < 3 || spec.front() != '.' || spec.back() != 'f')
                throw std::invalid_argument("Unsupported floating-point format");
            auto const precision = out.precision();
            out << std::fixed << std::setprecision(static_cast<int>(ParseFormatNumber(spec.substr(1, spec.size() - 2)))) << value;
            out.precision(precision);
        }
        else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>)
        {
            if (spec.size() < 3 || spec.front() != '0' || spec.back() != 'x')
                throw std::invalid_argument("Unsupported integer format");
            auto const fill = out.fill();
            out << std::hex << std::setfill('0') << std::setw(static_cast<int>(ParseFormatNumber(spec.substr(1, spec.size() - 2))))
                << static_cast<uintmax_t>(value);
            out.fill(fill);
        }
        else
            throw std::invalid_argument("Unsupported format specifier");
        out.flags(flags);
    }

    // Module call sites use sequential or indexed fields, fixed decimals, and zero-padded hex.
    template <typename... Args>
    std::string FormatMessage(std::string_view format, Args const&... args)
    {
        using FormatValue = std::function<void(std::ostringstream&, std::string_view)>;
        std::array<FormatValue, sizeof...(Args)> const values = {
            ([&args](std::ostringstream& out, std::string_view spec) { AppendFormatValue(out, args, spec); })...
        };
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::boolalpha;
        size_t nextArg = 0;
        for (size_t pos = 0; pos < format.size(); ++pos)
        {
            char const ch = format[pos];
            if (ch != '{' && ch != '}')
            {
                out << ch;
                continue;
            }
            if (pos + 1 < format.size() && format[pos + 1] == ch)
            {
                out << ch;
                ++pos;
                continue;
            }

            size_t const end = format.find('}', pos + 1);
            if (ch != '{' || end == std::string_view::npos)
                throw std::invalid_argument("Unmatched format brace");
            auto const field = format.substr(pos + 1, end - pos - 1);
            size_t const colon = field.find(':');
            auto const index = field.substr(0, colon);
            size_t const arg = index.empty() ? nextArg++ : ParseFormatNumber(index);
            if (arg >= values.size())
                throw std::invalid_argument("Format argument index out of range");
            values[arg](out, colon == std::string_view::npos ? std::string_view{} : field.substr(colon + 1));
            pos = end;
        }
        return out.str();
    }
}

#define AF_LOG_INFO(...)  sLog.outString("%s", AzerothFriendCompat::FormatMessage(__VA_ARGS__).c_str())
#define AF_LOG_WARN(...)  AzerothFriendCompat::EmitWarnLog(AzerothFriendCompat::FormatMessage(__VA_ARGS__))
#define AF_LOG_ERROR(...) AzerothFriendCompat::EmitErrorLog(AzerothFriendCompat::FormatMessage(__VA_ARGS__))
#define AF_LOG_DEBUG(...) AzerothFriendCompat::EmitDebugLog(AzerothFriendCompat::FormatMessage(__VA_ARGS__))
