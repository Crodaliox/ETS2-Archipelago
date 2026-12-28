#include "utils/Json.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <utility>

std::string EscapeJsonString(const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size() + 16);

    for (unsigned char ch : value)
    {
        switch (ch)
        {
        case '\"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (ch < 0x20)
            {
                char unicodeEscape[7]{};
                std::snprintf(
                    unicodeEscape,
                    sizeof(unicodeEscape),
                    "\\u%04x",
                    static_cast<unsigned int>(ch)
                );
                escaped += unicodeEscape;
            }
            else
            {
                escaped.push_back(static_cast<char>(ch));
            }
            break;
        }
    }

    return escaped;
}

// ------------------------------------------------------------
// JSON TYPE EXTRACTION
// ------------------------------------------------------------

// Le handshake utilise uniquement le champ "type".
// Il n'est pas nécessaire d'introduire une bibliothèque JSON
// externe pour cette première étape.

std::string GetJsonStringField(
    const std::string& json,
    const char* field
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return {};

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return {};

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    // A JSON null or another non-string value is not a string field.
    if (position >= json.length() || json[position] != '"')
        return {};

    ++position;

    std::string value;

    while (position < json.length())
    {
        const char ch = json[position++];

        if (ch == '"')
            return value;

        if (ch == '\\' && position < json.length())
        {
            const char escaped = json[position++];

            switch (escaped)
            {
            case '"':  value.push_back('"');  break;
            case '\\': value.push_back('\\'); break;
            case '/':  value.push_back('/');  break;
            case 'b':  value.push_back('\b'); break;
            case 'f':  value.push_back('\f'); break;
            case 'n':  value.push_back('\n'); break;
            case 'r':  value.push_back('\r'); break;
            case 't':  value.push_back('\t'); break;
            default:
                // Unicode escape sequences are not needed for our protocol
                // identifiers; preserve the escaped character rather than
                // reading beyond the string.
                value.push_back(escaped);
                break;
            }

            continue;
        }

        value.push_back(ch);
    }

    return {};
}

bool GetJsonStringArrayField(
    const std::string& json,
    const char* field,
    std::vector<std::string>& values
)
{
    const std::string key = std::string("\"") + field + "\"";
    const size_t keyPosition = json.find(key);
    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition = json.find(':', keyPosition + key.length());
    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;
    while (position < json.size() &&
        std::isspace(static_cast<unsigned char>(json[position])))
        ++position;

    if (position >= json.size() || json[position] != '[')
        return false;
    ++position;

    std::vector<std::string> parsed;
    while (position < json.size())
    {
        while (position < json.size() &&
            std::isspace(static_cast<unsigned char>(json[position])))
            ++position;

        if (position >= json.size())
            return false;
        if (json[position] == ']')
        {
            values = std::move(parsed);
            return true;
        }
        if (json[position] != '"')
            return false;
        ++position;

        std::string value;
        bool closed = false;
        while (position < json.size())
        {
            const char ch = json[position++];
            if (ch == '"')
            {
                closed = true;
                break;
            }
            if (ch == '\\')
            {
                if (position >= json.size())
                    return false;
                const char escaped = json[position++];
                switch (escaped)
                {
                case '"': value.push_back('"'); break;
                case '\\': value.push_back('\\'); break;
                case '/': value.push_back('/'); break;
                case 'b': value.push_back('\b'); break;
                case 'f': value.push_back('\f'); break;
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                default: return false; // City names do not need \u escapes (UTF-8 is sent directly).
                }
            }
            else
            {
                value.push_back(ch);
            }
        }
        if (!closed)
            return false;
        parsed.push_back(std::move(value));

        while (position < json.size() &&
            std::isspace(static_cast<unsigned char>(json[position])))
            ++position;
        if (position >= json.size())
            return false;
        if (json[position] == ',')
        {
            ++position;
            continue;
        }
        if (json[position] == ']')
        {
            values = std::move(parsed);
            return true;
        }
        return false;
    }

    return false;
}

bool GetJsonUInt64Field(
    const std::string& json,
    const char* field,
    uint64_t& value
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    if (position >= json.length() ||
        !std::isdigit(static_cast<unsigned char>(json[position])))
    {
        return false;
    }

    const char* begin = json.c_str() + position;
    char* end = nullptr;

    errno = 0;
    const unsigned long long parsed = std::strtoull(begin, &end, 10);

    if (errno == ERANGE || end == begin)
        return false;

    value = static_cast<uint64_t>(parsed);
    return true;
}

bool GetJsonBoolField(
    const std::string& json,
    const char* field,
    bool& value
)
{
    const std::string key =
        std::string("\"") + field + "\"";

    const size_t keyPosition = json.find(key);

    if (keyPosition == std::string::npos)
        return false;

    const size_t colonPosition =
        json.find(':', keyPosition + key.length());

    if (colonPosition == std::string::npos)
        return false;

    size_t position = colonPosition + 1;

    while (position < json.length() &&
        std::isspace(static_cast<unsigned char>(json[position])))
    {
        ++position;
    }

    if (json.compare(position, 4, "true") == 0)
    {
        value = true;
        return true;
    }

    if (json.compare(position, 5, "false") == 0)
    {
        value = false;
        return true;
    }

    return false;
}
