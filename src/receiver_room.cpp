// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "receiver_internal.h"


// ============================================================
// SALA
// ============================================================
//
// Dentro da sala a tela alterna entre:
//
//   Lobby  a lista (quem transmite, quem esta, transmitir)
//   Watch  assistindo alguem (video + painel)
//   Share  as telas do modo Transmitir (opcoes, escolher a
//          tela, painel da transmissao)
//
// Assistir alguem = entrar na SESSAO dessa pessoa pelo caminho
// de sempre (StartConnect com o codigo da sessao). Trocar de
// tela = ViewerDisconnect + conectar na outra.
// ============================================================


RoomClient g_room;

RoomView g_roomView = RoomView::Lobby;

// Quem esta sendo assistido (vazio = ninguem). So a thread da
// janela mexe nestes.
std::string g_watchSessionCode;
std::string g_watchName;

// Acabou de clicar em "Assistir": vai pro video quando
// conectar.
bool g_watchAutoShow = false;

std::string g_roomNotice;
std::string g_roomError;


// ------------------------------------------------------------
// Chat, avisos e reconexao (so a thread da janela mexe)
// ------------------------------------------------------------

char g_chatInput[300]{};

// Chat aberto por cima do video.
bool g_videoChatOpen = false;

// Por o cursor no campo do chat no proximo frame.
bool g_chatFocus = false;

// Quantas mensagens ja foram vistas (chat visivel) e quantas ja
// viraram aviso.
uint64_t g_chatSeenTotal = 0;
uint64_t g_chatToastedTotal = 0;

// As mensagens que ja estavam na sala ao entrar (historico) nao
// viram avisos nem contam como novas.
bool g_chatBaselineDone = false;

std::vector<Toast> g_toasts;

// Estado anterior da sala, pra avisar quem entrou/saiu/comecou.
RoomState g_previousRoomState;
bool g_haveRoomBaseline = false;

// Link novo: quantas trocas ja vistas, o codigo de antes (pra
// atualizar salas fixas e recentes) e se foi esta pessoa que
// pediu (muda o aviso).
// Teste de conexao (Configuracoes > Geral): roda numa thread
// (ate ~6 s); o resultado fica em g_netTest* (g_uiMutex).
std::atomic<bool> g_netTestBusy{ false };
std::string g_netTestText;
bool g_netTestBad = false;

uint64_t g_roomLinkChanges = 0;
std::string g_roomLinkCode;
bool g_newLinkMine = false;

// Reconexao automatica: tentativas seguidas sem imagem (o alvo
// fica em g_lastWatchTarget).
int g_reconnectAttempts = 0;


void AddToast(
    const std::string& text)
{
    double now = ImGui::GetTime();

    // Tira os que ja sumiram.
    g_toasts.erase(
        std::remove_if(
            g_toasts.begin(),
            g_toasts.end(),
            [now](const Toast& toast)
            {
                return now - toast.shownAt > 6.0;
            }),
        g_toasts.end());

    g_toasts.push_back(Toast{ text, now });
}


// ------------------------------------------------------------
// Atualizacoes - a cada frame
// ------------------------------------------------------------

// Texto do estado (aba Geral). outError = vermelho.
std::string UpdateStatusText(
    bool& outError)
{
    outError = false;

    std::string version = updater::GetLatestVersion();

    switch (updater::GetStatus())
    {
    case updater::Status::Checking:
        return "Procurando" + std::string(UiBusyDots());

    case updater::Status::UpToDate:
        return "Você está na versão mais recente.";

    case updater::Status::Available:
        return updater::CanAutoInstall()
            ? "Versão " + version + " disponível."
            : "Versão " + version + " disponível: baixe pelo GitHub e "
              "instale por cima (esta cópia não foi instalada pelo "
              "instalador).";

    case updater::Status::Downloading:
        return "Baixando a versão " + version + "... " +
               std::to_string(static_cast<int>(updater::DownloadProgress() * 100.0f + 0.5f)) +
               "%";

    case updater::Status::Ready:
        return "Instalando" + std::string(UiBusyDots());

    case updater::Status::Failed:
        outError = true;
        return "Não foi possível: " + updater::ErrorText() + ".";

    default:
        return std::string();
    }
}


// "Atualizar": confirma (e instala sozinho) ou, sem como instalar
// sozinho, abre a pagina de downloads.
void RequestUpdate()
{
    if (updater::GetStatus() != updater::Status::Available)
        return;

    if (updater::CanAutoInstall())
        g_updateConfirmOpen = true;
    else
        updater::OpenReleasePage();
}


void UpdateTick()
{
    ULONGLONG now = GetTickCount64();

    // Procura sozinho: ao abrir e a cada 6 horas.
    if (g_updateAuto &&
        g_updateNextCheck != 0 &&
        now >= g_updateNextCheck)
    {
        g_updateNextCheck = now + 6ull * 60 * 60 * 1000;

        updater::CheckAsync();
    }

    updater::Status status = updater::GetStatus();

    // Versao nova: um aviso (fora da tela inicial, que ja tem o
    // botao).
    if (status == updater::Status::Available)
    {
        std::string version = updater::GetLatestVersion();

        if (version != g_updateNotified)
        {
            g_updateNotified = version;

            if (g_appMode != AppMode::Home)
            {
                AddToast("Versão " + version + " do Colaê disponível: atualize pela tela inicial");
            }
        }
    }

    if (!g_updateInstallWanted)
        return;

    if (status == updater::Status::Failed)
    {
        g_updateInstallWanted = false;

        AddToast("Não foi possível atualizar: " + updater::ErrorText());
    }
    else if (status == updater::Status::Ready)
    {
        g_updateInstallWanted = false;

        // O instalador espera o "programa aberto" sumir.
        if (g_instanceMarker)
        {
            CloseHandle(g_instanceMarker);

            g_instanceMarker = nullptr;
        }

        if (updater::LaunchInstaller())
        {
            // Fecha de vez (sem ir pra bandeja).
            g_quitRequested = true;

            PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        }
        else
        {
            AddToast("Não foi possível atualizar: " + updater::ErrorText());
        }
    }
}


// ------------------------------------------------------------
// Tela inicial: nome, criar/entrar
// ------------------------------------------------------------

char g_nameInput[64]{};

char g_homeCodeInput[256]{};

// Nome da sala a criar (tela inicial; 32 letras no maximo).
char g_roomTitleInput[33]{};

// Recado desta pessoa na sala ("ja volto") e o campo de editar
// (ver PublishMyStatus). Some ao sair da sala.
std::string g_myNote;

char g_noteInput[61]{};

// Convite de sala na area de transferencia (codigo inteiro) e o
// ultimo que a pessoa ignorou/usou (nao aparece de novo).
std::string g_clipboardInvite;
std::string g_clipboardDismissed;

// Convite recebido (link clicado: linha de comando ou repassado
// por outra copia do programa). A thread da janela trata no
// proximo frame.
std::string g_pendingInvite;


// Protocolo "colae://" no Windows (so pra este usuario,
// sem administrador): clicar no link de convite abre o programa
// nesta pasta. Refeito a cada abertura (a pasta pode mudar).
void RegisterInviteProtocol()
{
    wchar_t exePath[MAX_PATH]{};

    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0)
        return;

    std::wstring exe = exePath;

    // Protocolos antigos (versoes "Stream Project" e "Chegae"):
    // saem.
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\streamproject");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\chegae");

    struct Value
    {
        const wchar_t* key;
        const wchar_t* name;
        std::wstring data;
    };

    const Value values[] =
    {
        { L"Software\\Classes\\colae", nullptr,
          L"URL:Cola\u00ea" },
        { L"Software\\Classes\\colae", L"URL Protocol",
          L"" },
        { L"Software\\Classes\\colae\\DefaultIcon", nullptr,
          L"\"" + exe + L"\",0" },
        { L"Software\\Classes\\colae\\shell\\open\\command",
          nullptr,
          L"\"" + exe + L"\" --convite \"%1\"" },
    };

    for (const Value& value : values)
    {
        HKEY key = nullptr;

        if (RegCreateKeyExW(
                HKEY_CURRENT_USER, value.key, 0, nullptr, 0,
                KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        {
            return;
        }

        RegSetValueExW(
            key,
            value.name,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(value.data.c_str()),
            static_cast<DWORD>((value.data.size() + 1) * sizeof(wchar_t)));

        RegCloseKey(key);
    }
}


// Convite na linha de comando ("--convite colae://...").
// Vazio = nenhum.
std::string InviteFromCommandLine(
    const wchar_t* commandLine)
{
    if (!commandLine)
        return std::string();

    const wchar_t* link = wcsstr(commandLine, L"colae://");

    if (!link)
        return std::string();

    std::wstring text = link;

    size_t end = text.find_first_of(L"\" ");

    if (end != std::wstring::npos)
    {
        text = text.substr(0, end);
    }

    std::string code;
    std::string secret;

    // (o link e so ASCII)
    std::string narrow;

    for (wchar_t c : text)
    {
        narrow += c < 128 ? static_cast<char>(c) : '?';
    }

    // Servidor junto no convite ("?s=..."): segue com a sala.
    std::string invite;
    std::string server;

    SplitInviteServer(narrow, invite, server);

    if (!ParseRoomInvite(invite, code, secret))
        return std::string();

    std::string full = secret.empty() ? code : code + "-" + secret;

    return server.empty() ? full : full + "@" + server;
}


 // "SPV1"


std::atomic<bool> g_homeBusy{ false };

std::atomic<HomeResult> g_homeResult{ HomeResult::None };

std::thread g_homeThread;

// Protegidos por g_uiMutex
std::string g_homeStatus;
std::string g_homeWorkerError;
std::string g_homeSessionCode;


// Primeira vez (sem nome salvo): a tela inicial pede so o
// nome e a foto.
bool g_needProfile = false;

// Convite chegou antes do nome: entra depois de "Continuar".
bool g_inviteWaiting = false;


// ------------------------------------------------------------
// Salas recentes (so neste PC; o codigo inteiro, com o segredo,
// fica no arquivo de configuracoes do programa)
// ------------------------------------------------------------


std::vector<RecentRoom> g_recentRooms;


void SaveRecentRooms()
{
    AppSettings& settings = ReceiverSettings();

    for (size_t i = 0; i < MAX_RECENT_ROOMS; ++i)
    {
        std::wstring key = L"SalaRecente" + std::to_wstring(i);

        if (i < g_recentRooms.size())
        {
            const RecentRoom& room = g_recentRooms[i];

            // quando|codigo|nome (o nome sem "|").
            std::string title = room.title;

            for (char& c : title)
            {
                if (c == '|') c = '/';
            }

            settings.SetString(
                key.c_str(),
                Utf8ToWide(
                    std::to_string(room.when) + "|" + room.code + "|" + title));
        }
        else
        {
            settings.SetString(key.c_str(), L"");
        }
    }
}


void LoadRecentRooms()
{
    g_recentRooms.clear();

    AppSettings& settings = ReceiverSettings();

    for (size_t i = 0; i < MAX_RECENT_ROOMS; ++i)
    {
        std::wstring key = L"SalaRecente" + std::to_wstring(i);

        std::string line = WideToUtf8(settings.GetString(key.c_str(), L""));

        size_t a = line.find('|');
        size_t b = a == std::string::npos ? a : line.find('|', a + 1);

        if (b == std::string::npos)
            continue;

        RecentRoom room;

        room.when = std::atoll(line.substr(0, a).c_str());
        room.code = line.substr(a + 1, b - a - 1);
        room.title = line.substr(b + 1);

        if (!room.code.empty())
        {
            g_recentRooms.push_back(room);
        }
    }
}


// Codigo pra passar adiante: o da sala e, se ela esta num
// servidor que nao e o padrao, "@servidor" junto (quem colar
// entra no servidor certo).
std::string RoomShareCode()
{
    std::string code = g_room.GetCode();

    std::string server = GetSignalingUrl();

    if (code.empty() || server == GetDefaultSignalingUrl())
        return code;

    if (server.rfind("https://", 0) == 0)
    {
        server = server.substr(8);
    }

    return code + "@" + server;
}


// Entrou (ou o nome mudou): vai pro topo da lista.
void RememberRoom(
    const std::string& code,
    const std::string& title)
{
    if (code.empty())
        return;

    for (auto it = g_recentRooms.begin(); it != g_recentRooms.end(); ++it)
    {
        if (it->code == code)
        {
            g_recentRooms.erase(it);
            break;
        }
    }

    RecentRoom room;

    room.code = code;
    room.title = title;
    room.when = static_cast<long long>(time(nullptr));

    g_recentRooms.insert(g_recentRooms.begin(), room);

    if (g_recentRooms.size() > MAX_RECENT_ROOMS)
    {
        g_recentRooms.resize(MAX_RECENT_ROOMS);
    }

    SaveRecentRooms();
}


void ForgetRoom(
    const std::string& code)
{
    // Compara so o codigo (sem o "@servidor").
    auto plain =
        [](const std::string& text)
        {
            return text.substr(0, text.find('@'));
        };

    for (auto it = g_recentRooms.begin(); it != g_recentRooms.end(); ++it)
    {
        if (plain(it->code) == plain(code))
        {
            g_recentRooms.erase(it);

            SaveRecentRooms();

            return;
        }
    }
}


// ------------------------------------------------------------
// Salas fixas
//
// Ficam sempre na tela inicial (as recentes sao so as 5 ultimas).
// O convite de uma sala fixa nunca vence: se ela esvaziou e sumiu
// do servidor, entrar recria a sala com o mesmo codigo (ver
// RoomClient::Join). Guardadas so neste computador, como as
// recentes (codigo completo, com o segredo).
// ------------------------------------------------------------

std::vector<RecentRoom> g_pinnedRooms;


// "RWRSAP" de "RWRSAP-K7F9QM2X@servidor".
std::string ShortRoomCode(
    const std::string& code)
{
    return code.substr(0, (std::min)(code.find('-'), code.find('@')));
}


int FindPinnedRoom(
    const std::string& code)
{
    std::string wanted = ShortRoomCode(code);

    for (size_t i = 0; i < g_pinnedRooms.size(); ++i)
    {
        if (ShortRoomCode(g_pinnedRooms[i].code) == wanted)
            return static_cast<int>(i);
    }

    return -1;
}


void SavePinnedRooms()
{
    AppSettings& settings = ReceiverSettings();

    for (size_t i = 0; i < MAX_PINNED_ROOMS; ++i)
    {
        std::wstring key = L"SalaFixa" + std::to_wstring(i);

        if (i < g_pinnedRooms.size())
        {
            // codigo|nome (o nome sem "|").
            std::string title = g_pinnedRooms[i].title;

            for (char& c : title)
            {
                if (c == '|') c = '/';
            }

            settings.SetString(
                key.c_str(),
                Utf8ToWide(g_pinnedRooms[i].code + "|" + title));
        }
        else
        {
            settings.SetString(key.c_str(), L"");
        }
    }
}


void LoadPinnedRooms()
{
    g_pinnedRooms.clear();

    AppSettings& settings = ReceiverSettings();

    for (size_t i = 0; i < MAX_PINNED_ROOMS; ++i)
    {
        std::wstring key = L"SalaFixa" + std::to_wstring(i);

        std::string line = WideToUtf8(settings.GetString(key.c_str(), L""));

        size_t bar = line.find('|');

        if (bar == std::string::npos || bar == 0)
            continue;

        RecentRoom room;

        room.code = line.substr(0, bar);
        room.title = line.substr(bar + 1);

        g_pinnedRooms.push_back(room);
    }
}


// Fixa (ou atualiza o nome de) uma sala. false = lista cheia.
bool PinRoom(
    const std::string& code,
    const std::string& title)
{
    if (code.empty())
        return false;

    int index = FindPinnedRoom(code);

    if (index >= 0)
    {
        g_pinnedRooms[index].code = code;
        g_pinnedRooms[index].title = title;
    }
    else
    {
        if (g_pinnedRooms.size() >= MAX_PINNED_ROOMS)
            return false;

        RecentRoom room;

        room.code = code;
        room.title = title;

        g_pinnedRooms.push_back(room);
    }

    SavePinnedRooms();

    return true;
}


void UnpinRoom(
    const std::string& code)
{
    int index = FindPinnedRoom(code);

    if (index < 0)
        return;

    g_pinnedRooms.erase(g_pinnedRooms.begin() + index);

    SavePinnedRooms();
}


// Recentes que nao estao fixas (as que aparecem em "Salas
// recentes"), em indices de g_recentRooms.
std::vector<size_t> VisibleRecentRooms()
{
    std::vector<size_t> visible;

    for (size_t i = 0; i < g_recentRooms.size(); ++i)
    {
        if (FindPinnedRoom(g_recentRooms[i].code) < 0)
            visible.push_back(i);
    }

    return visible;
}


// Nome conhecido de uma sala (pra recriar com o mesmo nome).
std::string KnownRoomTitle(
    const std::string& code)
{
    int index = FindPinnedRoom(code);

    if (index >= 0)
        return g_pinnedRooms[index].title;

    std::string wanted = ShortRoomCode(code);

    for (const RecentRoom& room : g_recentRooms)
    {
        if (ShortRoomCode(room.code) == wanted)
            return room.title;
    }

    return std::string();
}


// "agora há pouco", "há 3 h", "ontem", "há 5 dias".
std::string TimeAgo(
    long long when)
{
    long long seconds = static_cast<long long>(time(nullptr)) - when;

    if (seconds < 3600)
        return "agora há pouco";

    if (seconds < 86400)
        return "há " + std::to_string(seconds / 3600) + " h";

    if (seconds < 2 * 86400)
        return "ontem";

    return "há " + std::to_string(seconds / 86400) + " dias";
}


// Nome salvo; na primeira vez, o usuario do Windows.
void LoadName()
{
    std::wstring name =
        ReceiverSettings().GetString(L"Nome", L"");

    g_needProfile = name.empty();

    LoadRecentRooms();

    LoadPinnedRooms();

    if (name.empty())
    {
        wchar_t user[128]{};

        DWORD size = 128;

        if (GetUserNameW(user, &size))
        {
            name = user;
        }
    }

    std::string utf8 =
        WideToUtf8(name);

    strncpy_s(
        g_nameInput,
        utf8.c_str(),
        _TRUNCATE);
}


std::string CurrentName()
{
    std::string name = g_nameInput;

    size_t first = name.find_first_not_of(" \t");

    size_t last = name.find_last_not_of(" \t");

    name =
        first == std::string::npos
        ? std::string()
        : name.substr(first, last - first + 1);

    return name.empty() ? std::string("Sem nome") : name;
}


void SaveName()
{
    ReceiverSettings().SetString(
        L"Nome",
        Utf8ToWide(CurrentName()));
}


// A sala tentada nao existe mais (tira das recentes) e o
// codigo tentado.
std::atomic<bool> g_homeRoomGone{ false };
std::string g_homeAttemptCode;


void HomeWorker(
    bool create,
    std::string code,
    std::string name,
    std::string title)
{
    std::string error;

    if (create)
    {
        {
            std::lock_guard<std::mutex> lock(g_uiMutex);

            g_homeStatus = "Criando a sala";
        }

        if (g_room.Create(name, title, error))
        {
            g_homeResult = HomeResult::Room;
        }
        else
        {
            std::cout
                << "Sala: nao deu pra criar: "
                << error
                << "\n";

            std::lock_guard<std::mutex> lock(g_uiMutex);

            g_homeWorkerError =
                error.find("desatualizado") != std::string::npos
                ? "O servidor da sala está desatualizado (sem "
                  "criptografia de ponta a ponta). Atualize o "
                  "servidor e tente de novo."
                : "Não foi possível criar a sala. Verifique sua "
                  "internet e tente de novo.";

            g_homeResult = HomeResult::Error;
        }

        g_homeBusy = false;

        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_homeStatus = "Procurando o código";
    }

    RoomJoinResult result =
        g_room.Join(code, name, title, error);

    switch (result)
    {
    case RoomJoinResult::Joined:
        g_homeResult = HomeResult::Room;
        break;

    case RoomJoinResult::NotFound:
    {
        std::string roomCode;
        std::string secret;

        ParseRoomInvite(code, roomCode, secret);

        std::lock_guard<std::mutex> lock(g_uiMutex);

        if (!secret.empty())
        {
            // Codigo completo de sala, mas a sala nao existe
            // mais (fecha quando todos saem).
            // (So acontece com servidor antigo, que nao recria
            // salas vazias.)
            g_homeWorkerError =
                "Sala não encontrada. Este servidor não reabre "
                "salas vazias - peça um código novo.";

            g_homeRoomGone = true;

            g_homeResult = HomeResult::Error;
            break;
        }

        // Nao e sala: pode ser o codigo de quem transmite sem
        // sala (ou de uma versao sem salas).
        g_homeSessionCode = roomCode.empty() ? code : roomCode;

        g_homeResult = HomeResult::Session;
        break;
    }

    case RoomJoinResult::NeedsKey:
    {
        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_homeWorkerError =
            "Código incompleto. Peça o código inteiro da sala, com "
            "a parte depois do traço (ex.: RWRSAP-K7F9QM2X).";

        g_homeResult = HomeResult::Error;
        break;
    }

    case RoomJoinResult::Moved:
    {
        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_homeWorkerError =
            "Esse link foi trocado por um novo. Peça o link novo "
            "para alguém da sala.";

        g_homeResult = HomeResult::Error;
        break;
    }

    case RoomJoinResult::WrongKey:
    {
        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_homeWorkerError =
            "A parte do código depois do traço não confere. "
            "Confira se foi digitada certinho.";

        g_homeResult = HomeResult::Error;
        break;
    }

    case RoomJoinResult::Full:
    {
        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_homeWorkerError =
            "Essa sala está cheia (10 pessoas).";

        g_homeResult = HomeResult::Error;
        break;
    }

    default:
    {
        std::cout
            << "Sala: nao deu pra entrar: "
            << error
            << "\n";

        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_homeWorkerError =
            "Não foi possível falar com o servidor. Verifique "
            "sua internet e tente de novo.";

        g_homeResult = HomeResult::Error;
        break;
    }
    }

    g_homeBusy = false;
}


void StartHomeWorker(
    bool create,
    const std::string& code)
{
    if (g_homeBusy.exchange(true))
        return;

    if (g_homeThread.joinable())
    {
        g_homeThread.join();
    }

    g_homeError.clear();

    g_homeResult = HomeResult::None;

    g_homeRoomGone = false;
    g_homeAttemptCode = code;

    SaveName();

    g_homeThread =
        std::thread(
            HomeWorker,
            create,
            code,
            CurrentName(),
            create
            ? std::string(g_roomTitleInput)
            : KnownRoomTitle(code));
}


// ------------------------------------------------------------
// Entrar / sair da sala
// ------------------------------------------------------------

// ------------------------------------------------------------
// Indicador "falando"
// ------------------------------------------------------------
//
// O nivel da voz sobe e desce a cada silaba; ligado direto nele
// o anel pisca. Entao:
//   - dois limites: acende acima de um, so apaga abaixo de outro
//     (bem menor);
//   - segura aceso 300 ms depois da ultima silaba (uma frase
//     inteira fica acesa);
//   - o anel acende rapido (~80 ms) e some devagar (~250 ms).
// ------------------------------------------------------------


std::map<std::string, SpeakIndicator> g_speak;


void UpdateSpeakIndicator(
    const std::string& id,
    bool aboveOn,
    bool aboveKeep,
    float dt)
{
    SpeakIndicator& s = g_speak[id];

    ULONGLONG now = GetTickCount64();

    if (s.on ? aboveKeep : aboveOn)
    {
        s.lastActive = now;
    }

    s.on =
        s.lastActive != 0 &&
        now - s.lastActive < SPEAK_HOLD_MS;

    float target = s.on ? 1.0f : 0.0f;

    float step = dt / (s.on ? 0.08f : 0.25f);

    float diff = target - s.amount;

    s.amount +=
        diff > step ? step : (diff < -step ? -step : diff);

    s.seen = true;
}


// Uma vez por frame: atualiza todo mundo da sala.
void UpdateSpeakIndicators(
    const RoomState& state,
    float dt)
{
    for (auto& entry : g_speak)
    {
        entry.second.seen = false;
    }

    std::string myId = g_room.GetMemberId();

    bool joined = g_voice.IsJoined();

    for (const RoomMember& member : state.members)
    {
        if (!joined)
        {
            UpdateSpeakIndicator(member.id, false, false, dt);
            continue;
        }

        if (member.id == myId)
        {
            bool sending = g_voice.IsTransmitting();

            float level = g_voice.MicLevel();

            // Com a reducao de ruido, a deteccao de voz dela
            // (teclado e tosse nao acendem o anel).
            float vad = g_voice.VoiceActivity();

            bool aboveOn =
                sending &&
                (vad >= 0.0f ? vad > 0.7f && level > 0.008f
                             : level > 0.03f);

            bool aboveKeep =
                sending &&
                (vad >= 0.0f ? vad > 0.35f : level > 0.012f);

            UpdateSpeakIndicator(member.id, aboveOn, aboveKeep, dt);
        }
        else
        {
            float level =
                member.voiceSession.empty()
                ? 0.0f
                : g_voice.PeerLevel(member.id);

            UpdateSpeakIndicator(
                member.id, level > 0.03f, level > 0.012f, dt);
        }
    }

    // Quem saiu da sala.
    for (auto it = g_speak.begin(); it != g_speak.end();)
    {
        it = it->second.seen ? std::next(it) : g_speak.erase(it);
    }
}


bool SpeakingNow(
    const std::string& id)
{
    auto found = g_speak.find(id);

    return found != g_speak.end() && found->second.on;
}


float SpeakAmount(
    const std::string& id)
{
    auto found = g_speak.find(id);

    return found == g_speak.end() ? 0.0f : found->second.amount;
}


// Situacao de alguem na voz (pra lista e o painel de pessoas).
MemberVoice MemberVoiceState(
    const RoomMember& member,
    bool isMe)
{
    if (isMe)
    {
        if (!g_voice.IsJoined())
            return MemberVoice::Out;

        if (g_voice.IsMuted())
            return MemberVoice::Muted;

        return SpeakingNow(member.id) ? MemberVoice::Speaking : MemberVoice::In;
    }

    if (member.voiceSession.empty())
        return MemberVoice::Out;

    if (!g_voice.IsJoined())
        return MemberVoice::In;

    if (!g_voice.IsConnected(member.id))
        return MemberVoice::Connecting;

    if (g_voice.IsPeerMuted(member.id))
        return MemberVoice::Muted;

    return SpeakingNow(member.id) ? MemberVoice::Speaking : MemberVoice::In;
}


// Sons da voz: microfone ligado/mudo (inclusive pelo atalho no
// jogo), eu entrei/sai, outra pessoa entrou/saiu da voz.
void UpdateVoiceSounds(
    const RoomState& state)
{
    static bool wasJoined = false;
    static bool wasMuted = false;
    static std::set<std::string> inVoice;

    bool joined = g_voice.IsJoined();
    bool muted = g_voice.IsMuted();

    std::string myId = g_room.GetMemberId();

    std::set<std::string> now;

    for (const RoomMember& member : state.members)
    {
        if (member.id != myId && !member.voiceSession.empty())
        {
            now.insert(member.id);
        }
    }

    if (joined && !wasJoined)
    {
        g_sounds.Play(UiSound::VoiceJoin);
    }
    else if (!joined && wasJoined)
    {
        g_sounds.Play(UiSound::VoiceLeave);
    }
    else if (joined)
    {
        if (muted != wasMuted)
        {
            g_sounds.Play(muted ? UiSound::MicOff : UiSound::MicOn);
        }

        // Lista vazia = resposta da sala ainda nao chegou.
        if (!state.members.empty())
        {
            bool someoneJoined = false;
            bool someoneLeft = false;

            for (const std::string& id : now)
                someoneJoined |= inVoice.count(id) == 0;

            for (const std::string& id : inVoice)
                someoneLeft |= now.count(id) == 0;

            if (someoneJoined)
                g_sounds.Play(UiSound::VoiceJoin);
            else if (someoneLeft)
                g_sounds.Play(UiSound::VoiceLeave);
        }
    }

    if (!state.members.empty() || !joined)
    {
        inVoice = now;
    }

    wasJoined = joined;
    wasMuted = muted;
}


// Barra de titulo da janela (a do Windows) acompanhando o tema
// do programa. Windows 10 (2004+) e 11; nos antigos nao faz nada.
void ApplyTitleBarTheme(
    bool light)
{
    if (!g_hwnd)
        return;

    BOOL dark = light ? FALSE : TRUE;

    // DWMWA_USE_IMMERSIVE_DARK_MODE (20; no SDK antigo nao tem o
    // nome)
    DwmSetWindowAttribute(g_hwnd, 20, &dark, sizeof(dark));

    // Redesenha a moldura agora (senao so muda ao trocar de
    // janela).
    SetWindowPos(
        g_hwnd, nullptr, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
        SWP_FRAMECHANGED);
}


// "Escolher imagem...": o seletor de arquivos do Windows roda
// numa thread propria (ele precisa de COM "STA", e a janela do
// programa continua desenhando enquanto ele esta aberto).
std::future<std::wstring> g_avatarDialog;


void ChooseAvatar()
{
    if (g_avatarDialog.valid())
        return; // ja aberto

    g_avatarDialog =
        std::async(
            std::launch::async,
            []()
            {
                HRESULT com =
                    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

                wchar_t path[MAX_PATH]{};

                OPENFILENAMEW dialog{};

                dialog.lStructSize = sizeof(dialog);
                dialog.hwndOwner = nullptr;
                dialog.lpstrFilter =
                    L"Imagens (JPG, PNG, BMP, GIF)\0*.jpg;*.jpeg;*.png;*.bmp;*.gif\0"
                    L"Todos os arquivos\0*.*\0";
                dialog.lpstrFile = path;
                dialog.nMaxFile = MAX_PATH;
                dialog.lpstrTitle = L"Escolher sua foto";
                dialog.Flags =
                    OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

                std::wstring chosen;

                if (GetOpenFileNameW(&dialog))
                {
                    chosen = path;
                }

                if (SUCCEEDED(com))
                {
                    CoUninitialize();
                }

                return chosen;
            });
}


// A cada frame: o seletor fechou? Recorta, reduz pra 96x96,
// salva e envia.
void PollAvatarDialog()
{
    if (!g_avatarDialog.valid() ||
        g_avatarDialog.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
    {
        return;
    }

    std::wstring path = g_avatarDialog.get();

    if (path.empty())
        return; // cancelou

    std::vector<uint8_t> pixels;

    std::vector<uint8_t> jpeg;

    if (!ImageLoadSquareFile(path.c_str(), 96, pixels) ||
        !ImageEncodeJpeg(pixels.data(), 96, 96, 0.85f, jpeg) ||
        jpeg.size() > 11000)
    {
        g_avatarError =
            "Não foi possível abrir essa imagem. Tente outra (JPG ou PNG).";

        return;
    }

    g_avatarError.clear();

    g_myAvatarJpeg = jpeg;
    g_myAvatarSerial++;

    std::wstring file = ReceiverSettings().SiblingPath(L"foto.jpg");

    FILE* out = nullptr;

    if (!file.empty() &&
        _wfopen_s(&out, file.c_str(), L"wb") == 0 && out)
    {
        fwrite(jpeg.data(), 1, jpeg.size(), out);

        fclose(out);
    }

    g_room.SetAvatar(g_myAvatarJpeg);
}


void OpenSettings(
    int tab)
{
    g_settingsOpen = true;

    g_settingsOpenTab = tab;

    // Listas de microfone/saida atualizadas (em segundo plano).
    RequestDeviceLists();
}


void CloseSettings()
{
    g_keyCapture.Cancel();

    g_captureRow = -1;

    g_settingsOpen = false;

    g_micTestOn = false;
}


// Engrenagem: abre; clicar de novo com a janela aberta fecha.
void ToggleSettings(
    int tab)
{
    if (g_settingsOpen)
        CloseSettings();
    else
        OpenSettings(tab);
}


// Entrar na voz (botao na sala ou no painel de pessoas).
void StartVoice()
{
    ApplyVoiceShortcuts();

    g_voice.SetMicrophone(g_voiceMicrophone);

    g_voice.SetSpeaker(g_voiceSpeaker);

    g_voice.SetNoiseSuppression(g_noiseSuppression);

    g_voice.SetNoiseStrength(g_noiseStrength);

    RequestDeviceLists();

    g_voice.Join();
}


// ------------------------------------------------------------
// Previas de quem transmite (lista "Transmitindo agora")
// ------------------------------------------------------------
//
// A RoomClient baixa os JPEGs; aqui viram texturas (so a thread
// da janela mexe neste mapa).
// ------------------------------------------------------------


std::map<std::string, RoomThumbTexture> g_roomThumbs;


// Textura da previa de memberId (atualiza se mudou). nullptr =
// sem previa.
// JPEG -> textura (nullptr se nao der).
ComPtr<ID3D11ShaderResourceView> TextureFromJpeg(
    const std::vector<uint8_t>& jpeg,
    int& outWidth,
    int& outHeight)
{
    std::vector<uint8_t> pixels;

    outWidth = 0;
    outHeight = 0;

    if (!g_rendererDevice ||
        jpeg.empty() ||
        !ImageDecodeToBgra(
            jpeg.data(), jpeg.size(), pixels, outWidth, outHeight))
    {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC desc{};

    desc.Width = static_cast<UINT>(outWidth);
    desc.Height = static_cast<UINT>(outHeight);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA data{};

    data.pSysMem = pixels.data();
    data.SysMemPitch = static_cast<UINT>(outWidth) * 4;

    ComPtr<ID3D11Texture2D> texture;

    ComPtr<ID3D11ShaderResourceView> view;

    if (FAILED(g_rendererDevice->CreateTexture2D(&desc, &data, &texture)) ||
        FAILED(g_rendererDevice->CreateShaderResourceView(
            texture.Get(), nullptr, &view)))
    {
        return nullptr;
    }

    return view;
}


// Textura da previa de memberId (atualiza se mudou). nullptr =
// sem previa.
const RoomThumbTexture* RoomThumbnail(
    const std::string& memberId)
{
    std::string version = g_room.ThumbnailVersion(memberId);

    if (version.empty())
    {
        g_roomThumbs.erase(memberId);

        return nullptr;
    }

    RoomThumbTexture& entry = g_roomThumbs[memberId];

    if (entry.version != version)
    {
        // Marca a versao mesmo se falhar (nao tenta de novo a
        // cada frame a mesma imagem quebrada).
        entry.version = version;

        std::vector<uint8_t> jpeg;

        if (g_room.GetThumbnail(memberId, version, jpeg))
        {
            entry.view = TextureFromJpeg(jpeg, entry.width, entry.height);
        }
    }

    return entry.view ? &entry : nullptr;
}


// Fotos de perfil das pessoas da sala (mesmo esquema).
std::map<std::string, RoomThumbTexture> g_avatarTextures;


void* MemberAvatar(
    const std::string& memberId)
{
    std::string version = g_room.AvatarVersion(memberId);

    if (version.empty())
    {
        g_avatarTextures.erase(memberId);

        return nullptr;
    }

    RoomThumbTexture& entry = g_avatarTextures[memberId];

    if (entry.version != version)
    {
        entry.version = version;

        std::vector<uint8_t> jpeg;

        entry.view = nullptr;

        if (g_room.GetAvatar(memberId, version, jpeg))
        {
            entry.view = TextureFromJpeg(jpeg, entry.width, entry.height);
        }
    }

    return entry.view.Get();
}


// A propria foto (configuracoes), refeita quando muda.
ComPtr<ID3D11ShaderResourceView> g_myAvatarTexture;

size_t g_myAvatarTextureFor = 0;


void* MyAvatarTexture()
{
    if (g_myAvatarSerial != g_myAvatarTextureFor)
    {
        g_myAvatarTextureFor = g_myAvatarSerial;

        int width = 0;
        int height = 0;

        g_myAvatarTexture = TextureFromJpeg(g_myAvatarJpeg, width, height);
    }

    return g_myAvatarTexture.Get();
}


void EnterRoom()
{
    // Previa da propria transmissao (thread da sala).
    g_room.SetThumbnailSource(
        []() { return sender::RoomPreviewEnabled(); },
        [](std::vector<uint8_t>& jpeg)
        {
            return sender::CaptureRoomThumbnail(jpeg);
        });

    g_room.Start();

    g_sounds.Start(g_voiceSpeaker);

    g_haveRoomBaseline = false;
    g_previousRoomState = RoomState{};

    g_roomLinkChanges = g_room.LinkChanges();
    g_roomLinkCode = RoomShareCode();
    g_newLinkMine = false;

    g_chatSeenTotal = 0;
    g_chatToastedTotal = 0;
    g_chatBaselineDone = false;
    g_videoChatOpen = false;
    g_chatInput[0] = '\0';

    sender::SetRoomMode(true);

    g_roomView = RoomView::Lobby;

    g_roomNotice.clear();
    g_roomError.clear();

    g_watchSessionCode.clear();
    g_watchName.clear();

    g_appMode = AppMode::Room;
}


// message: aviso pra tela inicial (vazio = nenhum).
void LeaveRoom(
    const std::string& message)
{
    // Proximas salas: o servidor das configuracoes.
    SignalingSetRoomUrl(std::string());

    ViewerDisconnect();

    g_watchSessionCode.clear();
    g_watchName.clear();

    sender::StopSharing();

    sender::SetRoomMode(false);

    g_voice.Leave();

    g_sounds.Stop();

    g_room.Leave();

    // O recado e por sala.
    g_myNote.clear();

    g_roomThumbs.clear();

    g_avatarTextures.clear();

    g_homeError = message;

    g_appMode = AppMode::Home;
}


// "Assistir" numa pessoa da lista.
void RoomWatch(
    const RoomPresenter& presenter)
{
    if (presenter.sessionCode == g_watchSessionCode &&
        g_uiState == UiState::Connected)
    {
        g_roomView = RoomView::Watch;

        return;
    }

    // Conexao anterior ainda sendo montada: o botao fica
    // desabilitado ate ela terminar (ver RoomScreenModel).
    if (g_connectBusy)
        return;

    ViewerDisconnect();

    g_watchSessionCode = presenter.sessionCode;
    g_watchName = presenter.name;
    g_watchAutoShow = true;

    g_lastWatchTarget = presenter.sessionCode;
    g_reconnectAttempts = 0;

    g_roomNotice.clear();
    g_roomError.clear();

    strncpy_s(
        g_uiInput,
        presenter.sessionCode.c_str(),
        _TRUNCATE);

    std::cout
        << "Sala: assistindo "
        << presenter.name
        << " (sessao "
        << presenter.sessionCode
        << ")\n";

    StartConnect();
}


// "Voltar para a sala" assistindo alguem: para de assistir
// (libera a internet e a vaga de quem transmite).
void RoomStopWatching()
{
    ViewerDisconnect();

    g_watchSessionCode.clear();
    g_watchName.clear();

    g_watchAutoShow = false;

    g_roomView = RoomView::Lobby;
}


void OpenRoomShare()
{
    std::string error;

    if (!sender::Open(
            g_hwnd,
            g_rendererDevice.Get(),
            g_rendererContext.Get(),
            error))
    {
        g_roomError = error;

        return;
    }

    g_roomView = RoomView::Share;
}


// ------------------------------------------------------------
// RoomSync - a cada frame, na sala
// ------------------------------------------------------------
//
// Publica/retira a transmissao desta pessoa, acompanha a
// conexao com quem esta sendo assistido e percebe quando essa
// pessoa parou de transmitir ou a sala acabou.
// ------------------------------------------------------------

void PublishMyStatus(
    const RoomState& state);

void UpdateVoiceRelays(
    const RoomState& state);

void RoomSync(
    const RoomState& state)
{
    std::string code;
    std::string token;
    std::string label;

    if (sender::GetPublishInfo(code, token, label))
    {
        g_room.SetPresenting(code, token, label);
    }
    else
    {
        g_room.SetPresenting("", "", "");
    }

    // Canal de voz: publica a sessao de voz desta pessoa e
    // conecta/desconecta de quem entrou/saiu da voz.
    {
        std::string voiceCode;
        std::string voiceToken;

        if (g_voice.GetPublishInfo(voiceCode, voiceToken))
        {
            g_room.SetVoice(voiceCode, voiceToken);
        }
        else
        {
            g_room.SetVoice("", "");
        }
    }

    if (g_room.IsLost())
    {
        LeaveRoom(
            "A sala foi encerrada (ou o servidor reiniciou). "
            "Crie outra ou entre de novo pelo código.");

        return;
    }

    // Link novo (gerado aqui ou por outra pessoa): a sala fixa
    // e as recentes passam pro codigo novo - o antigo nao vale
    // mais.
    if (g_room.LinkChanges() != g_roomLinkChanges)
    {
        g_roomLinkChanges = g_room.LinkChanges();

        std::string newCode = RoomShareCode();

        int pinned = FindPinnedRoom(g_roomLinkCode);

        if (pinned >= 0)
        {
            g_pinnedRooms[pinned].code = newCode;

            SavePinnedRooms();
        }

        ForgetRoom(g_roomLinkCode);

        RememberRoom(newCode, state.title);

        g_roomLinkCode = newCode;

        // Todo mundo "entra" de novo: sem avisos de entrou/saiu.
        g_haveRoomBaseline = false;

        AddToast(
            g_newLinkMine
            ? "Link novo gerado. O anterior não funciona mais."
            : "A sala ganhou um link novo. O anterior não funciona mais.");

        g_newLinkMine = false;
    }

    if (g_room.TakeNewLinkFailed())
    {
        AddToast("Não foi possível gerar o link novo. Tente de novo.");

        g_newLinkMine = false;
    }

    g_voice.Sync(state, g_room.GetMemberId());

    // Recado + conexoes da voz pros outros.
    PublishMyStatus(state);

    // Ponte de voz pra quem nao se liga direto.
    UpdateVoiceRelays(state);


    // --------------------------------------------------------
    // Avisos: quem entrou, saiu, comecou a transmitir
    // --------------------------------------------------------

    std::string myId = g_room.GetMemberId();

    if (!g_haveRoomBaseline)
    {
        if (!state.members.empty())
        {
            g_previousRoomState = state;

            g_haveRoomBaseline = true;

            // Ninguem e levado pra transmissao de ninguem:
            // cada um escolhe em "Transmitindo agora".
        }
    }
    else
    {
        auto hasMember =
            [](const RoomState& room, const std::string& id)
            {
                for (const RoomMember& m : room.members)
                    if (m.id == id) return true;
                return false;
            };

        auto hasPresenter =
            [](const RoomState& room, const std::string& session)
            {
                for (const RoomPresenter& p : room.presenters)
                    if (p.sessionCode == session) return true;
                return false;
            };

        // Lista vazia = resposta ainda nao chegou: nada muda.
        if (!state.members.empty())
        {
            for (const RoomMember& member : state.members)
            {
                if (member.id != myId &&
                    !hasMember(g_previousRoomState, member.id))
                {
                    AddToast(member.name + " entrou na sala");
                }
            }

            for (const RoomMember& member : g_previousRoomState.members)
            {
                if (member.id != myId &&
                    !hasMember(state, member.id))
                {
                    AddToast(member.name + " saiu da sala");
                }
            }

            for (const RoomPresenter& presenter : state.presenters)
            {
                if (presenter.memberId == myId)
                    continue;

                if (!hasPresenter(
                        g_previousRoomState,
                        presenter.sessionCode))
                {
                    g_sounds.Play(UiSound::StreamStart);

                    AddToast(
                        presenter.name +
                        " começou a transmitir" +
                        (presenter.label.empty()
                            ? std::string()
                            : ": " + presenter.label));
                }
            }

            g_previousRoomState = state;
        }
    }

    if (g_watchSessionCode.empty())
        return;

    // A conexao falhou (o motivo fica em g_uiError).
    if (!g_connectBusy &&
        !g_watching &&
        g_uiState == UiState::Connect)
    {
        {
            std::lock_guard<std::mutex> lock(g_uiMutex);

            g_roomError =
                g_uiError.empty()
                ? "Não foi possível conectar a " + g_watchName + "."
                : g_uiError;
        }

        g_watchSessionCode.clear();
        g_watchName.clear();

        g_watchAutoShow = false;

        g_roomView = RoomView::Lobby;

        return;
    }

    // Conectou: mostra o video.
    if (g_watchAutoShow &&
        g_uiState == UiState::Connected)
    {
        g_watchAutoShow = false;

        if (g_roomView == RoomView::Lobby)
        {
            g_roomView = RoomView::Watch;
        }
    }

    // A pessoa parou de transmitir (ou saiu da sala).
    bool stillPresenting = false;

    for (const RoomPresenter& presenter : state.presenters)
    {
        if (presenter.sessionCode == g_watchSessionCode)
        {
            stillPresenting = true;

            break;
        }
    }

    if (!stillPresenting &&
        !g_room.IsOffline())
    {
        g_roomNotice =
            g_watchName + " parou de transmitir.";

        RoomStopWatching();
    }
}


// ------------------------------------------------------------
// CheckReconnect - a cada frame
// ------------------------------------------------------------
//
// Assistindo e nada chega de quem transmite (nem video, nem o
// sinal de vida) ha 5 s: a conexao caiu (internet oscilou, o
// roteador esqueceu o caminho...). Reconecta sozinho, ate 3
// vezes seguidas. So vale com quem manda sinal de vida - com
// versoes antigas, tela parada pareceria conexao caida.
// ------------------------------------------------------------

void CheckReconnect()
{
    if (g_uiState != UiState::Connected ||
        g_connectBusy ||
        !g_senderSendsAlive)
    {
        return;
    }

    if (g_streamReceived &&
        g_reconnectAttempts > 0 &&
        GetTickCount64() - g_lastVideoPacketMs.load() < 2000)
    {
        // Voltou a chegar: zera as tentativas.
        g_reconnectAttempts = 0;
    }

    ULONGLONG last = g_lastVideoPacketMs.load();

    if (last == 0 ||
        GetTickCount64() - last < 5000)
    {
        return;
    }

    bool inRoom =
        g_appMode == AppMode::Room &&
        !g_watchSessionCode.empty();

    std::string target =
        inRoom ? g_watchSessionCode : g_lastWatchTarget;

    if (target.empty())
        return;

    if (g_reconnectAttempts >= 3)
    {
        std::cout
            << "Reconexao: desistindo depois de 3 tentativas.\n";

        if (inRoom)
        {
            std::string name = g_watchName;

            RoomStopWatching();

            g_roomError =
                "A conexão com " + name + " caiu e não voltou. "
                "Tente assistir de novo.";
        }

        return;
    }

    g_reconnectAttempts++;

    std::cout
        << "Reconexao: nada chega ha 5 s - tentativa "
        << g_reconnectAttempts
        << ".\n";

    AddToast(
        inRoom
        ? "A conexão com " + g_watchName + " caiu. Reconectando..."
        : std::string("A conexão caiu. Reconectando..."));

    ViewerDisconnect();

    strncpy_s(g_uiInput, target.c_str(), _TRUNCATE);

    if (inRoom)
    {
        // Continua no video: a tela de espera aparece ate a
        // imagem voltar.
        g_watchAutoShow = false;
    }

    StartConnect();
}


// ------------------------------------------------------------
// Chat: mensagens novas
// ------------------------------------------------------------
//
// Monta as linhas pra tela e, se o chat nao estiver na tela,
// transforma as mensagens novas dos outros em avisos.
// ------------------------------------------------------------

std::vector<ChatLine> CollectChat(
    bool chatVisible,
    int& outUnread)
{
    uint64_t total = 0;

    std::vector<RoomChatMessage> messages =
        g_room.GetChat(total);

    if (!g_chatBaselineDone &&
        g_room.HeartbeatCount() > 0)
    {
        g_chatBaselineDone = true;

        g_chatToastedTotal = total;
        g_chatSeenTotal = total;
    }

    // Antes da primeira resposta: ainda nao ha o que avisar.
    if (!g_chatBaselineDone)
    {
        chatVisible = true;
    }

    std::string myId = g_room.GetMemberId();

    std::vector<ChatLine> lines;

    lines.reserve(messages.size());

    for (const RoomChatMessage& message : messages)
    {
        lines.push_back(
            ChatLine{
                message.name,
                message.text,
                message.memberId == myId });
    }

    // Avisos das mensagens novas (so as dos outros).
    if (!chatVisible &&
        total > g_chatToastedTotal)
    {
        uint64_t fresh = total - g_chatToastedTotal;

        size_t first =
            messages.size() > fresh
            ? messages.size() - static_cast<size_t>(fresh)
            : 0;

        bool fromOthers = false;

        for (size_t i = first; i < messages.size(); ++i)
        {
            if (messages[i].memberId != myId)
            {
                AddToast(
                    messages[i].name + ": " + messages[i].text);

                fromOthers = true;
            }
        }

        if (fromOthers)
        {
            g_sounds.Play(UiSound::ChatMessage);
        }
    }

    g_chatToastedTotal = total;

    if (chatVisible)
    {
        g_chatSeenTotal = total;
    }

    // As suas nao contam como "nao lidas".
    int unread = 0;

    if (total > g_chatSeenTotal)
    {
        uint64_t fresh = total - g_chatSeenTotal;

        for (size_t i = messages.size();
             i > 0 && fresh > 0;
             --i, --fresh)
        {
            if (messages[i - 1].memberId != myId)
            {
                unread++;
            }
        }
    }

    outUnread = unread;

    return lines;
}


// ------------------------------------------------------------
// Titulo da janela (sempre pela thread da janela)
// ------------------------------------------------------------

void UpdateWindowTitle()
{
    if (!g_hwnd)
        return;

    std::wstring title =
        L"Cola\u00ea " STREAM_APP_VERSION_W;

    if (g_appMode == AppMode::Room)
    {
        // So o endereco da sala (o segredo nao fica a mostra
        // na barra de tarefas).
        std::string code = g_room.GetCode();

        title +=
            L" - sala " +
            Utf8ToWide(code.substr(0, code.find('-')));
    }

    if (g_streamReceived &&
        g_frameWidth > 0)
    {
        wchar_t details[96]{};

        swprintf_s(
            details,
            L" - assistindo %ux%u - %d FPS",
            g_frameWidth,
            g_frameHeight,
            g_fps.load());

        title += details;
    }

    static std::wstring lastTitle;

    if (title != lastTitle)
    {
        lastTitle = title;

        SetWindowTextW(g_hwnd, title.c_str());
    }
}


// ------------------------------------------------------------
// Teste de conexao
// ------------------------------------------------------------
//
// Pergunta o endereco publico a dois servidores STUN pelo mesmo
// socket: a mesma porta nos dois = o roteador aceita ligacoes
// diretas; portas diferentes = NAT simetrico (comum em 4G/5G e
// em algumas operadoras), e a ligacao direta pode falhar com
// algumas pessoas.
// ------------------------------------------------------------

void StartNetworkTest()
{
    if (g_netTestBusy.exchange(true))
        return;

    {
        std::lock_guard<std::mutex> lock(g_uiMutex);

        g_netTestText.clear();
        g_netTestBad = false;
    }

    std::thread([]
    {
        std::string text;
        bool bad = false;

        SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

        StunResult result;

        if (sock != INVALID_SOCKET)
        {
            sockaddr_in local{};

            local.sin_family = AF_INET;
            local.sin_addr.s_addr = htonl(INADDR_ANY);

            if (bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0)
            {
                result = StunDiscover(sock);
            }

            closesocket(sock);
        }

        if (!result.ok)
        {
            text =
                "Sem resposta. A rede parece bloquear o tipo de "
                "conexão que o Colaê usa (UDP) - comum em redes de "
                "empresa ou faculdade. A voz e a tela não vão "
                "conectar daqui.";
            bad = true;
        }
        else if (result.symmetric)
        {
            text =
                "Difícil. Sua rede (ou a operadora) troca a porta a "
                "cada destino. A ligação direta pode falhar com "
                "algumas pessoas, principalmente se a rede delas "
                "também for assim. Se der, use outra rede (ex.: "
                "Wi-Fi em vez do 4G).";
            bad = true;
        }
        else if (result.answers < 2)
        {
            text =
                "Não deu para medir direito (só um servidor de "
                "teste respondeu). Tente de novo daqui a pouco.";
        }
        else
        {
            text =
                "Boa. Sua rede aceita ligações diretas. Se alguém "
                "não conecta com você, o problema deve estar do "
                "lado da outra pessoa - peça para ela fazer este "
                "teste.";
        }

        {
            std::lock_guard<std::mutex> lock(g_uiMutex);

            g_netTestText = text;
            g_netTestBad = bad;
        }

        g_netTestBusy = false;
    }).detach();
}
