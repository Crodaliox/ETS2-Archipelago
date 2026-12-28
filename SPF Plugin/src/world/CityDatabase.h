#pragma once

#include <cstddef>
#include <string>

// Villes du jeu de base. Même ordre que BASE_GAME_CITIES dans worlds/ets2/cities.py :
// l'index sert à construire les IDs Archipelago.
inline constexpr const char* BASE_GAME_CITIES[] =
{
    // Austria
    "Graz",
    "Innsbruck",
    "Klagenfurt am Wörthersee",
    "Linz",
    "Salzburg",
    "Wien",
    // Belgium
    "Antwerpen",
    "Brussel",
    "Liège",
    // Czech Republic
    "Brno",
    "Praha",
    // France
    "Calais",
    "Dijon",
    "Lille",
    "Lyon",
    "Metz",
    "Paris",
    "Reims",
    "Strasbourg",
    // Germany
    "Berlin",
    "Bremen",
    "Dortmund",
    "Dresden",
    "Duisburg",
    "Düsseldorf",
    "Erfurt",
    "Frankfurt am Main",
    "Hamburg",
    "Hannover",
    "Kassel",
    "Kiel",
    "Köln",
    "Leipzig",
    "Magdeburg",
    "Mannheim",
    "München",
    "Nürnberg",
    "Osnabrück",
    "Rostock",
    "Stuttgart",
    "Travemünde",
    // Italy
    "Milano",
    "Torino",
    "Trieste",
    "Venezia",
    "Verona",
    // Luxembourg
    "Luxembourg",
    // Netherlands
    "Amsterdam",
    "Eindhoven",
    "Groningen",
    "Rotterdam",
    // Poland
    "Poznań",
    "Szczecin",
    "Wrocław",
    // Slovakia
    "Bratislava",
    // Switzerland
    "Bern",
    "Genève",
    "Zürich",
    // United Kingdom
    "Aberdeen",
    "Birmingham",
    "Cambridge",
    "Cardiff",
    "Carlisle",
    "Dover",
    "Edinburgh",
    "Felixstowe",
    "Glasgow",
    "Grimsby",
    "Liverpool",
    "London",
    "Manchester",
    "Newcastle upon Tyne",
    "Plymouth",
    "Sheffield",
    "Southampton",
    "Swansea"
};

inline constexpr size_t BASE_GAME_CITY_COUNT =
sizeof(BASE_GAME_CITIES) / sizeof(BASE_GAME_CITIES[0]);

std::string NormalizeCityKey(const std::string& value);
int FindBaseGameCityIndex(const std::string& gameCityName);
const char* GetCanonicalBaseGameCity(const std::string& gameCityName);
