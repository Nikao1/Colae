// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "receiver_internal.h"


// ============================================================
// INTERFACE + CONEXAO
// ============================================================
//
// O programa abre direto numa janela com a tela de conexao (o
// console de antes virou arquivo de log). O fluxo:
//
//   Connect     -> usuario digita codigo / cola convite / IP
//   Connecting  -> uma thread resolve o destino e abre a rede
//                  (a interface continua respondendo)
//   Connected   -> threads de video e audio rodando; ate o
//                  primeiro frame chegar, mostra "aguardando"
//
// FfmpegProblem aparece no lugar de tudo se o ffmpeg.exe faltar
// ou estiver quebrado.
// ============================================================


std::atomic<UiState> g_uiState{ UiState::Connect };


// ============================================================
// Modo do programa
// ============================================================
//
// Um programa so (Colae.exe) com dois modos:
//
//   Home   tela inicial: "Assistir" ou "Transmitir"
//   Watch  assistir - o fluxo do antigo stream-receiver (este
//          arquivo)
//   Share  transmitir sem sala - o antigo stream-client, que
//          virou o modulo "sender" (sender.h)
//   Room   numa sala: lista de quem transmite, assistir
//          qualquer um, transmitir tambem (ver RoomView)
//
// A janela, o Direct3D e a interface sao sempre deste arquivo;
// no modo Share, quem desenha as telas e o sender.
// ============================================================


std::atomic<AppMode> g_appMode{ AppMode::Home };

// Aviso na tela inicial (ex.: o modo Transmitir nao conseguiu
// iniciar). So a thread da interface mexe.
std::string g_homeError;

// Protege os textos abaixo (escritos pela thread de conexao,
// lidos pela interface).
std::mutex g_uiMutex;

std::string g_uiError;

std::string g_uiStatus;

std::string g_ffmpegProblem;

// Aviso de versoes diferentes entre quem transmite e este
// receiver (vazio = sem aviso). Protegido por g_uiMutex.
std::string g_versionWarning;

// Campo de texto da tela de conexao (so a thread da interface
// mexe nele).
char g_uiInput[256]{};

// Volume (0.0 a 1.0) e mudo - so a thread da interface mexe;
// aplicados no g_audioPlayback a cada frame.
float g_volume = 1.0f;

bool g_muted = false;

// Canal de voz da sala (ver voice_channel.h).
VoiceChannel g_voice;

// Sons de aviso (ver ui_sounds.h): ligados e volume (0..1),
// salvos; o player roda enquanto esta numa sala.
UiSoundPlayer g_sounds;

bool g_soundsEnabled = true;

float g_soundsVolume = 0.6f;

// Reducao de ruido do microfone (RNNoise), salva.
bool g_noiseSuppression = true;

// Intensidade dela: 0 = leve, 1 = normal, 2 = forte.
int g_noiseStrength = 1;

// Fechar a janela deixa o programa na bandeja (salvo).
bool g_closeToTray = false;

// Ao abrir, entrar sozinho na ultima sala (desligado por padrao).
bool g_openLastRoom = false;

// Marca "este programa esta aberto" (ColaeInstanceN): fechada
// antes de rodar o instalador da atualizacao.
HANDLE g_instanceMarker = nullptr;

// Atualizacoes: procurar sozinho (salvo), proxima procura,
// confirmacao aberta, atualizacao pedida (instala quando o
// download terminar) e a ultima versao ja avisada.
bool g_updateAuto = true;
ULONGLONG g_updateNextCheck = 0;
bool g_updateConfirmOpen = false;
bool g_updateInstallWanted = false;
std::string g_updateNotified;

// Teste do microfone nas configuracoes (fora da voz).
MicTester g_micTester;

bool g_micTestOn = false;

bool g_micTestLoopback = false;

// Tema claro (salvo; aplicado depois que a interface abre).
bool g_lightThemeSetting = false;


// Servidor de sinalizacao (Configuracoes > Geral): campo, e o
// teste em andamento ("Testar").
char g_serverInput[256]{};
std::string g_serverStatus;
bool g_serverStatusOk = false;
std::future<std::pair<bool, std::string>> g_serverTest;

// Painel lateral da sala (Pessoas/Chat) fixado: nao fecha ao
// clicar no video. Salvo.
bool g_sidePinned = false;

// Foto de perfil: JPEG 96x96 (salvo em foto.jpg) e a textura
// pra mostrar nas configuracoes. Erro ao escolher (vazio = ok).
std::vector<uint8_t> g_myAvatarJpeg;

// Sobe a cada troca da foto (a textura e refeita).
size_t g_myAvatarSerial = 1;

std::string g_avatarError;

// Atalhos (tecla virtual por atalho, 0 = nenhum; salvos - ver
// shortcuts.h). Tela de atalhos aberta + linha esperando tecla.
int g_shortcutKeys[SHORTCUT_COUNT]{};

bool g_settingsOpen = false;

// Aba a mostrar quando as configuracoes abrem (-1 = nenhuma
// escolha; ver SETTINGS_TAB_*).
int g_settingsOpenTab = -1;


// Abre as configuracoes na aba pedida.
void OpenSettings(
    int tab);

KeyCapture g_keyCapture;

int g_captureRow = -1;

// Painel "Pessoas" sobre o video / a transmissao.
bool g_peopleOpen = false;

// Microfone da voz (id do Windows, salvo; vazio = padrao) e a
// lista mostrada na tela (atualizada ao entrar na voz e ao
// abrir a lista - enumerar a cada frame seria caro).
std::wstring g_voiceMicrophone;

std::vector<VoiceCapture::Device> g_microphones;

// Saida da voz (mesmo esquema).
std::wstring g_voiceSpeaker;

std::vector<VoiceCapture::Device> g_speakers;


std::future<DeviceLists> g_deviceLists;


void RequestDeviceLists()
{
    if (g_deviceLists.valid() &&
        g_deviceLists.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
    {
        return; // ja buscando
    }

    g_deviceLists =
        std::async(
            std::launch::async,
            []()
            {
                return DeviceLists(
                    VoiceCapture::ListMicrophones(),
                    VoiceCapture::ListSpeakers());
            });
}


// A cada frame: pega o resultado quando ficar pronto.
void PollDeviceLists()
{
    if (g_deviceLists.valid() &&
        g_deviceLists.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready)
    {
        DeviceLists lists = g_deviceLists.get();

        g_microphones = std::move(lists.first);
        g_speakers = std::move(lists.second);
    }
}

// Exibicao do video (ver StreamOverlayModel).
bool g_fillWindow = false;

bool g_overlayCollapsed = false;

// Tela cheia: guarda como a janela estava pra poder voltar.
bool g_fullscreen = false;

WINDOWPLACEMENT g_windowedPlacement{};


// ============================================================
// Configuracoes salvas (ver app_settings.h)
// ============================================================

AppSettings& ReceiverSettings()
{
    static AppSettings settings(L"receiver.ini");

    return settings;
}


void LoadReceiverSettings()
{
    AppSettings& settings =
        ReceiverSettings();

    int volume =
        settings.GetInt(L"Volume", 100);

    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;

    g_volume =
        static_cast<float>(volume) / 100.0f;

    g_muted =
        settings.GetInt(L"Mudo", 0) != 0;

    g_fillWindow =
        settings.GetInt(L"PreencherJanela", 0) != 0;

    g_overlayCollapsed =
        settings.GetInt(L"PainelFechado", 0) != 0;

    for (int i = 0; i < SHORTCUT_COUNT; ++i)
    {
        const ShortcutDef& def = GetShortcutDef(i);

        int key = settings.GetInt(def.settingsKey, -1);

        g_shortcutKeys[i] =
            key < 0 || key > 255 ? def.defaultKey : key;
    }

    // Versao 0.7 de teste: "segurar para falar" era uma lista.
    if (settings.GetInt(L"AtalhoFalar", -1) < 0)
    {
        static const int oldKeys[] =
            { 0, VK_XBUTTON1, VK_XBUTTON2, VK_RMENU, VK_RCONTROL };

        int old = settings.GetInt(L"VozTecla", 0);

        if (old > 0 && old < 5)
        {
            g_shortcutKeys[SHORTCUT_PUSH_TO_TALK] = oldKeys[old];
        }
    }

    g_voiceMicrophone =
        settings.GetString(L"VozMicrofone", L"");

    g_voiceSpeaker =
        settings.GetString(L"VozSaida", L"");

    g_soundsEnabled = settings.GetInt(L"SonsAviso", 1) != 0;

    int soundsVolume = settings.GetInt(L"SonsVolume", 60);

    g_soundsVolume =
        static_cast<float>(soundsVolume < 0 ? 0 : (soundsVolume > 100 ? 100 : soundsVolume)) / 100.0f;

    g_sounds.SetEnabled(g_soundsEnabled);
    g_sounds.SetVolume(g_soundsVolume);

    g_noiseSuppression = settings.GetInt(L"VozReduzirRuido", 1) != 0;

    g_noiseStrength = settings.GetInt(L"VozReduzirRuidoNivel", 1);

    if (g_noiseStrength < 0 || g_noiseStrength > 2)
        g_noiseStrength = 1;

    g_closeToTray = settings.GetInt(L"FecharParaBandeja", 0) != 0;

    g_openLastRoom = settings.GetInt(L"AbrirUltimaSala", 0) != 0;

    g_updateAuto = settings.GetInt(L"ProcurarAtualizacoes", 1) != 0;

    // Primeira procura logo depois de abrir.
    g_updateNextCheck = GetTickCount64() + 4000;

    g_lightThemeSetting = settings.GetInt(L"TemaClaro", 0) != 0;

    g_sidePinned = settings.GetInt(L"PainelFixo", 0) != 0;

    // Servidor de sinalizacao proprio (vazio = o padrao).
    {
        std::string server = WideToUtf8(settings.GetString(L"Servidor", L""));

        SignalingSetConfiguredUrl(server);

        strncpy_s(g_serverInput, server.c_str(), _TRUNCATE);
    }

    RoomSidePanelSetSavedWidth(
        static_cast<float>(settings.GetInt(L"LarguraPainel", 300)));

    // Foto de perfil salva.
    {
        std::wstring path = settings.SiblingPath(L"foto.jpg");

        FILE* file = nullptr;

        if (!path.empty() &&
            _wfopen_s(&file, path.c_str(), L"rb") == 0 && file)
        {
            uint8_t buffer[16384];

            size_t size = fread(buffer, 1, sizeof(buffer), file);

            fclose(file);

            if (size > 2 && size < sizeof(buffer))
            {
                g_myAvatarJpeg.assign(buffer, buffer + size);
            }
        }
    }
}


void SaveShortcuts()
{
    AppSettings& settings = ReceiverSettings();

    for (int i = 0; i < SHORTCUT_COUNT; ++i)
    {
        settings.SetInt(
            GetShortcutDef(i).settingsKey,
            g_shortcutKeys[i]);
    }
}


// Atalhos globais (lidos na thread do microfone).
void ApplyVoiceShortcuts()
{
    g_voice.SetPushToTalkKey(
        g_shortcutKeys[SHORTCUT_PUSH_TO_TALK]);

    g_voice.SetMuteToggleKey(
        g_shortcutKeys[SHORTCUT_TOGGLE_MIC]);
}


// Nome da tecla de um atalho ("" = nenhum).
std::string ShortcutName(
    int id)
{
    int key = g_shortcutKeys[id];

    return key == 0 ? std::string() : ShortcutKeyName(key);
}


// Atalho local apertado neste frame (janela em foco, fora de
// campos de texto e com a tela de atalhos fechada). Chamar uma
// vez por frame por atalho.
bool LocalShortcut(
    int id)
{
    int key = g_shortcutKeys[id];

    bool pressed = ShortcutPressed(key, g_hwnd);

    return
        pressed &&
        !g_settingsOpen &&
        !ImGui::GetIO().WantTextInput;
}


// Chamada a cada frame: grava so quando algo mudou e ficou
// parado por meio segundo (arrastar o volume nao vira dezenas
// de gravacoes).
void SaveReceiverSettingsIfChanged()
{
    struct Saved
    {
        int volume;
        bool muted;
        bool fill;
        bool collapsed;

        bool operator==(const Saved&) const = default;
    };

    static SaveWhenSettled<Saved> saver;

    if (!saver.ShouldSave({
            static_cast<int>(g_volume * 100.0f + 0.5f),
            g_muted,
            g_fillWindow,
            g_overlayCollapsed }))
    {
        return;
    }

    const Saved& saved = saver.Value();

    AppSettings& settings =
        ReceiverSettings();

    settings.SetInt(L"Volume", saved.volume);
    settings.SetInt(L"Mudo", saved.muted ? 1 : 0);
    settings.SetInt(L"PreencherJanela", saved.fill ? 1 : 0);
    settings.SetInt(L"PainelFechado", saved.collapsed ? 1 : 0);
}


void SaveReceiverWindowPlacement()
{
    if (!g_hwnd)
        return;

    if (g_fullscreen)
    {
        // Em tela cheia, o que vale e como a janela estava
        // antes.
        ReceiverSettings().SaveWindowPlacement(
            g_windowedPlacement);

        return;
    }

    WINDOWPLACEMENT placement{};

    placement.length = sizeof(placement);

    if (GetWindowPlacement(g_hwnd, &placement))
    {
        ReceiverSettings().SaveWindowPlacement(
            placement);
    }
}


// ============================================================
// Bandeja (segundo plano)
//
// Com a opcao ligada, o X da janela so a esconde: o icone fica
// perto do relogio e a voz/sala continuam. Clique no icone
// volta; botao direito > Sair fecha de vez.
// ============================================================

bool g_trayIconShown = false;
bool g_trayBalloonShown = false;
bool g_quitRequested = false;

UINT g_taskbarCreatedMessage = 0;

void TrayFill(
    NOTIFYICONDATAW& data)
{
    data.cbSize = sizeof(data);
    data.hWnd = g_hwnd;
    data.uID = 1;
}

void TrayAdd()
{
    if (g_trayIconShown)
        return;

    NOTIFYICONDATAW data{};

    TrayFill(data);

    data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    data.uCallbackMessage = WM_APP_TRAY;

    data.hIcon = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(1),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));

    wcscpy_s(data.szTip, L"Cola\u00ea");

    // So na primeira vez: um aviso de que ele continua aqui.
    if (!g_trayBalloonShown)
    {
        data.uFlags |= NIF_INFO;
        data.dwInfoFlags = NIIF_USER | NIIF_NOSOUND;

        wcscpy_s(data.szInfoTitle, L"O Cola\u00ea continua aberto");
        wcscpy_s(
            data.szInfo,
            L"Clique no \u00edcone para voltar.");

        g_trayBalloonShown = true;
    }

    g_trayIconShown = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
}

void TrayRemove()
{
    if (!g_trayIconShown)
        return;

    NOTIFYICONDATAW data{};

    TrayFill(data);

    Shell_NotifyIconW(NIM_DELETE, &data);

    g_trayIconShown = false;
}

void HideToTray()
{
    TrayAdd();

    ShowWindow(g_hwnd, SW_HIDE);
}

void RestoreFromTray()
{
    if (!IsWindowVisible(g_hwnd))
        ShowWindow(g_hwnd, SW_SHOW);

    if (IsIconic(g_hwnd))
        ShowWindow(g_hwnd, SW_RESTORE);

    TrayRemove();

    SetForegroundWindow(g_hwnd);
}

void ShowTrayMenu()
{
    HMENU menu = CreatePopupMenu();

    if (!menu)
        return;

    AppendMenuW(menu, MF_STRING, TRAY_MENU_OPEN, L"Abrir");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, TRAY_MENU_QUIT, L"Sair");

    SetMenuDefaultItem(menu, TRAY_MENU_OPEN, FALSE);

    POINT cursor{};

    GetCursorPos(&cursor);

    // (Sem isso o menu nao fecha ao clicar fora.)
    SetForegroundWindow(g_hwnd);

    UINT chosen = TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        cursor.x,
        cursor.y,
        0,
        g_hwnd,
        nullptr);

    DestroyMenu(menu);

    if (chosen == TRAY_MENU_OPEN)
    {
        RestoreFromTray();
    }
    else if (chosen == TRAY_MENU_QUIT)
    {
        g_quitRequested = true;

        DestroyWindow(g_hwnd);
    }
}


// ============================================================
// ToggleFullscreen
// ============================================================
//
// Tela cheia "sem borda": a janela perde a moldura e passa a
// ocupar o monitor inteiro em que esta. E o jeito que players
// de video costumam fazer - alternar e instantaneo e nao muda
// a resolucao do monitor.
// ============================================================

void ToggleFullscreen()
{
    if (!g_hwnd)
        return;

    DWORD style =
        static_cast<DWORD>(
            GetWindowLongW(g_hwnd, GWL_STYLE));

    if (!g_fullscreen)
    {
        MONITORINFO monitor{};

        monitor.cbSize =
            sizeof(monitor);

        g_windowedPlacement.length =
            sizeof(g_windowedPlacement);

        if (!GetWindowPlacement(
                g_hwnd,
                &g_windowedPlacement) ||
            !GetMonitorInfoW(
                MonitorFromWindow(
                    g_hwnd,
                    MONITOR_DEFAULTTOPRIMARY),
                &monitor))
        {
            return;
        }

        SetWindowLongW(
            g_hwnd,
            GWL_STYLE,
            static_cast<LONG>(
                style & ~WS_OVERLAPPEDWINDOW)
        );

        SetWindowPos(
            g_hwnd,
            HWND_TOP,
            monitor.rcMonitor.left,
            monitor.rcMonitor.top,
            monitor.rcMonitor.right - monitor.rcMonitor.left,
            monitor.rcMonitor.bottom - monitor.rcMonitor.top,
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        );

        g_fullscreen = true;
    }
    else
    {
        SetWindowLongW(
            g_hwnd,
            GWL_STYLE,
            static_cast<LONG>(
                style | WS_OVERLAPPEDWINDOW)
        );

        SetWindowPlacement(
            g_hwnd,
            &g_windowedPlacement
        );

        SetWindowPos(
            g_hwnd,
            nullptr,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        );

        g_fullscreen = false;
    }
}

std::atomic<bool> g_connectBusy{ false };

// "Voltar" enquanto a conexao ainda estava sendo montada: a
// thread de conexao desiste ao terminar, em vez de comecar a
// receber.
std::atomic<bool> g_connectCancelled{ false };

// O que foi usado na ultima conexao (codigo, convite ou IP) -
// pra reconexao automatica.
std::string g_lastWatchTarget;

std::thread g_connectThread;

std::thread g_receiverThread;

std::thread g_audioReceiverThread;


void SetUiStatus(
    const std::string& text)
{
    std::lock_guard<std::mutex> lock(
        g_uiMutex
    );

    g_uiStatus =
        text;
}


// Volta tudo que uma tentativa de conexao anterior possa ter
// deixado preenchido, pra uma nova tentativa comecar limpa.
void ResetConnectionState()
{
    g_sessionCode.clear();

    g_inviteMode =
        false;

    g_authenticatedMode =
        false;

    {
        std::lock_guard<std::mutex> lock(
            g_cryptoMutex
        );

        g_haveSessionKey =
            false;
    }

    g_serverIp =
        "127.0.0.1";

    g_serverVideoPort =
        SERVER_UDP_PORT;

    g_serverAudioPort =
        AUDIO_SERVER_UDP_PORT;

    g_serverAltIp.clear();

    g_serverAltVideoPort =
        0;

    g_serverAltAudioPort =
        0;

    g_haveAltAddress =
        false;

    {
        std::lock_guard<std::mutex> lock(
            g_replyMutex
        );

        g_replyPrinted =
            false;

        g_replyText.clear();

        g_myStun[0] =
            StunResult{};

        g_myStun[1] =
            StunResult{};
    }
}


// ============================================================
// ResolveTarget
// ============================================================
//
// Interpreta o que o usuario digitou e descobre pra onde
// conectar:
//
//   - em branco            -> este mesmo computador
//   - convite ("SPH1...")  -> conexao sem servidor
//   - codigo de sessao     -> pergunta ao servidor de sinalizacao
//   - endereco IP          -> conexao direta
// ============================================================

bool ResolveTarget(
    std::string input,
    std::string& outError)
{
    size_t first =
        input.find_first_not_of(" \t\r\n");

    size_t last =
        input.find_last_not_of(" \t\r\n");

    input =
        first == std::string::npos
        ? ""
        : input.substr(first, last - first + 1);


    if (input.empty())
    {
        g_serverIp =
            "127.0.0.1";

        return true;
    }


    // --------------------------------------------------------
    // Convite manual
    // --------------------------------------------------------

    if (LooksLikeHostInvite(input))
    {
        HostInvite invite;

        if (!DecodeHostInvite(input, invite) ||
            !EstablishSessionKey(invite.hostKey))
        {
            outError =
                "Convite incompleto ou alterado. Copie o texto "
                "inteiro de novo.";

            return false;
        }

        g_authenticatedMode =
            true;

        g_inviteMode =
            true;

        std::string localIp =
            FormatIpv4(invite.localIp);

        if (!IsZeroIpv4(invite.publicIp))
        {
            // Caminho principal pela internet, com a rede local
            // como alternativa (o HELLO vai pros dois; segue o
            // que responder).
            g_serverIp =
                FormatIpv4(invite.publicIp);

            g_serverVideoPort =
                invite.publicVideoPort;

            g_serverAudioPort =
                invite.publicAudioPort;

            g_serverAltIp =
                localIp;

            g_serverAltVideoPort =
                invite.localVideoPort;

            g_serverAltAudioPort =
                invite.localAudioPort;
        }
        else
        {
            g_serverIp =
                localIp;

            g_serverVideoPort =
                invite.localVideoPort;

            g_serverAudioPort =
                invite.localAudioPort;
        }

        std::cout
            << "Convite aceito.\n";

        return true;
    }


    // --------------------------------------------------------
    // Codigo de sessao
    // --------------------------------------------------------

    if (LooksLikeSessionCode(input))
    {
        SetUiStatus(
            "Procurando a sessão"
        );

        std::cout
            << "Procurando a sessao "
            << input
            << "...\n";

        SignalingHostInfo host;

        std::string error;

        if (!SignalingJoinSession(
                input,
                host,
                error))
        {
            std::cout
                << "Nao foi possivel entrar na sessao: "
                << error
                << "\n";

            // O detalhe tecnico fica no log; na tela vai uma
            // frase que a pessoa consiga agir em cima.
            if (error.find("sessao nao encontrada") !=
                std::string::npos)
            {
                outError =
                    "Sessão não encontrada. Confira o código - "
                    "ou a transmissão já foi encerrada.";
            }
            else
            {
                outError =
                    "Não foi possível falar com o servidor de "
                    "sessões. Verifique sua internet e tente de "
                    "novo.";
            }

            return false;
        }

        // Chave publica de quem transmite: sem ela nao ha como
        // montar o canal cifrado.
        uint8_t hostPublicKey[CRYPTO_KEY_SIZE];

        if (!CryptoFromHex(
                host.hostKey,
                hostPublicKey,
                CRYPTO_KEY_SIZE) ||
            !EstablishSessionKey(hostPublicKey))
        {
            outError =
                "Quem está transmitindo usa uma versão antiga "
                "do programa, sem criptografia. Peça para "
                "atualizar e tente de novo.";

            return false;
        }

        g_authenticatedMode =
            true;

        g_sessionCode =
            input;

        // Versoes diferentes costumam funcionar, mas sao a
        // primeira suspeita quando algo da errado.
        if (!host.hostVersion.empty() &&
            host.hostVersion != STREAM_APP_VERSION)
        {
            std::cout
                << "AVISO: quem transmite usa a versao "
                << host.hostVersion
                << " (esta e a "
                << STREAM_APP_VERSION
                << ").\n";

            std::lock_guard<std::mutex> lock(
                g_uiMutex
            );

            g_versionWarning =
                "Quem transmite usa a versão " +
                host.hostVersion +
                " e você a " STREAM_APP_VERSION
                ". Se algo der errado, usem a mesma versão.";
        }

        // Mesma rede: IP e portas locais do host. Redes
        // diferentes: IP e portas publicas. O outro caminho
        // fica como alternativa.
        g_serverIp =
            host.sameNetwork
            ? host.localIp
            : host.publicIp;

        g_serverVideoPort =
            host.sameNetwork
            ? host.videoPort
            : host.publicVideoPort;

        g_serverAudioPort =
            host.sameNetwork
            ? host.audioPort
            : host.publicAudioPort;

        g_serverAltIp =
            host.sameNetwork
            ? host.publicIp
            : host.localIp;

        g_serverAltVideoPort =
            host.sameNetwork
            ? host.publicVideoPort
            : host.videoPort;

        g_serverAltAudioPort =
            host.sameNetwork
            ? host.publicAudioPort
            : host.audioPort;

        std::cout
            << "Sessao encontrada ("
            << (host.sameNetwork
                ? "mesma rede"
                : "redes diferentes")
            << ").\n";

        return true;
    }


    // --------------------------------------------------------
    // Endereco IP
    // --------------------------------------------------------

    uint8_t ip[4];

    if (!ParseIpv4(input, ip))
    {
        outError =
            "Isso não parece um código de sessão (6 letras e "
            "números), um convite nem um endereço IP.";

        return false;
    }

    g_serverIp =
        input;

    return true;
}


// ============================================================
// SetupVideoSocket
// ============================================================
//
// Cria o socket UDP de video, descobre o endereco publico dele
// (STUN) e avisa quem transmite, conforme o modo de conexao.
// ============================================================

bool SetupVideoSocket(
    std::string& outError)
{
    g_udpSocket =
        socket(
            AF_INET,
            SOCK_DGRAM,
            IPPROTO_UDP
        );

    if (g_udpSocket == INVALID_SOCKET)
    {
        outError =
            "Falha ao criar o socket de rede (erro " +
            std::to_string(WSAGetLastError()) +
            ").";

        return false;
    }


    int receiveBufferSize =
        UDP_RECEIVE_BUFFER_SIZE;

    setsockopt(
        g_udpSocket,
        SOL_SOCKET,
        SO_RCVBUF,
        reinterpret_cast<const char*>(
            &receiveBufferSize),
        sizeof(receiveBufferSize)
    );


    g_localVideoPort =
        BindUdpWithFallback(
            g_udpSocket,
            UDP_PORT
        );

    if (g_localVideoPort == 0)
    {
        outError =
            "Falha ao abrir a porta de rede (erro " +
            std::to_string(WSAGetLastError()) +
            ").";

        closesocket(g_udpSocket);

        g_udpSocket =
            INVALID_SOCKET;

        return false;
    }

    std::cout
        << "UDP receiver na porta "
        << g_localVideoPort
        << "\n";


    if (!MakeEndpoint(
            g_serverIp,
            g_serverVideoPort,
            g_serverAddress))
    {
        outError =
            "Endereço de quem transmite inválido: " +
            g_serverIp +
            ".";

        closesocket(g_udpSocket);

        g_udpSocket =
            INVALID_SOCKET;

        return false;
    }

    g_haveAltAddress =
        !g_serverAltIp.empty() &&
        MakeEndpoint(
            g_serverAltIp,
            g_serverAltVideoPort,
            g_serverAltAddress) &&
        !SameEndpoint(
            g_serverAltAddress,
            g_serverAddress);


    // Hole punching (sessao por codigo ou convite manual).
    AnnounceToSession(
        g_udpSocket,
        false
    );

    std::cout
        << "Servidor configurado: "
        << g_serverIp
        << ":"
        << g_serverVideoPort
        << "\n";

    return true;
}


// ============================================================
// ConnectWorker / StartConnect
// ============================================================
//
// A conexao roda numa thread propria porque pode demorar (o
// servidor de sinalizacao gratuito leva ate ~1 minuto pra
// "acordar"; o STUN, alguns segundos). A interface segue viva
// e mostra o andamento.
// ============================================================

void ConnectWorker(
    std::string input)
{
    ResetConnectionState();

    {
        std::lock_guard<std::mutex> lock(
            g_uiMutex
        );

        g_versionWarning.clear();
    }

    std::string error;

    bool ok =
        ResolveTarget(input, error);

    if (ok)
    {
        SetUiStatus(
            "Preparando a conexão"
        );

        ok =
            SetupVideoSocket(error);
    }

    if (!ok)
    {
        {
            std::lock_guard<std::mutex> lock(
                g_uiMutex
            );

            g_uiError =
                error;
        }

        g_uiState =
            UiState::Connect;

        g_connectBusy =
            false;

        return;
    }

    if (g_connectCancelled)
    {
        // Desistiram no meio (voltaram pra sala): nao comeca.
        closesocket(g_udpSocket);

        g_udpSocket =
            INVALID_SOCKET;

        g_uiState =
            UiState::Connect;

        g_connectBusy =
            false;

        return;
    }

    g_watching =
        true;

    g_receiverThread =
        std::thread(ReceiverThread);

    g_audioReceiverThread =
        std::thread(AudioReceiverThread);

    g_uiState =
        UiState::Connected;

    g_connectBusy =
        false;
}


void StartConnect()
{
    if (g_connectBusy.exchange(true))
        return;

    g_connectCancelled =
        false;

    g_lastWatchTarget =
        std::string(g_uiInput);

    // A tentativa anterior (se houve) ja terminou - so falta
    // recolher a thread.
    if (g_connectThread.joinable())
    {
        g_connectThread.join();
    }

    {
        std::lock_guard<std::mutex> lock(
            g_uiMutex
        );

        g_uiError.clear();

        g_uiStatus =
            "Conectando";
    }

    g_uiState =
        UiState::Connecting;

    g_connectThread =
        std::thread(
            ConnectWorker,
            std::string(g_uiInput)
        );
}


// ============================================================
// ViewerDisconnect
// ============================================================
//
// Encerra so a conexao do modo Assistir (o programa continua):
// para as threads de video e audio (que avisam quem transmite
// que saimos), fecha o socket, para o decoder e zera tudo, pra
// uma nova conexao comecar limpa. Chamar pela thread da janela.
//
// Se a conexao ainda esta sendo montada, so marca pra ela
// desistir ao terminar.
// ============================================================

void ViewerDisconnect()
{
    if (g_connectBusy)
    {
        g_connectCancelled = true;

        return;
    }

    if (g_connectThread.joinable())
    {
        g_connectThread.join();
    }

    bool wasWatching =
        g_watching.exchange(false);

    // As threads acordam em ate 200 ms (select) e saem.
    if (g_receiverThread.joinable())
    {
        g_receiverThread.join();
    }

    if (g_audioReceiverThread.joinable())
    {
        g_audioReceiverThread.join();
    }

    g_decoder.Stop();

    if (g_udpSocket != INVALID_SOCKET)
    {
        closesocket(g_udpSocket);

        g_udpSocket =
            INVALID_SOCKET;
    }


    // --------------------------------------------------------
    // Estado do video
    // --------------------------------------------------------

    {
        std::lock_guard<std::mutex> lock(
            g_frameMutex
        );

        g_framePixels.clear();

        g_shownWidth = 0;
        g_shownHeight = 0;

        g_pendingVideoFrames.clear();

        g_videoTimestampQueue.clear();
    }

    {
        std::lock_guard<std::mutex> lock(
            g_syncMutex
        );

        g_haveSyncBaseline = false;
    }

    g_streamReceived = false;

    g_senderSendsAlive = false;

    g_lastVideoPacketMs = 0;

    g_hostFullAtMs = 0;

    g_frameWidth = 0;
    g_frameHeight = 0;

    g_haveResolutionFrameId = false;
    g_resolutionFrameId = 0;

    g_reassembler = VideoReassembler();

    SyncReassemblyStats();

    g_statLate = 0;

    g_fps = 0;

    {
        std::lock_guard<std::mutex> lock(
            g_uiMutex
        );

        g_versionWarning.clear();
    }

    g_uiState =
        UiState::Connect;

    if (wasWatching)
    {
        std::cout
            << "\nConexao encerrada (Assistir).\n";
    }
}


// ============================================================
// DrawReceiverUi
// ============================================================
// OpenShareMode
// ============================================================
//
// "Transmitir" na tela inicial. Na primeira vez liga o motor do
// modo (portas UDP, threads - ver sender.h); depois so volta pra
// tela dele.
// ============================================================

void OpenShareMode()
{
    std::string error;

    if (!sender::Open(
            g_hwnd,
            g_rendererDevice.Get(),
            g_rendererContext.Get(),
            error))
    {
        g_homeError = error;

        g_appMode = AppMode::Home;

        return;
    }

    g_homeError.clear();

    g_appMode = AppMode::Share;
}

// ============================================================
// RenderFrame
// ============================================================
//
// Substitui o antigo WM_PAINT baseado em GDI. Sobe o frame
// atual (g_framePixels) como textura, calcula o fator de
// escala que preserva a proporção (mesmo cálculo de antes,
// agora indo pro shader em vez de pro StretchDIBits), e
// apresenta na tela.
// ============================================================

void RenderFrame()
{
    if (!g_rendererDevice)
    {
        return;
    }


    std::lock_guard<std::mutex> lock(
        g_rendererMutex
    );


    if (!g_renderTargetView)
    {
        return;
    }


    RECT clientRect{};

    GetClientRect(
        g_hwnd,
        &clientRect
    );


    int windowWidth =
        clientRect.right - clientRect.left;

    int windowHeight =
        clientRect.bottom - clientRect.top;


    if (windowWidth <= 0 ||
        windowHeight <= 0)
    {
        return;
    }


    // --------------------------------------------------------
    // Copiar o frame atual
    // --------------------------------------------------------

    uint32_t width =
        0;

    uint32_t height =
        0;

    bool haveFrame =
        false;


    {
        std::lock_guard<std::mutex> frameLock(
            g_frameMutex
        );


        if (PixelsFit(
                g_framePixels,
                g_shownWidth,
                g_shownHeight))
        {
            width =
                g_shownWidth;

            height =
                g_shownHeight;


            if (EnsureVideoTexture(
                    width,
                    height))
            {
                // A janela agora e redesenhada a cada vsync
                // (por causa da interface). Copiar o frame pra
                // textura so quando ele MUDOU evita mover
                // megabytes por segundo a toa.
                static uint64_t uploadedFrameNumber = ~0ull;
                static uint32_t uploadedWidth = 0;
                static uint32_t uploadedHeight = 0;

                bool alreadyUploaded =
                    g_frameNumber == uploadedFrameNumber &&
                    width == uploadedWidth &&
                    height == uploadedHeight;

                if (alreadyUploaded)
                {
                    haveFrame =
                        true;
                }


                D3D11_MAPPED_SUBRESOURCE mapped{};


                HRESULT hr =
                    alreadyUploaded
                    ? E_ABORT
                    : g_rendererContext->Map(
                        g_videoTexture.Get(),
                        0,
                        D3D11_MAP_WRITE_DISCARD,
                        0,
                        &mapped
                    );


                if (SUCCEEDED(hr))
                {
                    const size_t rowBytes =
                        static_cast<size_t>(width) *
                        4;


                    for (uint32_t y = 0;
                         y < height;
                         ++y)
                    {
                        std::memcpy(
                            static_cast<BYTE*>(
                                mapped.pData) +
                                static_cast<size_t>(y) *
                                    mapped.RowPitch,

                            g_framePixels.data() +
                                static_cast<size_t>(y) *
                                    rowBytes,

                            rowBytes
                        );
                    }


                    g_rendererContext->Unmap(
                        g_videoTexture.Get(),
                        0
                    );


                    haveFrame =
                        true;

                    uploadedFrameNumber =
                        g_frameNumber;

                    uploadedWidth =
                        width;

                    uploadedHeight =
                        height;
                }
            }
        }
    }


    // --------------------------------------------------------
    // Limpar (fundo preto - letterbox)
    // --------------------------------------------------------

    // Sem video na tela: fundo do tema (claro ou escuro). Com
    // video: preto (as bordas do letterbox).
    bool videoShown = haveFrame && g_videoSRV;

    ImVec4 base = UiColorBase();

    float clearColor[4] =
        { videoShown ? 0.0f : base.x,
          videoShown ? 0.0f : base.y,
          videoShown ? 0.0f : base.z,
          1.0f };


    g_rendererContext->OMSetRenderTargets(
        1,
        g_renderTargetView.GetAddressOf(),
        nullptr
    );


    g_rendererContext->ClearRenderTargetView(
        g_renderTargetView.Get(),
        clearColor
    );


    if (haveFrame &&
        g_videoSRV)
    {
        // ------------------------------------------------
        // Fator de escala (preserva a proporção - letterbox)
        //
        // Mesmo cálculo de sempre: se a imagem é "mais larga"
        // que a janela relativamente, encolhe a altura; senão
        // encolhe a largura. Agora isso vira o parâmetro do
        // shader em vez de coordenadas de StretchDIBits.
        // ------------------------------------------------

        double imageAspect =
            static_cast<double>(width) /
            static_cast<double>(height);

        // Painel lateral da sala aberto: o video usa so o que
        // sobra a esquerda (encolhe em vez de ficar por baixo).
        int videoWidth = windowWidth;

        if (g_videoRightInset > 0.0f &&
            g_videoRightInset < static_cast<float>(windowWidth) - 50.0f)
        {
            videoWidth =
                windowWidth -
                static_cast<int>(g_videoRightInset + 0.5f);
        }

        double windowAspect =
            static_cast<double>(videoWidth) /
            static_cast<double>(windowHeight);


        TransformData transform{};


        // "Preencher": a mesma conta invertida - a imagem cresce
        // ate cobrir a janela inteira e o que passa da borda e
        // cortado (o shader desenha alem da tela e a placa de
        // video simplesmente descarta).
        bool imageIsWider =
            imageAspect > windowAspect;

        if (g_fillWindow)
        {
            imageIsWider = !imageIsWider;
        }


        if (imageIsWider)
        {
            transform.scaleX = 1.0f;

            transform.scaleY =
                static_cast<float>(
                    windowAspect / imageAspect
                );
        }
        else
        {
            transform.scaleX =
                static_cast<float>(
                    imageAspect / windowAspect
                );

            transform.scaleY = 1.0f;
        }


        g_rendererContext->UpdateSubresource(
            g_transformBuffer.Get(),
            0,
            nullptr,
            &transform,
            0,
            0
        );


        D3D11_VIEWPORT viewport{};

        viewport.Width =
            static_cast<float>(videoWidth);

        viewport.Height =
            static_cast<float>(windowHeight);

        viewport.MaxDepth =
            1.0f;


        g_rendererContext->RSSetViewports(
            1,
            &viewport
        );


        g_rendererContext->IASetPrimitiveTopology(
            D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
        );


        g_rendererContext->VSSetShader(
            g_vertexShader.Get(),
            nullptr,
            0
        );


        g_rendererContext->VSSetConstantBuffers(
            0,
            1,
            g_transformBuffer.GetAddressOf()
        );


        g_rendererContext->PSSetShader(
            g_pixelShader.Get(),
            nullptr,
            0
        );


        g_rendererContext->PSSetShaderResources(
            0,
            1,
            g_videoSRV.GetAddressOf()
        );


        g_rendererContext->PSSetSamplers(
            0,
            1,
            g_samplerState.GetAddressOf()
        );


        g_rendererContext->Draw(
            4,
            0
        );
    }


    // Interface (telas de conexao, avisos) por cima do video.
    DrawReceiverUi();


    // Present com vsync (1) - sincroniza com o monitor, evita
    // tearing e limita naturalmente a taxa de apresentação.
    g_swapChain->Present(
        1,
        0
    );
}


// Um passo da interface sem desenhar (janela minimizada ou na
// bandeja).
void BackgroundFrame()
{
    if (!g_rendererDevice)
        return;

    std::lock_guard<std::mutex> lock(g_rendererMutex);

    UiSetBackground(true);

    DrawReceiverUi();

    UiSetBackground(false);
}


// ============================================================
// Window Procedure
// ============================================================

LRESULT CALLBACK WindowProc(
    HWND hwnd,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam)
{
    // A interface ve as mensagens primeiro (mouse, teclado,
    // texto digitado).
    if (UiHandleWindowMessage(
            hwnd,
            uMsg,
            wParam,
            lParam))
    {
        return 1;
    }


    switch (uMsg)
    {
    case WM_ERASEBKGND:
    {
        // ========================================================
        // Evita o "flash" de limpeza de fundo do Windows antes do
        // WM_PAINT rodar - o WM_PAINT já cuida de preencher tudo
        // (com double buffer), então esse erase default é
        // redundante e é uma das causas do flicker.
        // ========================================================

        return 1;
    }


    case WM_PAINT:
    {
        PAINTSTRUCT ps{};

        BeginPaint(
            hwnd,
            &ps
        );

        RenderFrame();

        EndPaint(
            hwnd,
            &ps
        );

        return 0;
    }


    case WM_SIZE:
    {
        uint32_t newWidth =
            LOWORD(lParam);

        uint32_t newHeight =
            HIWORD(lParam);

        ResizeRenderer(
            newWidth,
            newHeight
        );

        return 0;
    }


    case WM_APP_TOGGLE_FULLSCREEN:
    {
        ToggleFullscreen();

        return 0;
    }


    case WM_CLOSE:
    {
        // Segundo plano: o X so esconde (ver HideToTray).
        if (g_closeToTray && !g_quitRequested)
        {
            if (g_fullscreen)
                ToggleFullscreen();

            HideToTray();

            return 0;
        }

        break;
    }


    case WM_APP_TRAY:
    {
        UINT event = LOWORD(lParam);

        if (event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK)
        {
            RestoreFromTray();
        }
        else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU)
        {
            ShowTrayMenu();
        }

        return 0;
    }


    case WM_APP_SHOW:
    {
        RestoreFromTray();

        return 0;
    }


    case WM_LBUTTONDBLCLK:
    {
        // Duplo clique no video: tela cheia (como nos players).
        if (g_streamReceived &&
            !UiWantsMouse())
        {
            ToggleFullscreen();
        }

        return 0;
    }

    case WM_KEYDOWN:
    {
        // (Tela cheia: atalho configuravel, lido a cada frame -
        // ver LocalShortcut.)

        if (wParam == VK_ESCAPE &&
            g_fullscreen &&
            !g_settingsOpen)
        {
            ToggleFullscreen();

            return 0;
        }


        return 0;
    }


    case WM_COPYDATA:
    {
        const COPYDATASTRUCT* data =
            reinterpret_cast<const COPYDATASTRUCT*>(lParam);

        if (data &&
            data->dwData == INVITE_COPYDATA_ID &&
            data->lpData &&
            data->cbData > 0 &&
            data->cbData < 600)
        {
            std::string code(
                static_cast<const char*>(data->lpData),
                data->cbData);

            std::string invite;
            std::string server;

            SplitInviteServer(code, invite, server);

            std::string room;
            std::string secret;

            if (ParseRoomInvite(invite, room, secret))
            {
                std::string full = secret.empty() ? room : room + "-" + secret;

                g_pendingInvite = server.empty() ? full : full + "@" + server;
            }

            return TRUE;
        }

        break;
    }

    case WM_DESTROY:
    {
        TrayRemove();

        SaveReceiverWindowPlacement();

        PowerSetActive(false);


        // ====================================================
        // Parar aplicação
        // ====================================================

        g_running =
            false;


        // ====================================================
        // Desbloquear recvfrom()/select()
        // ====================================================

        if (
            g_udpSocket !=
            INVALID_SOCKET)
        {
            shutdown(
                g_udpSocket,
                SD_BOTH
            );
        }


        // ====================================================
        // O decoder NÃO é parado aqui.
        //
        // O ReceiverThread pode ainda estar usando-o.
        // ====================================================

        PostQuitMessage(
            0
        );


        return 0;
    }
    }


    // Explorer reiniciou: a bandeja voltou vazia.
    if (g_taskbarCreatedMessage != 0 &&
        uMsg == g_taskbarCreatedMessage &&
        g_trayIconShown)
    {
        g_trayIconShown = false;

        TrayAdd();
    }

    return DefWindowProcW(
        hwnd,
        uMsg,
        wParam,
        lParam
    );
}


// ============================================================
// MAIN
// ============================================================

void ShowFatalError(
    const wchar_t* message)
{
    MessageBoxW(
        nullptr,
        message,
        L"Cola\u00ea",
        MB_OK | MB_ICONERROR
    );
}


int AppMain(
    const wchar_t* commandLine)
{
    // ========================================================
    // LINK DE CONVITE
    //
    // Programa ja aberto: entrega o convite pra ele (traz a
    // janela pra frente) e esta copia fecha sem abrir nada.
    // ========================================================

    std::string invite = InviteFromCommandLine(commandLine);

    if (!invite.empty())
    {
        HWND running =
            FindWindowW(L"ColaeWindow", nullptr);

        if (running)
        {
            COPYDATASTRUCT data{};

            data.dwData = INVITE_COPYDATA_ID;
            data.cbData = static_cast<DWORD>(invite.size());
            data.lpData = const_cast<char*>(invite.data());

            SendMessageW(
                running, WM_COPYDATA, 0,
                reinterpret_cast<LPARAM>(&data));

            // (Volta da bandeja ou de minimizada.)
            SendMessageW(running, WM_APP_SHOW, 0, 0);

            SetForegroundWindow(running);

            return 0;
        }

        g_pendingInvite = invite;
    }
    else
    {
        // Aberto de novo com o programa escondido na bandeja: so
        // mostra o que ja esta rodando (senao seria uma segunda
        // copia, e a primeira continuaria escondida).
        HWND running =
            FindWindowW(L"ColaeWindow", nullptr);

        if (running && !IsWindowVisible(running))
        {
            SendMessageW(running, WM_APP_SHOW, 0, 0);

            SetForegroundWindow(running);

            return 0;
        }
    }

    // Clicar no link de convite abre este programa.
    RegisterInviteProtocol();

    // ========================================================
    // LINHA DE COMANDO
    //
    // --esperar <pid>  esta copia foi aberta pelo botao "Abrir
    //                  como administrador": espera a copia
    //                  antiga fechar (senao as portas UDP e o
    //                  log ainda estao com ela).
    // --transmitir     abrir direto no modo Transmitir.
    // ========================================================

    bool startSharing = false;

    if (commandLine)
    {
        const wchar_t* waitFlag =
            wcsstr(commandLine, L"--esperar ");

        if (waitFlag)
        {
            DWORD oldPid =
                wcstoul(waitFlag + 10, nullptr, 10);

            HANDLE old =
                oldPid != 0
                ? OpenProcess(SYNCHRONIZE, FALSE, oldPid)
                : nullptr;

            if (old)
            {
                WaitForSingleObject(old, 10000);

                CloseHandle(old);
            }
        }

        startSharing =
            wcsstr(commandLine, L"--transmitir") != nullptr;
    }


    // ========================================================
    // COM / WinRT (multi-threaded)
    //
    // A captura de tela do modo Transmitir usa APIs WinRT, que
    // precisam disso antes de qualquer uso.
    // ========================================================

    CoInitializeEx(
        nullptr,
        COINIT_MULTITHREADED
    );


    // ========================================================
    // DPI AWARENESS
    //
    // Mantém a janela e os cálculos de letterbox corretos em
    // monitores com escala. Precisa ser chamado antes de
    // qualquer janela ser criada.
    // ========================================================

    SetProcessDpiAwarenessContext(
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    );


    // ========================================================
    // LOG EM ARQUIVO
    //
    // O programa nao tem mais console: tudo que antes aparecia
    // nele (std::cout / std::cerr) vai pra colae.log,
    // na pasta do programa. E o arquivo a enviar quando algo
    // der errado.
    //
    // Cada receiver aberto ao mesmo tempo escreve no SEU
    // arquivo (colae.log, colae-2.log...).
    // Dois programas nao podem gravar no mesmo arquivo: sem
    // isso, o segundo receiver falhava ao abrir o log e
    // encerrava logo na abertura.
    // ========================================================

    {
        // Descobre qual "numero" este receiver e, usando um
        // objeto nomeado do Windows que existe enquanto o
        // programa estiver aberto.
        int instance = 1;

        for (; instance <= 8; ++instance)
        {
            std::wstring name =
                L"ColaeInstance" +
                std::to_wstring(instance);

            HANDLE marker =
                CreateMutexW(
                    nullptr,
                    FALSE,
                    name.c_str()
                );

            if (marker &&
                GetLastError() != ERROR_ALREADY_EXISTS)
            {
                // Fica aberto de proposito ate o programa sair.
                g_instanceMarker = marker;

                break;
            }

            if (marker)
            {
                CloseHandle(marker);
            }
        }

        std::string logName =
            instance == 1
            ? "colae.log"
            : "colae-" +
              std::to_string(instance) +
              ".log";

        FILE* logFile = nullptr;

        if (freopen_s(
                &logFile,
                logName.c_str(),
                "w",
                stdout) != 0)
        {
            // Nao deu pra criar o arquivo (pasta sem permissao
            // de escrita, por exemplo): descarta o log, mas o
            // programa segue funcionando.
            freopen_s(
                &logFile,
                "NUL",
                "w",
                stdout
            );
        }

        // Sem buffer: se o programa fechar de repente, o log
        // ja esta no disco.
        setvbuf(
            stdout,
            nullptr,
            _IONBF,
            0
        );

        std::cerr.rdbuf(
            std::cout.rdbuf()
        );


        // Se o programa fechar por erro, deixa o motivo no log
        // e um .dmp pra diagnostico (ver crash_report.h).
        std::wstring dumpName =
            instance == 1
            ? L"colae-crash.dmp"
            : L"colae-" +
              std::to_wstring(instance) +
              L"-crash.dmp";

        InstallCrashReporter(
            dumpName.c_str()
        );
    }

    std::cout
        << "========== STREAM PROJECT "
        << STREAM_APP_VERSION
        << " ==========\n";

    PowerDisableThrottling();

    LoadReceiverSettings();

    ApplyVoiceShortcuts();

    LoadName();

    // "Entrar na ultima sala ao abrir": como se fosse um convite
    // (so se nao veio um convite de verdade).
    if (g_openLastRoom &&
        g_pendingInvite.empty() &&
        !g_recentRooms.empty())
    {
        g_pendingInvite = g_recentRooms.front().code;
    }


    // Comecar com o log do decoder vazio a cada execucao.
    std::ofstream(
        "ffmpeg-decoder.log",
        std::ios::trunc
    );


    // Par de chaves desta execucao (criptografia do canal).
    if (!CryptoGenerateKeyPair(g_myKeys))
    {
        ShowFatalError(
            L"Falha ao gerar as chaves de criptografia."
        );

        return 1;
    }


    WSADATA wsaData{};

    if (WSAStartup(
            MAKEWORD(2, 2),
            &wsaData) != 0)
    {
        ShowFatalError(
            L"Falha ao iniciar a rede do Windows (Winsock)."
        );

        return 1;
    }


    // ========================================================
    // Janela
    // ========================================================

    const wchar_t CLASS_NAME[] =
        L"ColaeWindow";

    HINSTANCE hInstance =
        GetModuleHandleW(nullptr);

    WNDCLASSW wc{};

    wc.lpfnWndProc =
        WindowProc;

    wc.hInstance =
        hInstance;

    wc.lpszClassName =
        CLASS_NAME;

    wc.hCursor =
        LoadCursor(
            nullptr,
            IDC_ARROW
        );

    // Sem isso o Windows nao manda WM_LBUTTONDBLCLK.
    wc.style =
        CS_DBLCLKS;

    wc.hbrBackground =
        static_cast<HBRUSH>(
            GetStockObject(BLACK_BRUSH));

    if (!RegisterClassW(&wc))
    {
        ShowFatalError(
            L"Falha ao registrar a janela."
        );

        WSACleanup();

        return 1;
    }

    g_hwnd =
        CreateWindowExW(
            0,
            CLASS_NAME,
            L"Cola\u00ea " STREAM_APP_VERSION_W,
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            1000,
            700,
            nullptr,
            nullptr,
            hInstance,
            nullptr
        );

    if (!g_hwnd)
    {
        ShowFatalError(
            L"Falha ao criar a janela."
        );

        WSACleanup();

        return 1;
    }

    // Convites vindos de outra copia do programa: aceitos mesmo
    // com esta aberta como administrador (o Windows bloquearia a
    // mensagem de um programa "comum").
    ChangeWindowMessageFilterEx(
        g_hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    ChangeWindowMessageFilterEx(
        g_hwnd, WM_APP_SHOW, MSGFLT_ALLOW, nullptr);

    g_taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");

    ChangeWindowMessageFilterEx(
        g_hwnd, g_taskbarCreatedMessage, MSGFLT_ALLOW, nullptr);

    if (!InitializeD3D11Renderer(g_hwnd))
    {
        ShowFatalError(
            L"Falha ao inicializar o Direct3D 11. Atualize o "
            L"driver da placa de vídeo e tente de novo."
        );

        WSACleanup();

        return 1;
    }

    if (!UiInit(
            g_hwnd,
            g_rendererDevice.Get(),
            g_rendererContext.Get()))
    {
        ShowFatalError(
            L"Falha ao inicializar a interface."
        );

        WSACleanup();

        return 1;
    }

    UiSetLightTheme(g_lightThemeSetting);

    ApplyTitleBarTheme(g_lightThemeSetting);

    // Foto de perfil (enviada ao entrar numa sala).
    g_room.SetAvatar(g_myAvatarJpeg);


    // Sem ffmpeg funcionando nao ha video - a interface abre
    // direto na tela que explica como resolver.
    {
        std::string ffmpegProblem;

        if (!CheckFfmpegAvailable(ffmpegProblem))
        {
            std::cout
                << "Problema com o ffmpeg: "
                << ffmpegProblem
                << "\n";

            g_ffmpegProblem =
                ffmpegProblem;

            g_uiState =
                UiState::FfmpegProblem;
        }
    }


    int showCommand =
        SW_SHOW;

    ReceiverSettings().RestoreWindowPlacement(
        g_hwnd,
        showCommand);

    ShowWindow(
        g_hwnd,
        showCommand
    );

    UpdateWindow(
        g_hwnd
    );


    // Reaberto como administrador pelo modo Transmitir: volta
    // direto pra ele.
    if (startSharing &&
        g_uiState != UiState::FfmpegProblem)
    {
        OpenShareMode();
    }


    // ========================================================
    // Laco principal
    //
    // Processa as mensagens da janela e redesenha (video +
    // interface) a cada vsync - o Present(1) do RenderFrame e
    // quem dita o ritmo.
    // ========================================================

    bool quit =
        false;

    while (!quit)
    {
        MSG msg{};

        while (PeekMessageW(
                &msg,
                nullptr,
                0,
                0,
                PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                quit =
                    true;

                break;
            }

            TranslateMessage(&msg);

            DispatchMessageW(&msg);
        }

        if (quit)
            break;


        // Minimizada ou na bandeja: nada pra desenhar, mas a
        // logica da sala e da voz (quem entrou, sons, conectar
        // com quem chegou) continua - umas 10 vezes por segundo.
        if (IsIconic(g_hwnd) || !IsWindowVisible(g_hwnd))
        {
            BackgroundFrame();

            Sleep(100);

            continue;
        }


        auto frameStart =
            std::chrono::steady_clock::now();

        RenderFrame();

        // Se o RenderFrame voltou sem esperar o vsync (janela
        // encoberta, por exemplo), cede a CPU em vez de girar
        // em falso.
        if (std::chrono::steady_clock::now() - frameStart <
            std::chrono::milliseconds(3))
        {
            Sleep(4);
        }
    }


    // ========================================================
    // Encerrar
    // ========================================================

    g_running =
        false;

    if (g_udpSocket != INVALID_SOCKET)
    {
        shutdown(
            g_udpSocket,
            SD_BOTH
        );
    }


    updater::Shutdown();

    // Sala: avisa que saiu (senao os outros continuam vendo
    // esta pessoa por ~20 s).
    g_voice.Leave();

    g_sounds.Stop();

    if (g_room.IsActive())
    {
        g_room.Leave();
    }

    // Modo Transmitir: encerra a sessao, a captura e as threads
    // dele (se chegou a ser aberto).
    sender::Shutdown();

    // Criando/entrando numa sala (a espera pelo servidor pode
    // durar ate 90 s): nada a preservar, encerra direto.
    if (g_homeBusy)
    {
        std::cout
            << "\nEncerrado enquanto entrava numa sala.\n";

        ExitProcess(0);
    }

    if (g_homeThread.joinable())
    {
        g_homeThread.join();
    }


    // Fechou no meio de uma tentativa de conexao (a espera pelo
    // servidor pode durar ate 90s): nao ha nada a preservar,
    // encerra o processo direto em vez de ficar aguardando.
    if (g_connectBusy)
    {
        std::cout
            << "\nReceiver encerrado durante a conexao.\n";

        ExitProcess(0);
    }

    if (g_connectThread.joinable())
    {
        g_connectThread.join();
    }

    if (g_receiverThread.joinable())
    {
        g_receiverThread.join();
    }

    if (g_audioReceiverThread.joinable())
    {
        g_audioReceiverThread.join();
    }


    // Agora o decoder pode ser encerrado com segurança.
    g_decoder.Stop();


    if (g_udpSocket != INVALID_SOCKET)
    {
        closesocket(g_udpSocket);

        g_udpSocket =
            INVALID_SOCKET;
    }


    UiShutdown();

    WSACleanup();

    std::cout
        << "\nReceiver encerrado.\n";

    return 0;
}


// ============================================================
// Ponto de entrada sem console
// ============================================================
//
// O executavel e do tipo "janela" (WIN32 no CMake), entao o
// Windows nao abre console junto. O ponto de entrada desse
// tipo de programa e o wWinMain, que so repassa pro AppMain().
// ============================================================

int WINAPI wWinMain(
    HINSTANCE,
    HINSTANCE,
    PWSTR commandLine,
    int)
{
    return AppMain(commandLine);
}
