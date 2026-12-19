// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "base64url.h"

namespace
{

const char ALPHABET[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789-_";

} // namespace


std::string Base64UrlEncode(
    const std::vector<uint8_t>& data,
    bool pad)
{
    std::string out;

    out.reserve((data.size() + 2) / 3 * 4);

    for (size_t i = 0; i < data.size(); i += 3)
    {
        uint32_t chunk = static_cast<uint32_t>(data[i]) << 16;

        if (i + 1 < data.size()) chunk |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < data.size()) chunk |= data[i + 2];

        out += ALPHABET[(chunk >> 18) & 63];
        out += ALPHABET[(chunk >> 12) & 63];

        if (i + 1 < data.size())
            out += ALPHABET[(chunk >> 6) & 63];
        else if (pad)
            out += '=';

        if (i + 2 < data.size())
            out += ALPHABET[chunk & 63];
        else if (pad)
            out += '=';
    }

    return out;
}


bool Base64UrlDecode(
    const std::string& text,
    std::vector<uint8_t>& out)
{
    out.clear();

    uint32_t buffer = 0;

    int bits = 0;

    size_t symbols = 0;

    for (char c : text)
    {
        int value;

        if (c >= 'A' && c <= 'Z') value = c - 'A';
        else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
        else if (c >= '0' && c <= '9') value = c - '0' + 52;
        else if (c == '-' || c == '+') value = 62;
        else if (c == '_' || c == '/') value = 63;
        else if (c == '=' || c == '\r' || c == '\n') continue;
        else return false;

        ++symbols;

        buffer = (buffer << 6) | static_cast<uint32_t>(value);

        bits += 6;

        if (bits >= 8)
        {
            bits -= 8;

            out.push_back(static_cast<uint8_t>((buffer >> bits) & 0xFF));
        }
    }

    // 1 caractere sobrando nunca forma um byte: texto cortado.
    return symbols % 4 != 1;
}
