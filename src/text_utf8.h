// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#pragma once

// ============================================================
// UTF-8 <-> UTF-16
// ============================================================
//
// O programa guarda e mostra texto em UTF-8 (ImGui, rede); o
// Windows fala UTF-16 (nomes de janela e de dispositivo,
// caminhos, registro). Incluir depois de <windows.h>.
// ============================================================

#include <string>
#include <string_view>

inline std::string WideToUtf8(
    std::wstring_view text)
{
    if (text.empty())
        return std::string();

    int size =
        WideCharToMultiByte(
            CP_UTF8, 0,
            text.data(), static_cast<int>(text.size()),
            nullptr, 0, nullptr, nullptr);

    if (size <= 0)
        return std::string();

    std::string result(static_cast<size_t>(size), '\0');

    WideCharToMultiByte(
        CP_UTF8, 0,
        text.data(), static_cast<int>(text.size()),
        result.data(), size, nullptr, nullptr);

    return result;
}


inline std::wstring Utf8ToWide(
    std::string_view text)
{
    if (text.empty())
        return std::wstring();

    int size =
        MultiByteToWideChar(
            CP_UTF8, 0,
            text.data(), static_cast<int>(text.size()),
            nullptr, 0);

    if (size <= 0)
        return std::wstring();

    std::wstring result(static_cast<size_t>(size), L'\0');

    MultiByteToWideChar(
        CP_UTF8, 0,
        text.data(), static_cast<int>(text.size()),
        result.data(), size);

    return result;
}
