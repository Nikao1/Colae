// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "client_ui.h"
#include <dwmapi.h>
#include <algorithm>
#include "imgui.h"
#include "imgui_internal.h"

#include <ws2tcpip.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "audio_protocol.h"
#include "client_screens.h"
#include "client_view.h"
#include "capture_thumbnails.h"
#include "ffmpeg_check.h"
#include "invite_code.h"
#include "ui_common.h"
#include "app_settings.h"
#include "power_mode.h"
#include "sender.h"
#include "image_codec.h"

#include <atomic>


namespace sender
{

// Previa da transmissao na lista da sala: g_roomPreviewUi e o
// que a tela altera; g_roomPreview e lido pela thread da sala.
bool g_roomPreviewUi = true;

std::atomic<bool> g_roomPreview{ true };

// Painel da transmissao numa sala (abre pela barra de baixo).
bool g_roomPanelOpen = false;

float g_roomPanelX = 0.0f;
float g_roomPanelY = 0.0f;
bool g_roomPanelHidden = false;



namespace
{

// ============================================================
// Estado da interface
// ============================================================
//
//   FfmpegProblem -> ffmpeg.exe ausente ou quebrado
//   Setup         -> escolha de qualidade / FPS / som
//   Picking       -> escolha da tela ou janela (a sessao ja
//                    vai sendo criada em segundo plano)
//   Live          -> transmitindo
// ============================================================

enum class State
{
    FfmpegProblem,
    Setup,
    Picking,
    Live
};

std::atomic<State> g_state{ State::Setup };

// Protege os textos abaixo (escritos por outras threads, lidos
// pela interface).
std::mutex g_textMutex;

std::string g_status;

std::string g_ffmpegProblem;

std::string g_inviteText;

std::string g_localIp;

std::string g_replyStatus;

bool g_replyOk = false;

std::atomic<bool> g_symmetricNat{ false };

// Escolhas da tela inicial (so a thread da janela mexe).
int g_qualityIndex = 3;     // nativa
int g_fpsIndex = 0;         // 60
int g_audioIndex = 0;       // padrao do Windows

std::vector<AudioOutputDevice> g_audioDevices;

std::vector<std::string> g_audioDeviceNames;

char g_replyInput[64]{};


// ------------------------------------------------------------
// Sessao (criada em segundo plano, ver StartStreamingWorker)
// ------------------------------------------------------------

std::atomic<bool> g_sessionStarted{ false };

std::atomic<bool> g_sessionPending{ false };

// Transmitindo dentro de uma sala (ver sender.h SetRoomMode).
bool g_roomMode = false;


// ------------------------------------------------------------
// Seletor (so a thread da janela mexe)
// ------------------------------------------------------------

std::vector<CaptureTarget> g_monitors;
std::vector<CaptureTarget> g_windows;

std::vector<PickerEntry> g_monitorEntries;
std::vector<PickerEntry> g_windowEntries;

// Miniaturas do seletor sendo tiradas (ver capture_thumbnails).
std::shared_ptr<ThumbnailBatch> g_thumbnailBatch;

bool g_thumbnailsApplied = true;

bool g_windowAudioSupported = false;

bool g_windowAudioOnly = false;

// Borda amarela do Windows em volta do que esta sendo capturado
// (desligavel so do Windows 11 em diante).
bool g_captureBorderSupported = false;

bool g_showCaptureBorder = true;

// O aviso de "janela preta" foi dispensado (vale ate a proxima
// escolha do que compartilhar).
bool g_blackCaptureDismissed = false;

// Janela compartilhada fechada (ou escondida): quando foi (0 =
// esta tudo certo). Passados WINDOW_GONE_STOP_MS sem escolher
// outra, a transmissao encerra sozinha.
ULONGLONG g_windowGoneAt = 0;
ULONGLONG g_pausedFrameSentAt = 0;
bool g_autoStopped = false;

constexpr ULONGLONG WINDOW_GONE_STOP_MS = 60000;

std::string g_pickerError;

// O que esta sendo compartilhado agora (vazio = nada ainda).
std::string g_sharingLabel;


void ClearLiveThumbnails();

void RefreshPickerLists()
{
    g_monitors = ListCaptureMonitors();

    g_windows = ListCaptureWindows(g_hwnd);

    // Lista nova: as previas ao vivo sao refeitas.
    ClearLiveThumbnails();

    g_monitorEntries.clear();

    for (const CaptureTarget& target : g_monitors)
    {
        PickerEntry entry;

        entry.title = target.title;
        entry.detail = target.detail;
        entry.thumbnailPending = true;

        g_monitorEntries.push_back(entry);
    }

    g_windowEntries.clear();

    for (const CaptureTarget& target : g_windows)
    {
        PickerEntry entry;

        entry.title = target.title;
        entry.detail = target.detail;
        entry.minimized = target.minimized;
        entry.thumbnailPending = !target.minimized;
        entry.live = true;

        g_windowEntries.push_back(entry);
    }

    // Miniaturas novas (numa thread; aparecem quando ficarem
    // prontas). As antigas saem.
    ClientViewClearThumbnails();

    g_thumbnailBatch =
        ThumbnailBatch::Start(g_monitors, g_windows);

    g_thumbnailsApplied = false;
}


// ============================================================
// Previas ao vivo das janelas no seletor (DWM)
//
// O proprio Windows desenha uma copia da janela no lugar da
// miniatura - a mesma das previas da barra de tarefas. Nao custa
// nada pro programa (quem compoe e o DWM, na placa de video) e
// funciona com janelas minimizadas (fica a ultima imagem antes de
// minimizar) e com jogos que o PrintWindow devolve pretos. So
// existe com o seletor aberto.
//
// Como o DWM desenha POR CIMA da janela do programa, a previa
// some quando algo da interface (dica, menu, barra) passa por
// cima - ai aparece a miniatura comum por baixo.
// ============================================================

struct LiveThumb
{
    HWND source = nullptr;
    HTHUMBNAIL handle = nullptr;
    bool failed = false;

    // Ultimo estado enviado ao DWM (so manda de novo se mudar).
    bool visible = false;
    RECT destination{};
    RECT sourceRect{};
};

std::vector<LiveThumb> g_liveThumbs;

std::vector<PickerLiveSlot> g_liveSlots;

int g_liveThumbsFrame = -1;

void ClearLiveThumbnails()
{
    for (LiveThumb& thumb : g_liveThumbs)
    {
        if (thumb.handle)
            DwmUnregisterThumbnail(thumb.handle);
    }

    g_liveThumbs.clear();
}

// true = alguma janela do ImGui na frente (dica, menu, barra)
// cobre esse retangulo. Usa a ordem do frame anterior.
bool LiveThumbCovered(
    void* root,
    const ImRect& rect)
{
    ImGuiContext& g = *GImGui;

    int rootIndex = -1;

    for (int i = 0; i < g.Windows.Size; ++i)
    {
        if (g.Windows[i] == root)
        {
            rootIndex = i;
            break;
        }
    }

    if (rootIndex < 0)
        return true;

    for (int i = rootIndex + 1; i < g.Windows.Size; ++i)
    {
        ImGuiWindow* window = g.Windows[i];

        if (window != window->RootWindow ||
            !(window->Active || window->WasActive) ||
            window->Hidden)
        {
            continue;
        }

        bool tooltip = (window->Flags & ImGuiWindowFlags_Tooltip) != 0;

        // Janelas "sem clique" sao avisos ou coisas sumindo
        // (barra apagada): nao contam.
        if ((window->Flags & ImGuiWindowFlags_NoInputs) && !tooltip)
            continue;

        if (window->Rect().Overlaps(rect))
            return true;
    }

    return false;
}

void SetLiveThumbHidden(
    LiveThumb& thumb)
{
    if (!thumb.handle || !thumb.visible)
        return;

    DWM_THUMBNAIL_PROPERTIES props{};

    props.dwFlags = DWM_TNP_VISIBLE;
    props.fVisible = FALSE;

    DwmUpdateThumbnailProperties(thumb.handle, &props);

    thumb.visible = false;
}

void UpdateLiveThumbnails()
{
    g_liveThumbsFrame = ImGui::GetFrameCount();

    if (g_liveThumbs.size() != g_windows.size())
    {
        ClearLiveThumbnails();

        g_liveThumbs.resize(g_windows.size());

        for (size_t i = 0; i < g_windows.size(); ++i)
        {
            g_liveThumbs[i].source = g_windows[i].window;
        }
    }

    std::vector<bool> shown(g_liveThumbs.size(), false);

    for (const PickerLiveSlot& slot : g_liveSlots)
    {
        if (slot.index < 0 ||
            slot.index >= static_cast<int>(g_liveThumbs.size()))
        {
            continue;
        }

        LiveThumb& thumb = g_liveThumbs[slot.index];

        if (thumb.failed || !IsWindow(thumb.source))
            continue;

        if (!thumb.handle &&
            FAILED(DwmRegisterThumbnail(g_hwnd, thumb.source, &thumb.handle)))
        {
            thumb.handle = nullptr;
            thumb.failed = true;

            continue;
        }

        SIZE size{};

        if (FAILED(DwmQueryThumbnailSourceSize(thumb.handle, &size)) ||
            size.cx <= 0 ||
            size.cy <= 0)
        {
            continue;
        }

        // A imagem inteira dentro do quadro (como as miniaturas).
        float boxWidth = slot.boxMaxX - slot.boxMinX;
        float boxHeight = slot.boxMaxY - slot.boxMinY;

        float fit =
            (std::min)(
                boxWidth / static_cast<float>(size.cx),
                boxHeight / static_cast<float>(size.cy));

        if (fit <= 0.0f)
            continue;

        float w = size.cx * fit;
        float h = size.cy * fit;

        float x0 = slot.boxMinX + (boxWidth - w) * 0.5f;
        float y0 = slot.boxMinY + (boxHeight - h) * 0.5f;

        // So a parte visivel (a lista rola).
        float vx0 = (std::max)(x0, slot.clipMinX);
        float vy0 = (std::max)(y0, slot.clipMinY);
        float vx1 = (std::min)(x0 + w, slot.clipMaxX);
        float vy1 = (std::min)(y0 + h, slot.clipMaxY);

        if (vx1 - vx0 < 2.0f || vy1 - vy0 < 2.0f)
            continue;

        if (LiveThumbCovered(slot.root, ImRect(vx0, vy0, vx1, vy1)))
            continue;

        RECT destination{
            static_cast<LONG>(vx0 + 0.5f),
            static_cast<LONG>(vy0 + 0.5f),
            static_cast<LONG>(vx1 + 0.5f),
            static_cast<LONG>(vy1 + 0.5f) };

        RECT sourceRect{
            static_cast<LONG>((vx0 - x0) / fit),
            static_cast<LONG>((vy0 - y0) / fit),
            static_cast<LONG>((vx1 - x0) / fit + 0.5f),
            static_cast<LONG>((vy1 - y0) / fit + 0.5f) };

        shown[slot.index] = true;

        if (thumb.visible &&
            EqualRect(&thumb.destination, &destination) &&
            EqualRect(&thumb.sourceRect, &sourceRect))
        {
            continue;
        }

        DWM_THUMBNAIL_PROPERTIES props{};

        props.dwFlags =
            DWM_TNP_RECTDESTINATION |
            DWM_TNP_RECTSOURCE |
            DWM_TNP_VISIBLE |
            DWM_TNP_OPACITY |
            DWM_TNP_SOURCECLIENTAREAONLY;

        props.rcDestination = destination;
        props.rcSource = sourceRect;
        props.fVisible = TRUE;
        props.opacity = 255;
        props.fSourceClientAreaOnly = FALSE;

        if (SUCCEEDED(DwmUpdateThumbnailProperties(thumb.handle, &props)))
        {
            thumb.visible = true;
            thumb.destination = destination;
            thumb.sourceRect = sourceRect;
        }
    }

    for (size_t i = 0; i < g_liveThumbs.size(); ++i)
    {
        if (!shown[i])
            SetLiveThumbHidden(g_liveThumbs[i]);
    }
}


// Miniaturas prontas -> texturas nas entradas do seletor.
void ApplyThumbnailsIfReady()
{
    if (g_thumbnailsApplied ||
        !g_thumbnailBatch ||
        !g_thumbnailBatch->IsDone())
    {
        return;
    }

    g_thumbnailsApplied = true;

    auto apply =
        [](std::vector<PickerEntry>& entries,
           const std::vector<Thumbnail>& thumbs)
        {
            for (size_t i = 0;
                 i < entries.size() && i < thumbs.size();
                 ++i)
            {
                entries[i].thumbnailPending = false;

                const Thumbnail& thumb = thumbs[i];

                if (thumb.pixels.empty())
                    continue;

                entries[i].thumbnail =
                    ClientViewAddThumbnail(
                        thumb.pixels.data(),
                        thumb.width,
                        thumb.height);

                entries[i].thumbnailWidth =
                    static_cast<float>(thumb.width);

                entries[i].thumbnailHeight =
                    static_cast<float>(thumb.height);
            }
        };

    apply(g_monitorEntries, g_thumbnailBatch->Monitors());

    apply(g_windowEntries, g_thumbnailBatch->Windows());

    g_thumbnailBatch.reset();
}


void OpenPicker()
{
    g_pickerError.clear();

    RefreshPickerLists();

    g_state = State::Picking;
}


// Abre outra copia do programa pedindo administrador (a janela
// do UAC) e fecha esta. Cancelou o UAC: continua aqui.
void RelaunchAsAdmin()
{
    wchar_t path[MAX_PATH]{};

    DWORD length =
        GetModuleFileNameW(
            nullptr,
            path,
            MAX_PATH
        );

    if (length == 0 ||
        length >= MAX_PATH)
    {
        g_pickerError =
            "Não consegui achar o próprio programa. Feche e abra "
            "com botão direito > Executar como administrador.";

        return;
    }

    SHELLEXECUTEINFOW info{};

    info.cbSize = sizeof(info);
    info.lpVerb = L"runas";
    info.lpFile = path;
    info.nShow = SW_SHOWNORMAL;

    // A copia nova espera esta fechar (ver wWinMain).
    // --transmitir: a copia nova ja abre no modo Transmitir.
    std::wstring parameters =
        L"--transmitir --esperar " +
        std::to_wstring(GetCurrentProcessId());

    info.lpParameters = parameters.c_str();

    if (!ShellExecuteExW(&info))
    {
        DWORD error = GetLastError();

        std::cout
            << "Abrir como administrador falhou (erro "
            << error
            << ").\n";

        if (error != ERROR_CANCELLED)
        {
            g_pickerError =
                "Não consegui abrir como administrador. Feche e "
                "abra com botão direito > Executar como "
                "administrador.";
        }

        return;
    }

    std::cout
        << "Reabrindo como administrador.\n";

    // Fecha pelo caminho normal (encerra a sessao e as threads).
    PostMessageW(
        g_hwnd,
        WM_CLOSE,
        0,
        0
    );
}


void PickTarget(
    const CaptureTarget& target)
{
    // Captura nova: o aviso de janela preta vale de novo.
    g_blackCaptureDismissed = false;

    std::string error;

    bool windowAudio =
        g_windowAudioSupported &&
        g_windowAudioOnly;

    if (!StartCaptureForTarget(
            target,
            windowAudio,
            error))
    {
        g_pickerError = error;

        RefreshPickerLists();

        return;
    }

    g_sharingLabel =
        target.kind == CaptureTargetKind::Monitor
        ? target.title + " (" + target.detail + ")"
        : target.title;

    g_state = State::Live;
}


void SetStatus(
    const std::string& text)
{
    std::lock_guard<std::mutex> lock(g_textMutex);

    g_status = text;
}


// ============================================================
// StartStreamingWorker
// ============================================================
//
// Roda em thread propria depois que o usuario clica em
// transmitir: registra a sessao no servidor de sinalizacao (ou
// prepara o convite manual, se nao houver servidor), enquanto a
// pessoa escolhe o que compartilhar.
//
// Fica fora da thread da janela porque pode demorar: o servidor
// gratuito leva ate ~1 minuto pra "acordar".
// ============================================================

void StartStreamingWorker()
{
    g_sessionPending = true;

    SetStatus("Preparando a rede");

    // Os sockets de video/audio sobem em threads proprias e
    // fazem a consulta STUN ao iniciar - espera (ate 8s) os
    // dois terminarem, pra registrar a sessao ja com o
    // endereco publico.
    for (int i = 0;
         i < 160 &&
         !(g_udpServerStarted && g_audioServerStarted);
         ++i)
    {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(50)
        );
    }

    const StunResult& videoStun =
        g_udpServer.GetStunResult();

    const StunResult& audioStun =
        g_udpAudioServer.GetStunResult();

    if (videoStun.symmetric || audioStun.symmetric)
    {
        g_symmetricNat = true;

        std::cout
            << "AVISO: esta rede usa NAT simetrico. Conexoes "
            << "de fora da sua rede local podem nao "
            << "funcionar.\n\n";
    }

    // Hole punching: quando um receiver de outra rede entra na
    // sessao, o servidor de sinalizacao informa o endereco
    // publico dele. Mandamos pacotes pra la pro HELLO dele
    // conseguir passar pelo nosso roteador.
    g_signalingHost.SetViewerCallback(
        [](bool isAudio,
           const std::string& ip,
           uint16_t port)
        {
            if (isAudio)
            {
                g_udpAudioServer.PunchTo(ip, port);
            }
            else
            {
                g_udpServer.PunchTo(ip, port);
            }
        }
    );

    SetStatus("Criando a sessão");

    std::string localIp =
        GetPrimaryLocalIp();

    if (g_signalingHost.Start(
            5001,
            AUDIO_SERVER_UDP_PORT,
            videoStun.ok ? videoStun.publicIp : std::string(),
            videoStun.ok ? videoStun.publicPort : 0,
            audioStun.ok ? audioStun.publicPort : 0,
            CryptoToHex(
                g_hostKeys.publicKey,
                CRYPTO_KEY_SIZE)))
    {
        std::cout
            << "CODIGO DA SESSAO: "
            << g_signalingHost.GetCode()
            << "\n";
    }
    else
    {
        // ----------------------------------------------------
        // Sem servidor de sessoes: convite manual. A mesma
        // informacao que o servidor trocaria vai num texto que
        // o usuario envia por qualquer mensageiro.
        // ----------------------------------------------------

        HostInvite invite;

        if (videoStun.ok &&
            ParseIpv4(
                videoStun.publicIp,
                invite.publicIp))
        {
            invite.publicVideoPort =
                videoStun.publicPort;

            invite.publicAudioPort =
                audioStun.ok
                ? audioStun.publicPort
                : AUDIO_SERVER_UDP_PORT;
        }

        ParseIpv4(
            localIp,
            invite.localIp
        );

        invite.localVideoPort = 5001;

        invite.localAudioPort = AUDIO_SERVER_UDP_PORT;

        std::memcpy(
            invite.hostKey,
            g_hostKeys.publicKey,
            CRYPTO_KEY_SIZE
        );

        std::string inviteText =
            EncodeHostInvite(invite);

        std::cout
            << "Sem codigo de sessao (servidor de sinalizacao "
            << (SignalingIsDisabled()
                ? "desativado"
                : "indisponivel")
            << "). Convite manual: "
            << inviteText
            << "\n";

        {
            std::lock_guard<std::mutex> lock(g_textMutex);

            g_inviteText = inviteText;

            g_localIp = localIp;
        }

        g_inviteMode = true;

        // Sem sessao por codigo nao ha como o receiver provar
        // que foi convidado pelo IP - libera a conexao direta.
        // O stream continua cifrado.
        g_udpServer.SetAllowAnonymous(true);

        g_udpAudioServer.SetAllowAnonymous(true);
    }

    g_sessionPending = false;
}


// ============================================================
// ApplyInviteReply
// ============================================================
//
// Convite manual: a RESPOSTA de quem assiste traz o endereco
// publico dele. Mandamos pacotes pra la por alguns segundos, o
// que abre o nosso roteador pro HELLO dele entrar.
// ============================================================

void ApplyInviteReply(
    const std::string& text)
{
    ViewerReply reply;

    std::string status;

    bool ok = false;

    if (!LooksLikeViewerReply(text))
    {
        status =
            "Isso não parece uma resposta. Ela começa com "
            "SPV1.";
    }
    else if (!DecodeViewerReply(text, reply))
    {
        status =
            "Resposta incompleta ou alterada. Peça para a "
            "pessoa copiar de novo.";
    }
    else
    {
        std::string ip =
            FormatIpv4(reply.publicIp);

        status =
            "Resposta aceita: abrindo caminho para " +
            ip +
            ".";

        ok = true;

        std::cout
            << "Resposta de convite aceita: "
            << ip
            << "\n";

        // Repete por alguns segundos, em thread propria, pra
        // interface nao travar.
        std::thread(
            [ip, reply]
            {
                for (int i = 0; i < 8; ++i)
                {
                    g_udpServer.PunchTo(
                        ip,
                        reply.publicVideoPort
                    );

                    g_udpAudioServer.PunchTo(
                        ip,
                        reply.publicAudioPort
                    );

                    std::this_thread::sleep_for(
                        std::chrono::seconds(2)
                    );
                }
            }
        ).detach();
    }

    std::lock_guard<std::mutex> lock(g_textMutex);

    g_replyStatus = status;

    g_replyOk = ok;
}


// ============================================================
// Acoes da tela inicial
// ============================================================

// Passa a qualidade/FPS escolhidos na tela pro encoder.
// Durante a transmissao, pede pra reiniciar o encoder (o
// receiver percebe a resolucao nova sozinho e se ajusta).
void ApplyQualitySelection()
{
    static const uint32_t heights[] =
        { 480, 720, 1080, 0 };

    static const uint32_t frameRates[] =
        { 60, 30, 15 };

    uint32_t height =
        heights[g_qualityIndex >= 0 && g_qualityIndex < 4
            ? g_qualityIndex
            : 3];

    uint32_t fps =
        frameRates[g_fpsIndex >= 0 && g_fpsIndex < 3
            ? g_fpsIndex
            : 0];

    bool changed =
        height != g_targetOutputHeight.load() ||
        fps != g_targetFps.load();

    g_targetOutputHeight = height;

    g_targetFps = fps;

    std::cout
        << "Qualidade selecionada: "
        << (height > 0
            ? std::to_string(height) + "p"
            : std::string("nativa"))
        << " @ "
        << fps
        << " FPS\n";

    if (changed &&
        g_captureRunning)
    {
        g_encoderRestartRequested = true;
    }
}


void BeginStreaming()
{
    if (g_state != State::Setup)
        return;

    // Ao voltar do seletor pra esta tela, as escolhas podem
    // mudar (valem pra proxima captura), mas a sessao ja
    // criada continua a mesma.

    ApplyQualitySelection();

    // Indice 0 da lista = padrao do Windows (id vazio).
    if (g_audioIndex >= 1 &&
        g_audioIndex <=
            static_cast<int>(g_audioDevices.size()))
    {
        g_audioCapture.SelectDevice(
            g_audioDevices[g_audioIndex - 1].id
        );
    }
    else
    {
        g_audioCapture.SelectDevice(
            std::wstring()
        );
    }

    if (!g_sessionStarted.exchange(true))
    {
        std::thread(
            StartStreamingWorker
        ).detach();
    }

    OpenPicker();
}


std::string QualityLabel()
{
    uint32_t target =
        g_targetOutputHeight.load();

    uint32_t fps =
        g_targetFps.load();

    uint32_t height =
        target > 0
        ? target
        : g_captureHeight;

    return
        (target > 0
            ? std::to_string(target) + "p"
            : std::string("nativa")) +
        " · " +
        std::to_string(fps) +
        " FPS · " +
        std::to_string(
            SendBitrateMbps(height, fps)) +
        " Mbps" +
        (BitrateReducedByNetwork() ? " (reduzido pela rede)" : "");
}


// ============================================================
// Desenho + acoes de um frame
// ============================================================

void DrawUi(
    ClientScreenActions& actions)
{
    State state = g_state.load();

    if (state == State::FfmpegProblem)
    {
        std::string problem;

        {
            std::lock_guard<std::mutex> lock(g_textMutex);

            problem = g_ffmpegProblem;
        }

        DrawClientFfmpegProblemScreen(
            problem,
            actions
        );

        return;
    }

    if (state == State::Picking)
    {
        ClientPickerModel model;

        model.monitors = &g_monitorEntries;
        model.windows = &g_windowEntries;
        model.liveSlots = &g_liveSlots;
        model.windowAudioOnly = &g_windowAudioOnly;
        model.windowAudioSupported = g_windowAudioSupported;
        model.showBorder =
            g_captureBorderSupported ? &g_showCaptureBorder : nullptr;
        model.switching = g_captureRunning;
        model.error = g_pickerError;
        model.offerAdmin =
            g_captureAccessDenied &&
            !g_pickerError.empty();

        bool showBorder = g_showCaptureBorder;

        DrawClientPickerScreen(
            model,
            actions
        );

        if (g_showCaptureBorder != showBorder)
        {
            SetCaptureBorderHidden(!g_showCaptureBorder);
        }

        return;
    }

    if (state == State::Setup)
    {
        ClientSetupModel model;

        model.audioDevices = &g_audioDeviceNames;
        model.qualityIndex = &g_qualityIndex;
        model.fpsIndex = &g_fpsIndex;
        model.audioIndex = &g_audioIndex;
        model.busy = false;

        // Numa sala da pra voltar sempre que nao estiver
        // capturando (a sessao criada e descartada); fora dela,
        // so antes de criar a sessao.
        model.canGoBack =
            g_roomMode
            ? !g_captureRunning && !g_sessionPending
            : !g_sessionStarted;

        {
            std::lock_guard<std::mutex> lock(g_textMutex);

            model.status = g_status;
        }

        DrawClientSetupScreen(
            model,
            actions
        );

        return;
    }

    ClientLiveModel model;

    model.sessionPending = g_sessionPending;

    model.sessionCode =
        g_signalingHost.GetCode();

    model.sharingLabel = g_sharingLabel;

    model.windowAudioOnly =
        g_audioCapture.IsCapturingProcess();

    {
        std::lock_guard<std::mutex> lock(g_textMutex);

        model.sessionStatus = g_status;
        model.invite = g_inviteText;
        model.localIp = g_localIp;
        model.replyStatus = g_replyStatus;
        model.replyOk = g_replyOk;
    }

    model.viewers =
        static_cast<int>(g_udpServer.GetViewerCount());

    model.maxViewers =
        static_cast<int>(MAX_VIEWERS);

    model.capturing = g_captureRunning;
    model.captureWidth = g_captureWidth;
    model.captureHeight = g_captureHeight;
    model.qualityLabel = QualityLabel();
    model.qualityIndex = &g_qualityIndex;
    model.fpsIndex = &g_fpsIndex;
    model.inRoom = g_roomMode;
    model.roomPreview = g_roomMode ? &g_roomPreviewUi : nullptr;
    model.showBorder =
        g_captureBorderSupported ? &g_showCaptureBorder : nullptr;
    model.canStop = !g_sessionPending;

    // Upload estimado: uma copia do video por pessoa, mais ~8%
    // de cabecalhos, criptografia e reenvios.
    if (model.viewers > 0)
    {
        uint32_t target =
            g_targetOutputHeight.load();

        uint32_t height =
            target > 0
            ? target
            : (g_captureHeight > 0 ? g_captureHeight : 1080);

        double perViewer =
            SendBitrateMbps(height, g_targetFps.load()) * 1.08;

        int total =
            static_cast<int>(perViewer * model.viewers + 0.5);

        model.uploadLabel =
            "Upload estimado: ~" +
            std::to_string(total) +
            " Mbps";

        model.uploadWarning =
            total > 40;
    }
    model.windowClosed = g_windowGoneAt != 0;

    if (model.windowClosed)
    {
        ULONGLONG elapsed = GetTickCount64() - g_windowGoneAt;

        model.closedSecondsLeft =
            elapsed >= WINDOW_GONE_STOP_MS
            ? 0
            : static_cast<int>((WINDOW_GONE_STOP_MS - elapsed + 999) / 1000);
    }

    model.blackCapture =
        !model.windowClosed &&
        !g_blackCaptureDismissed &&
        CaptureLooksBlack();

    model.symmetricNat = g_symmetricNat;
    model.replyInput = g_replyInput;
    model.replyInputSize = sizeof(g_replyInput);

    model.audioDevices = &g_audioDeviceNames;
    model.audioIndex = &g_audioIndex;

    if (g_roomMode)
    {
        model.roomPanelOpen = &g_roomPanelOpen;
        model.anchorX = g_roomPanelX;
        model.anchorY = g_roomPanelY;
        model.hidden = g_roomPanelHidden;
    }

    bool showBorder = g_showCaptureBorder;

    DrawClientLiveScreen(
        model,
        actions
    );

    if (g_showCaptureBorder != showBorder)
    {
        SetCaptureBorderHidden(!g_showCaptureBorder);
    }
}

} // namespace


// ============================================================
// Configuracoes salvas (ver app_settings.h)
// ============================================================

AppSettings& ClientSettings()
{
    static AppSettings settings(L"client.ini");

    return settings;
}


int ClampIndex(
    int value,
    int count)
{
    return
        value >= 0 && value < count
        ? value
        : 0;
}


// Depois de montar a lista de dispositivos de som.
void LoadClientSettings()
{
    AppSettings& settings =
        ClientSettings();

    g_qualityIndex =
        ClampIndex(settings.GetInt(L"Qualidade", 3), 4);

    g_fpsIndex =
        ClampIndex(settings.GetInt(L"FPS", 0), 3);

    // Som: guardado pelo id do dispositivo (a posicao na lista
    // muda quando se pluga/despluga um fone).
    std::wstring deviceId =
        settings.GetString(L"DispositivoSom", L"");

    g_audioIndex = 0;

    for (size_t i = 0; i < g_audioDevices.size(); ++i)
    {
        if (!deviceId.empty() &&
            g_audioDevices[i].id == deviceId)
        {
            g_audioIndex = static_cast<int>(i) + 1;

            break;
        }
    }

    if (g_windowAudioSupported)
    {
        g_windowAudioOnly =
            settings.GetInt(L"SomSoDaJanela", 1) != 0;
    }

    g_roomPreviewUi =
        settings.GetInt(L"PreviaNaSala", 1) != 0;

    if (g_captureBorderSupported)
    {
        g_showCaptureBorder =
            settings.GetInt(L"BordaDaCaptura", 1) != 0;

        SetCaptureBorderHidden(!g_showCaptureBorder);
    }

    g_roomPreview = g_roomPreviewUi;
}


// Chamada a cada frame: grava so quando algo mudou e ficou
// parado por meio segundo.
void SaveClientSettingsIfChanged()
{
    struct Saved
    {
        int quality;
        int fps;
        int audio;
        bool windowAudio;
        bool border;

        bool operator==(const Saved&) const = default;
    };

    static SaveWhenSettled<Saved> saver;

    if (!saver.ShouldSave({
            g_qualityIndex,
            g_fpsIndex,
            g_audioIndex,
            g_windowAudioOnly,
            g_showCaptureBorder }))
    {
        return;
    }

    const Saved& saved = saver.Value();

    AppSettings& settings =
        ClientSettings();

    settings.SetInt(L"Qualidade", saved.quality);
    settings.SetInt(L"FPS", saved.fps);

    settings.SetString(
        L"DispositivoSom",
        saved.audio >= 1 &&
        saved.audio <= static_cast<int>(g_audioDevices.size())
            ? g_audioDevices[saved.audio - 1].id
            : std::wstring());

    if (g_windowAudioSupported)
    {
        settings.SetInt(
            L"SomSoDaJanela",
            saved.windowAudio ? 1 : 0);
    }

    if (g_captureBorderSupported)
    {
        settings.SetInt(
            L"BordaDaCaptura",
            saved.border ? 1 : 0);
    }
}


// ============================================================
// ClientUiInit / Shutdown
// ============================================================

void ClientUiInit(
    HWND hwnd,
    ID3D11Device* device,
    ID3D11DeviceContext* context)
{
    g_hwnd = hwnd;

    ClientViewInit(
        device,
        context);

    // Som so da janela: so existe no Windows 11 em diante.
    // Quando existe, ja vem marcado (e o que normalmente se
    // quer ao compartilhar uma janela).
    g_windowAudioSupported =
        SupportsPerWindowAudio();

    g_windowAudioOnly =
        g_windowAudioSupported;

    g_captureBorderSupported =
        CaptureBorderToggleSupported();


    // Dispositivos de som pra lista da tela inicial.
    AudioCapture::ListDevices(g_audioDevices);

    g_audioDeviceNames.clear();

    g_audioDeviceNames.push_back("Padrão do Windows");

    for (const AudioOutputDevice& device : g_audioDevices)
    {
        g_audioDeviceNames.push_back(device.name);
    }

    // Escolhas da ultima vez (qualidade, FPS, som).
    LoadClientSettings();

    // O encoder de video e um ffmpeg.exe: sem ele nao ha
    // transmissao, entao a interface abre direto na tela que
    // explica como resolver.
    std::string problem;

    if (!CheckFfmpegAvailable(problem))
    {
        std::cout
            << "Problema com o ffmpeg: "
            << problem
            << "\n";

        g_ffmpegProblem = problem;

        g_state = State::FfmpegProblem;
    }
}




// ============================================================
// StopSharingInternal
// ============================================================
//
// "Parar de transmitir": encerra a captura e a sessao, esquece
// quem estava assistindo e volta pra tela de opcoes. O motor
// (portas, threads, encoder) continua ligado.
// ============================================================

void StopSharingInternal()
{
    // A sessao ainda esta sendo criada numa thread: parar agora
    // deixaria uma sessao orfa no servidor.
    if (g_sessionPending)
        return;

    std::cout
        << "\nTransmissao encerrada (Parar de transmitir).\n";

    StopCapture();

    g_signalingHost.Stop();

    g_udpServer.ClearViewers();
    g_udpAudioServer.ClearViewers();

    g_udpServer.SetAllowAnonymous(false);
    g_udpAudioServer.SetAllowAnonymous(false);

    g_inviteMode = false;

    {
        std::lock_guard<std::mutex> lock(g_textMutex);

        g_inviteText.clear();
        g_replyStatus.clear();
        g_status.clear();
    }

    {
        std::lock_guard<std::mutex> lock(g_displayMutex);

        g_displayPixels.clear();
        g_displayWidth = 0;
        g_displayHeight = 0;
    }

    ClientViewClearPreview();

    g_sharingLabel.clear();

    g_pickerError.clear();

    g_sessionStarted = false;

    g_state = State::Setup;
}


// ============================================================
// ClientUiDrawFrame
// ============================================================
//
// Um frame do modo Transmitir, dentro do frame da interface do
// programa: previa ao fundo, telas por cima, e o que foi
// clicado.
// ============================================================

void ClientUiDrawFrame(
    bool& outGoHome,
    bool panelOnly = false,
    bool* outOpenShareView = nullptr)
{
    ClientViewNewFrame();

    ApplyThumbnailsIfReady();

    // Saiu do seletor: as miniaturas nao servem mais (libera a
    // memoria delas).
    static bool hadThumbnails = false;

    if (g_state == State::Picking)
    {
        hadThumbnails = true;
    }
    else if (hadThumbnails)
    {
        hadThumbnails = false;

        ClientViewClearThumbnails();

        g_thumbnailBatch.reset();

        g_thumbnailsApplied = true;

        for (PickerEntry& entry : g_monitorEntries)
            entry.thumbnail = nullptr;

        for (PickerEntry& entry : g_windowEntries)
            entry.thumbnail = nullptr;
    }

    // --------------------------------------------------------
    // Previa da tela compartilhada, no maximo ~10x por segundo:
    // e so um espelho pra conferencia, nao precisa (nem deve)
    // gastar CPU/GPU copiando 60 telas inteiras por segundo.
    // --------------------------------------------------------

    static ULONGLONG lastPreviewTime = 0;

    ULONGLONG now = GetTickCount64();

    if (now - lastPreviewTime >= 100)
    {
        lastPreviewTime = now;

        std::lock_guard<std::mutex> lock(g_displayMutex);

        size_t needed =
            static_cast<size_t>(g_displayWidth) *
            g_displayHeight *
            4;

        if (needed > 0 &&
            g_displayPixels.size() >= needed)
        {
            ClientViewSetPreview(
                g_displayPixels.data(),
                g_displayWidth,
                g_displayHeight
            );
        }
        else
        {
            ClientViewClearPreview();
        }
    }


    SaveClientSettingsIfChanged();

    ClientScreenActions actions;

    g_liveSlots.clear();

    if (panelOnly)
    {
        // Na lista da sala: so o painel das opcoes, por cima, e so
        // transmitindo (sem a previa ao fundo nem as outras telas).
        if (g_state == State::Live)
        {
            DrawUi(actions);
        }
    }
    else
    {
        ClientViewDrawBackground();

        // Numa sala, sem tela de opcoes antes: vai direto escolher
        // o que transmitir (qualidade, FPS e som ficam no painel da
        // transmissao, com as escolhas salvas da ultima vez).
        if (g_roomMode &&
            g_state == State::Setup &&
            !g_captureRunning)
        {
            BeginStreaming();
        }

        DrawUi(actions);
    }

    // Seletor aberto: previas ao vivo das janelas.
    if (g_state == State::Picking && !panelOnly)
    {
        UpdateLiveThumbnails();
    }

    // "Trocar o que esta sendo compartilhado" na lista da sala: o
    // seletor fica na tela da transmissao.
    if (panelOnly && actions.openPicker && outOpenShareView)
    {
        *outOpenShareView = true;
    }

    outGoHome =
        actions.goHome;

    // Saindo das telas do modo numa sala antes de escolher o que
    // compartilhar: a sessao criada nao serve pra nada.
    if (actions.goHome &&
        g_roomMode &&
        g_sessionStarted &&
        !g_captureRunning)
    {
        StopSharingInternal();
    }

    if (actions.stopSharing)
    {
        StopSharingInternal();

        // Na sala, volta pra lista; fora dela, fica na tela de
        // opcoes (com "Voltar" pro inicio).
        if (g_roomMode)
        {
            outGoHome = true;
        }
    }


    // --------------------------------------------------------
    // O que o usuario pediu neste frame
    // --------------------------------------------------------

    if (actions.start)
    {
        BeginStreaming();
    }

    if (actions.roomPreviewChanged)
    {
        g_roomPreview = g_roomPreviewUi;

        ClientSettings().SetInt(
            L"PreviaNaSala", g_roomPreviewUi ? 1 : 0);
    }

    if (actions.qualityChanged)
    {
        ApplyQualitySelection();
    }

    if (actions.audioChanged)
    {
        g_audioCapture.SelectDevice(
            g_audioIndex >= 1 &&
            g_audioIndex <= static_cast<int>(g_audioDevices.size())
            ? g_audioDevices[g_audioIndex - 1].id
            : std::wstring());

        g_audioRestartRequested = true;
    }

    if (actions.openPicker)
    {
        OpenPicker();
    }

    if (actions.refreshPicker)
    {
        g_pickerError.clear();

        RefreshPickerLists();
    }

    // Na sala, desistir antes da primeira escolha volta pra
    // lista (a sessao criada e descartada).
    if (actions.cancelPicker &&
        g_roomMode &&
        !g_captureRunning)
    {
        StopSharingInternal();

        outGoHome = true;
    }
    else if (actions.cancelPicker)
    {
        // Ja transmitindo: volta pra transmissao. Antes da
        // primeira escolha: volta pras opcoes.
        g_state =
            g_captureRunning
            ? State::Live
            : State::Setup;
    }

    if (actions.pickMonitor >= 0 &&
        actions.pickMonitor <
            static_cast<int>(g_monitors.size()))
    {
        // Copia: PickTarget pode atualizar a lista.
        CaptureTarget target =
            g_monitors[actions.pickMonitor];

        PickTarget(target);
    }

    if (actions.pickWindow >= 0 &&
        actions.pickWindow <
            static_cast<int>(g_windows.size()))
    {
        CaptureTarget target =
            g_windows[actions.pickWindow];

        PickTarget(target);
    }

    if (actions.dismissBlackCapture)
    {
        g_blackCaptureDismissed = true;
    }

    // Janela preta: troca pra tela (monitor) onde ela esta.
    if (actions.captureWholeScreen)
    {
        HWND window = CaptureWindowHandle();

        HMONITOR monitor =
            window
            ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
            : nullptr;

        bool picked = false;

        for (const CaptureTarget& target : ListCaptureMonitors())
        {
            if (target.monitor == monitor)
            {
                CaptureTarget copy = target;

                PickTarget(copy);

                picked = true;

                break;
            }
        }

        // (Nao achou a tela: deixa escolher.)
        if (!picked)
        {
            OpenPicker();
        }
    }

    if (actions.applyReply)
    {
        ApplyInviteReply(
            std::string(g_replyInput)
        );
    }

    if (actions.relaunchAsAdmin)
    {
        RelaunchAsAdmin();
    }

    if (actions.openDownloadPage)
    {
        ShellExecuteW(
            nullptr,
            L"open",
            L"https://www.gyan.dev/ffmpeg/builds/",
            nullptr,
            nullptr,
            SW_SHOWNORMAL
        );
    }

    if (actions.recheckFfmpeg)
    {
        std::string again;

        if (CheckFfmpegAvailable(again))
        {
            g_state = State::Setup;
        }
        else
        {
            std::lock_guard<std::mutex> lock(g_textMutex);

            g_ffmpegProblem = again;
        }
    }
}


// ============================================================
// sender.h - o que o programa usa
// ============================================================

namespace
{

bool g_open = false;

bool g_engineFailed = false;

} // namespace


bool Open(
    HWND hwnd,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    std::string& outError)
{
    if (g_open)
        return true;

    if (g_engineFailed)
    {
        outError =
            "O modo Transmitir não conseguiu iniciar. Veja o "
            "colae.log.";

        return false;
    }

    if (!EngineStart())
    {
        g_engineFailed = true;

        EngineStop();

        outError =
            "Não foi possível iniciar a transmissão (Direct3D "
            "ou criptografia). Atualize o driver da placa de "
            "vídeo e tente de novo.";

        return false;
    }

    ClientUiInit(
        hwnd,
        device,
        context);

    g_open = true;

    return true;
}


void Draw(
    bool& outGoHome)
{
    outGoHome = false;

    if (!g_open)
        return;

    ClientUiDrawFrame(
        outGoHome);
}


void DrawOptionsPanel(
    bool& outGoHome,
    bool& outOpenShareView)
{
    outGoHome = false;
    outOpenShareView = false;

    if (!g_open)
        return;

    ClientUiDrawFrame(outGoHome, true, &outOpenShareView);
}


// A cada frame: a janela compartilhada ainda existe? Fechou (ou
// sumiu, ex.: foi pra bandeja): pausa com o aviso, e encerra
// sozinha depois de alguns segundos.
static void CheckSharedWindow()
{
    HWND window = CaptureWindowHandle();

    bool gone =
        window != nullptr &&
        (!IsWindow(window) || !IsWindowVisible(window));

    ULONGLONG now = GetTickCount64();

    if (!gone)
    {
        // Voltou (ex.: saiu da bandeja): a captura continua sozinha.
        if (g_windowGoneAt != 0)
        {
            std::cout << "A janela compartilhada voltou.\n";
        }

        g_windowGoneAt = 0;

        return;
    }

    if (g_windowGoneAt == 0)
    {
        std::cout << "A janela compartilhada foi fechada: transmissao pausada.\n";

        g_windowGoneAt = now;
        g_pausedFrameSentAt = 0;
    }

    // Quem chegar agora tambem ve o aviso (e o encoder manda
    // quadros-chave de novo).
    if (now - g_pausedFrameSentAt >= 500)
    {
        g_pausedFrameSentAt = now;

        SubmitPausedFrame();
    }

    // Escolhendo outra: o tempo nao corre.
    if (g_state == State::Picking)
    {
        g_windowGoneAt = now;

        return;
    }

    if (now - g_windowGoneAt >= WINDOW_GONE_STOP_MS &&
        !g_sessionPending)
    {
        std::cout << "Ninguem escolheu outra janela: encerrando a transmissao.\n";

        g_windowGoneAt = 0;

        StopSharingInternal();

        g_autoStopped = true;
    }
}


bool TakeAutoStopped()
{
    bool stopped = g_autoStopped;

    g_autoStopped = false;

    return stopped;
}


void EndFrame()
{
    if (g_open && g_captureRunning)
    {
        CheckSharedWindow();
    }
    else
    {
        g_windowGoneAt = 0;
    }

    // O seletor nao foi desenhado neste frame (outra tela, janela
    // escondida...): tira as previas ao vivo de cima.
    if (g_liveThumbsFrame != ImGui::GetFrameCount())
    {
        ClearLiveThumbnails();
    }
}


bool RoomPreviewEnabled()
{
    return g_roomPreview;
}


bool CaptureRoomThumbnail(
    std::vector<uint8_t>& outJpeg)
{
    outJpeg.clear();

    std::vector<uint8_t> reduced;

    int width = 0;
    int height = 0;

    {
        std::lock_guard<std::mutex> lock(g_displayMutex);

        size_t needed =
            static_cast<size_t>(g_displayWidth) * g_displayHeight * 4;

        if (needed == 0 || g_displayPixels.size() < needed)
            return false;

        ImageDownscaleBgra(
            g_displayPixels.data(),
            static_cast<int>(g_displayWidth),
            static_cast<int>(g_displayHeight),
            static_cast<int>(g_displayWidth * 4),
            320,
            180,
            reduced,
            width,
            height);
    }

    return ImageEncodeJpeg(reduced.data(), width, height, 0.7f, outJpeg);
}


bool IsLive()
{
    return
        g_open &&
        g_state == State::Live;
}


void SetRoomMode(
    bool inRoom)
{
    g_roomMode = inRoom;
}


bool GetPublishInfo(
    std::string& outSessionCode,
    std::string& outSessionToken,
    std::string& outLabel)
{
    if (!g_open ||
        g_state != State::Live ||
        !g_captureRunning)
    {
        return false;
    }

    outSessionCode = g_signalingHost.GetCode();

    outSessionToken = g_signalingHost.GetToken();

    outLabel = g_sharingLabel;

    return
        !outSessionCode.empty() &&
        !outSessionToken.empty();
}


void StopSharing()
{
    if (g_open)
    {
        StopSharingInternal();
    }
}


void SetPreviewRightInset(
    float inset)
{
    ClientViewSetRightInset(inset);
}


bool RoomPanelOpen()
{
    return g_roomPanelOpen;
}


void SetRoomPanelOpen(
    bool open)
{
    g_roomPanelOpen = open;
}


void SetRoomPanelAnchor(
    float centerX,
    float bottomY,
    bool hidden)
{
    g_roomPanelX = centerX;
    g_roomPanelY = bottomY;
    g_roomPanelHidden = hidden;
}


int ViewerCount()
{
    return
        g_open
        ? static_cast<int>(g_udpServer.GetViewerCount())
        : 0;
}


void Shutdown()
{
    if (!g_open)
        return;

    EngineStop();

    ClientViewShutdown();

    g_open = false;
}

} // namespace sender
