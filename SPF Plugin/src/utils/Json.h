#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Utility functions for parsing JSON messages received from the Archipelago server.
std::string EscapeJsonString(const std::string& value);
std::string GetJsonStringField(const std::string& json, const char* field);
bool GetJsonStringArrayField(const std::string& json, const char* field, std::vector<std::string>& values);
bool GetJsonUInt64Field(const std::string& json, const char* field, uint64_t& value);
bool GetJsonBoolField(const std::string& json, const char* field, bool& value);
