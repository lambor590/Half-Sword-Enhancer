#pragma once

#include <string>
#include <string_view>

/// The flat JSON the launcher and the mod exchange: every value in a request is a string.
namespace JsonText {
    [[nodiscard]] inline std::string Quote(std::string_view input) {
        std::string out;
        out.reserve(input.size() + 8);
        out.push_back('"');
        for (const char character : input) {
            switch (character) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (static_cast<unsigned char>(character) >= 0x20) out.push_back(character);
                    break;
            }
        }
        out.push_back('"');
        return out;
    }

    [[nodiscard]] inline std::string Field(std::string_view json, std::string_view key) {
        const std::string needle = "\"" + std::string(key) + "\"";
        std::size_t position = json.find(needle);
        // The same text can come earlier as a value; a key has a colon behind it.
        while (position != std::string_view::npos) {
            const std::size_t after = json.find_first_not_of(" \t", position + needle.size());
            if (after != std::string_view::npos && json[after] == ':') {
                position = json.find_first_not_of(" \t", after + 1);
                break;
            }
            position = json.find(needle, position + needle.size());
        }
        if (position == std::string_view::npos || json[position] != '"') return {};

        std::string out;
        for (++position; position < json.size(); ++position) {
            const char character = json[position];
            if (character == '"') return out;
            if (character != '\\' || position + 1 == json.size()) {
                out.push_back(character);
                continue;
            }
            switch (const char escaped = json[++position]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(escaped); break;
            }
        }
        return {};
    }
}
