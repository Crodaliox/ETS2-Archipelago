#include "world/CityDatabase.h"

#include <cctype>
#include <cstring>
#include <utility>

// Normalise les noms retournés par Game World. Certaines versions du jeu
// renvoient des tokens localisables comme @@dortmund@@ au lieu de Dortmund.
static void ReplaceAll(std::string& value, const std::string& from, const std::string& to)
{
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = value.find(from, pos)) != std::string::npos)
    {
        value.replace(pos, from.size(), to);
        pos += to.size();
    }
}

std::string NormalizeCityKey(const std::string& value)
{
    std::string key = value;
    if (key.size() >= 4 && key.compare(0, 2, "@@") == 0 &&
        key.compare(key.size() - 2, 2, "@@") == 0)
    {
        key = key.substr(2, key.size() - 4);
    }

    // Unicode UTF-8 -> translittération stable pour les villes accentuées.
    const std::pair<const char*, const char*> replacements[] = {
        // German umlauts keep their conventional transliteration so that
        // both "München" and "Muenchen" resolve to the same city key.
        { "\xC3\xA4", "ae" },{ "\xC3\x84", "ae" },
        { "\xC3\xB6", "oe" },{ "\xC3\x96", "oe" },
        { "\xC3\xBC", "ue" },{ "\xC3\x9C", "ue" },
        { "\xC3\x9F", "ss" },
        // Accented Latin characters used by European city names.
        { "\xC3\xA0", "a" },{ "\xC3\x80", "a" },
        { "\xC3\xA1", "a" },{ "\xC3\x81", "a" },
        { "\xC3\xA2", "a" },{ "\xC3\x82", "a" },
        { "\xC3\xA3", "a" },{ "\xC3\x83", "a" },
        { "\xC3\xA5", "a" },{ "\xC3\x85", "a" },
        { "\xC3\xA7", "c" },{ "\xC3\x87", "c" },
        { "\xC3\xA8", "e" },{ "\xC3\x88", "e" },
        { "\xC3\xA9", "e" },{ "\xC3\x89", "e" },
        { "\xC3\xAA", "e" },{ "\xC3\x8A", "e" },
        { "\xC3\xAB", "e" },{ "\xC3\x8B", "e" },
        { "\xC3\xAC", "i" },{ "\xC3\x8C", "i" },
        { "\xC3\xAD", "i" },{ "\xC3\x8D", "i" },
        { "\xC3\xAE", "i" },{ "\xC3\x8E", "i" },
        { "\xC3\xAF", "i" },{ "\xC3\x8F", "i" },
        { "\xC3\xB1", "n" },{ "\xC3\x91", "n" },
        { "\xC3\xB2", "o" },{ "\xC3\x92", "o" },
        { "\xC3\xB3", "o" },{ "\xC3\x93", "o" },
        { "\xC3\xB4", "o" },{ "\xC3\x94", "o" },
        { "\xC3\xB5", "o" },{ "\xC3\x95", "o" },
        { "\xC3\xB9", "u" },{ "\xC3\x99", "u" },
        { "\xC3\xBA", "u" },{ "\xC3\x9A", "u" },
        { "\xC3\xBB", "u" },{ "\xC3\x9B", "u" },
        { "\xC3\xBD", "y" },{ "\xC3\x9D", "y" },
        // Polish and Czech/Slovak letters.
        { "\xC4\x85", "a" },{ "\xC4\x84", "a" },
        { "\xC4\x87", "c" },{ "\xC4\x86", "c" },
        { "\xC4\x8D", "c" },{ "\xC4\x8C", "c" },
        { "\xC4\x99", "e" },{ "\xC4\x98", "e" },
        { "\xC4\x9B", "e" },{ "\xC4\x9A", "e" },
        { "\xC5\x82", "l" },{ "\xC5\x81", "l" },
        { "\xC5\x84", "n" },{ "\xC5\x83", "n" },
        { "\xC5\x9B", "s" },{ "\xC5\x9A", "s" },
        { "\xC5\xA1", "s" },{ "\xC5\xA0", "s" },
        { "\xC5\xBA", "z" },{ "\xC5\xBB", "z" },
        { "\xC5\xBC", "z" },{ "\xC5\xBD", "z" },
        { "\xC5\xBE", "z" },
        { "\xC5\x99", "r" },{ "\xC5\x98", "r" },
        { "\xC5\xAF", "u" },{ "\xC5\xAE", "u" },
        { "\xC5\xA5", "t" },{ "\xC5\xA4", "t" }
    };
    for (const auto& pair : replacements)
        ReplaceAll(key, pair.first, pair.second);

    std::string normalized;
    normalized.reserve(key.size());
    bool pendingSpace = false;
    for (unsigned char ch : key)
    {
        if (ch == '-' || ch == '_' || ch == '/' || ch == '.' || std::isspace(ch))
        {
            pendingSpace = !normalized.empty();
            continue;
        }
        if (pendingSpace)
        {
            normalized.push_back(' ');
            pendingSpace = false;
        }
        normalized.push_back(static_cast<char>(std::tolower(ch)));
    }

    // Quelques identifiants internes SCS utilisent une orthographe simplifiée.
    if (normalized == "dusseldorf") normalized = "duesseldorf";
    else if (normalized == "koln") normalized = "koeln";
    else if (normalized == "munchen") normalized = "muenchen";
    else if (normalized == "nurnberg") normalized = "nuernberg";
    else if (normalized == "osnabruck") normalized = "osnabrueck"; // token SCS @@osnabruck@@ -> Osnabrück
    else if (normalized == "zurich") normalized = "zuerich";
    // Noms internes SCS parfois plus courts que le nom de Location AP.
    else if (normalized == "klagenfurt") normalized = "klagenfurt am worthersee";
    else if (normalized == "frankfurt") normalized = "frankfurt am main";
    else if (normalized == "newcastle") normalized = "newcastle upon tyne";
    else if (normalized == "brussels") normalized = "brussel";

    return normalized;
}

// Some SCS city identifiers use an English or local-language exonym instead
// of the spelling used by the Archipelago World. The @@token@@ wrapper is
// removed by NormalizeCityKey, then these aliases map the resulting key back
// to the canonical World city. The canonical BASE_GAME_CITIES array and its
// order are deliberately left unchanged because its index is used in AP IDs.
struct CityNameAlias
{
    const char* alias;
    const char* canonical;
};

static constexpr CityNameAlias CITY_NAME_ALIASES[] =
{
    // Austria
    { "vienna", "Wien" },
    { "vienne", "Wien" },
    { "viden", "Wien" },
    { "wieden", "Wien" },
    // Belgium
    { "antwerp", "Antwerpen" },
    { "anvers", "Antwerpen" },
    { "anversa", "Antwerpen" },
    { "brussels", "Brussel" },
    { "bruxelles", "Brussel" },
    { "bruessel", "Brussel" },
    // Czech Republic
    { "prague", "Praha" },
    { "prag", "Praha" },
    { "praga", "Praha" },
    { "brunn", "Brno" },
    // France / Germany and German exonyms
    { "francfort", "Frankfurt am Main" },
    { "francoforte", "Frankfurt am Main" },
    { "frankfurt main", "Frankfurt am Main" },
    { "cologne", "Köln" },
    { "colonia", "Köln" },
    { "hanover", "Hannover" },
    { "koeln", "Köln" },
    { "munich", "München" },
    { "nuremberg", "Nürnberg" },
    { "nuernberg", "Nürnberg" },
    { "travemunde", "Travemünde" },
    { "strassburg", "Strasbourg" },
    // Italy
    { "milan", "Milano" },
    { "mailand", "Milano" },
    { "turin", "Torino" },
    { "venice", "Venezia" },
    { "venise", "Venezia" },
    { "venedig", "Venezia" },
    // Luxembourg
    { "luxemburg", "Luxembourg" },
    // Poland
    { "posen", "Poznań" },
    { "breslau", "Wrocław" },
    { "stettin", "Szczecin" },
    // Slovakia
    { "pressburg", "Bratislava" },
    // Switzerland
    { "geneva", "Genève" },
    { "genf", "Genève" },
    { "ginevra", "Genève" },
    { "zurigo", "Zürich" },
    // United Kingdom
    { "edimbourg", "Edinburgh" },
    { "londres", "London" }
};

int FindBaseGameCityIndex(const std::string& gameCityName)
{
    const std::string key = NormalizeCityKey(gameCityName);

    // First pass: exact canonical spelling, including ordinary @@city@@ tokens.
    for (size_t i = 0; i < BASE_GAME_CITY_COUNT; ++i)
    {
        if (NormalizeCityKey(BASE_GAME_CITIES[i]) == key)
            return static_cast<int>(i);
    }

    // Second pass: known SCS/local-language aliases. Resolve the alias to a
    // canonical World name, then return that city's stable array index.
    for (const auto& alias : CITY_NAME_ALIASES)
    {
        if (NormalizeCityKey(alias.alias) != key)
            continue;

        for (size_t i = 0; i < BASE_GAME_CITY_COUNT; ++i)
        {
            if (std::strcmp(BASE_GAME_CITIES[i], alias.canonical) == 0)
                return static_cast<int>(i);
        }
    }

    return -1;
}

const char* GetCanonicalBaseGameCity(const std::string& gameCityName)
{
    const int index = FindBaseGameCityIndex(gameCityName);
    return index < 0 ? nullptr : BASE_GAME_CITIES[static_cast<size_t>(index)];
}
