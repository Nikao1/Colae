// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#pragma once

// ============================================================
// Base64 "urlsafe" (- e _ no lugar de + e /)
// ============================================================
//
// pad = '=' no fim (campos criptografados, imagens). Os convites
// manuais vao sem, pra ficarem mais curtos.
//
// A leitura aceita os dois jeitos (com ou sem '=', e tambem + e
// / do base64 comum) e recusa qualquer outro caractere.
// ============================================================

#include <cstdint>
#include <string>
#include <vector>

std::string Base64UrlEncode(
    const std::vector<uint8_t>& data,
    bool pad = true
);

bool Base64UrlDecode(
    const std::string& text,
    std::vector<uint8_t>& out
);
