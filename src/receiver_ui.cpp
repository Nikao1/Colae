// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "receiver_internal.h"


// ============================================================
// DrawVideoOverlay
// ============================================================
//
// Painel sobre o video (volume, preencher, tela cheia...):
// aparece quando o mouse mexe e some sozinho depois de uns
// segundos parado. Numa sala, mostra quem transmite e
// "Voltar para a sala".
// ============================================================

// ------------------------------------------------------------
// Sala sobre o video (ou transmitindo): painel lateral com
// abas Pessoas/Chat (empurra o video) e barra de icones
// embaixo que aparece com o mouse perto da borda (fade).
// ------------------------------------------------------------

// Animacoes (0..1): painel abrindo/fechando e barra.
float g_sideProgress = 0.0f;
float g_barAlpha = 0.0f;

// Mouse na barra / popover aberto no ultimo frame (mantem
// visivel).
bool g_barHovered = false;

// Tab: esconde barra e painel pra ver so a transmissao.
bool g_controlsHidden = false;

// Largura (pixels) do video ocupada pelo painel lateral: o
// video encolhe pra esquerda em vez de ficar por baixo.
float g_videoRightInset = 0.0f;

// Ultima aba mostrada (o painel fecha animando com ela).
int g_sideTab = 0;


void OpenSidePanel(int tab)
{
    g_peopleOpen = tab == 0;
    g_videoChatOpen = tab == 1;

    g_chatFocus = tab == 1;

    g_controlsHidden = false;
}


void CloseSidePanel()
{
    g_peopleOpen = false;
    g_videoChatOpen = false;
}


// Anda value ate target: inTime segundos pra subir, outTime
// pra descer (linear; quem usa suaviza).
float Approach(float value, float target, float dt, float inTime, float outTime)
{
    if (value < target)
    {
        return (std::min)(target, value + dt / inTime);
    }

    return (std::max)(target, value - dt / outTime);
}


float SmoothStep01(float x)
{
    x = (std::max)(0.0f, (std::min)(1.0f, x));

    return x * x * (3.0f - 2.0f * x);
}


// ------------------------------------------------------------
// Status de cada pessoa: recado + com quem a voz dela conecta
//
// Texto livre, trancado com a chave da sala (o servidor nao le):
//
//   v1
//   <recado>
//   <id>=<c|f|w|x>,<id>=...
//
// c = conectado, f = conectado mas fraco (ping alto / perda),
// w = conectando, x = sem conexao, r = sem ligacao direta mas
// ouvindo pela ponte de alguem. So as pessoas na voz.
// ------------------------------------------------------------


ParsedStatus ParseStatus(
    const std::string& text)
{
    ParsedStatus parsed;

    if (text.compare(0, 3, "v1\n") != 0)
        return parsed;

    size_t noteEnd = text.find('\n', 3);

    parsed.note = text.substr(3, noteEnd == std::string::npos ? std::string::npos : noteEnd - 3);

    if (noteEnd == std::string::npos)
        return parsed;

    std::string links = text.substr(noteEnd + 1);

    parsed.hasLinks = !links.empty();

    size_t start = 0;

    while (start < links.size())
    {
        size_t comma = links.find(',', start);

        std::string item =
            links.substr(start, comma == std::string::npos ? std::string::npos : comma - start);

        size_t equal = item.find('=');

        if (equal != std::string::npos && equal + 1 < item.size())
        {
            parsed.links[item.substr(0, equal)] = item[equal + 1];
        }

        if (comma == std::string::npos)
            break;

        start = comma + 1;
    }

    return parsed;
}


// Monta e publica o status desta pessoa (chamado a cada frame na
// sala; o RoomClient so manda quando muda, no maximo a cada 3 s).
void PublishMyStatus(
    const RoomState& state)
{
    std::string links;

    if (g_voice.IsJoined())
    {
        std::string myId = g_room.GetMemberId();

        for (const RoomMember& member : state.members)
        {
            if (member.id == myId || member.voiceSession.empty())
                continue;

            VoiceChannel::LinkInfo link = g_voice.GetLinkInfo(member.id);

            char code = 0;

            switch (link.state)
            {
            case VoiceChannel::LinkInfo::State::Connected:
                code =
                    link.rttMs >= 250 || link.lossPercent >= 5 ? 'f' : 'c';
                break;

            case VoiceChannel::LinkInfo::State::Connecting:
                code = 'w';
                break;

            case VoiceChannel::LinkInfo::State::Lost:
                code = 'x';
                break;

            case VoiceChannel::LinkInfo::State::Relayed:
                code = 'r';
                break;

            default:
                break;
            }

            if (code == 0)
                continue;

            if (!links.empty())
                links += ",";

            links += member.id + "=" + code;
        }
    }

    if (g_myNote.empty() && links.empty())
    {
        g_room.SetStatus(std::string());

        return;
    }

    g_room.SetStatus("v1\n" + g_myNote + "\n" + links);
}


// Ponte de voz: decide, pelo status de todos, quem ESTA pessoa
// repassa pra quem. Pra cada A que nao ouve B direto (x ou r),
// a ponte e quem A ouve direto e que ouve B direto - se forem
// varios, o de menor id (todo mundo chega na mesma escolha).
void UpdateVoiceRelays(
    const RoomState& state)
{
    std::vector<std::pair<std::string, std::string>> pairs;

    if (!g_voice.IsJoined())
    {
        g_voice.SetRelays(pairs);

        return;
    }

    std::string myId = g_room.GetMemberId();

    std::map<std::string, ParsedStatus> statuses;

    for (const RoomMember& member : state.members)
    {
        if (!member.voiceSession.empty())
        {
            statuses[member.id] = ParseStatus(member.status);
        }
    }

    auto code =
        [&](const std::string& from, const std::string& to)
        {
            auto status = statuses.find(from);

            if (status == statuses.end())
                return '\0';

            auto found = status->second.links.find(to);

            return found == status->second.links.end() ? '\0' : found->second;
        };

    auto direct =
        [](char c) { return c == 'c' || c == 'f'; };

    for (const auto& a : statuses)
    {
        for (const auto& b : statuses)
        {
            if (a.first == b.first || a.first == myId || b.first == myId)
                continue;

            char ab = code(a.first, b.first);

            if (ab != 'x' && ab != 'r')
                continue;

            std::string chosen;

            for (const auto& m : statuses)
            {
                if (m.first == a.first || m.first == b.first)
                    continue;

                if (direct(code(a.first, m.first)) &&
                    direct(code(m.first, b.first)))
                {
                    chosen = m.first;

                    break; // (o map ja vem em ordem de id)
                }
            }

            if (chosen == myId)
            {
                pairs.emplace_back(b.first, a.first);
            }
        }
    }

    g_voice.SetRelays(pairs);
}


// "Conectado com Ana e Bia" / "Sem conexão com Caio", do status
// dessa pessoa (vazio = ela nao informou - ex.: versao antiga).
std::string LinkSummary(
    const RoomState& state,
    const RoomMember& person,
    const ParsedStatus& status,
    const std::string& myId)
{
    if (!status.hasLinks)
        return std::string();

    std::vector<std::string> ok;
    std::vector<std::string> trying;
    std::vector<std::string> none;

    for (const RoomMember& other : state.members)
    {
        if (other.id == person.id || other.voiceSession.empty())
            continue;

        auto found = status.links.find(other.id);

        if (found == status.links.end())
            continue;

        std::string name = other.id == myId ? "você" : other.name;

        if (found->second == 'c' || found->second == 'f' || found->second == 'r')
            ok.push_back(name);
        else if (found->second == 'w')
            trying.push_back(name);
        else
            none.push_back(name);
    }

    auto join =
        [](const std::vector<std::string>& names)
        {
            std::string text;

            for (size_t i = 0; i < names.size(); ++i)
            {
                if (i > 0)
                    text += i + 1 == names.size() ? " e " : ", ";

                text += names[i];
            }

            return text;
        };

    std::string summary;

    auto line =
        [&](const char* label, const std::vector<std::string>& names)
        {
            if (names.empty())
                return;

            if (!summary.empty())
                summary += "\n";

            summary += label + join(names);
        };

    line("Conectado com ", ok);
    line("Conectando com ", trying);
    line("Sem conexão com ", none);

    return summary;
}


// Pessoas e voz do painel lateral (video, transmitindo e lista
// da sala).
void FillSidePeople(
    const RoomState& state,
    PeoplePanelModel& people)
{
    std::string myId = g_room.GetMemberId();

    for (const RoomMember& member : state.members)
    {
        PeopleEntry entry;

        entry.name = member.name;
        entry.isMe = member.id == myId;

        for (const RoomPresenter& presenter : state.presenters)
        {
            if (presenter.memberId == member.id)
            {
                entry.live = true;
            }
        }

        entry.voice = MemberVoiceState(member, entry.isMe);
        entry.speakAmount = SpeakAmount(member.id);
        entry.avatar = MemberAvatar(member.id);
        entry.volume = g_voice.PeerVolume(member.id);

        ParsedStatus status = ParseStatus(member.status);

        entry.note = entry.isMe ? g_myNote : status.note;

        // A sua conexao com ela (os dois na voz).
        if (!entry.isMe &&
            g_voice.IsJoined() &&
            !member.voiceSession.empty())
        {
            VoiceChannel::LinkInfo link = g_voice.GetLinkInfo(member.id);

            switch (link.state)
            {
            case VoiceChannel::LinkInfo::State::Connecting: entry.link = 1; break;
            case VoiceChannel::LinkInfo::State::Connected: entry.link = 2; break;
            case VoiceChannel::LinkInfo::State::Lost: entry.link = 3; break;
            case VoiceChannel::LinkInfo::State::Relayed:
            {
                entry.link = 2;

                for (const RoomMember& other : state.members)
                {
                    if (other.id == link.via)
                        entry.via = other.name;
                }

                if (entry.via.empty())
                    entry.via = "?";

                break;
            }
            default: break;
            }

            entry.rttMs = link.rttMs;
            entry.lossPercent = link.lossPercent;
        }

        if (!entry.isMe && !member.voiceSession.empty())
        {
            entry.linkSummary = LinkSummary(state, member, status, myId);
        }

        people.people.push_back(entry);
    }

    people.noteInput = g_noteInput;
    people.noteInputSize = sizeof(g_noteInput);

    people.voiceJoined = g_voice.IsJoined();
    people.voiceJoining = g_voice.IsJoining();
    people.voiceMuted = g_voice.IsMuted();
    people.voiceTransmitting = g_voice.IsTransmitting();
    people.micLevel = g_voice.MicLevel();
    people.pttKey = ShortcutName(SHORTCUT_PUSH_TO_TALK);
    people.muteKey = ShortcutName(SHORTCUT_TOGGLE_MIC);
    people.voiceError = g_voice.ErrorText();
}


// O que a pessoa fez nas pessoas/voz do painel lateral.
void ApplySidePeople(
    const RoomState& state,
    const PeoplePanelActions& people)
{
    if (people.voiceJoin)
    {
        StartVoice();
    }

    if (people.voiceLeave)
    {
        g_voice.Leave();
    }

    if (people.toggleMute)
    {
        g_voice.SetMuted(!g_voice.IsMuted());
    }

    if (people.volumeMember >= 0 &&
        people.volumeMember < static_cast<int>(state.members.size()))
    {
        g_voice.SetPeerVolume(
            state.members[people.volumeMember].id,
            people.volumeValue);
    }

    if (people.retryMember >= 0 &&
        people.retryMember < static_cast<int>(state.members.size()))
    {
        g_voice.RestartPeer(state.members[people.retryMember].id);
    }

    if (people.openShortcuts)
    {
        OpenSettings(SETTINGS_TAB_SHORTCUTS);
    }

    // Recado
    if (people.noteOpened)
    {
        strncpy_s(g_noteInput, g_myNote.c_str(), _TRUNCATE);
    }

    if (people.noteSave)
    {
        // Uma linha so, sem espacos sobrando.
        std::string note = g_noteInput;

        for (char& c : note)
        {
            if (c == '\n' || c == '\r') c = ' ';
        }

        size_t first = note.find_first_not_of(' ');
        size_t last = note.find_last_not_of(' ');

        g_myNote =
            first == std::string::npos
            ? std::string()
            : note.substr(first, last - first + 1);
    }

    if (people.noteClear)
    {
        g_myNote.clear();
        g_noteInput[0] = '\0';
    }
}


// Lista da sala: aba escolhida e, em janela estreita, o painel
// aberto por cima (animado).
int g_lobbyTab = 0;
bool g_lobbyPanelOpen = false;
float g_lobbyProgress = 0.0f;


// Janela larga o bastante pra lista + painel lado a lado?
bool LobbyIsWide()
{
    return ImGui::GetIO().DisplaySize.x >= 720.0f * UiScale();
}


// Painel Pessoas/Chat da lista da sala (a direita; preso em
// janela larga, por cima em estreita). Devolve true se a
// pessoa enviou uma mensagem.
bool DrawLobbySidePanel(
    const RoomState& state,
    const std::vector<ChatLine>& chat,
    int unread,
    bool togglePressed)
{
    ImGuiIO& io = ImGui::GetIO();

    bool wide = LobbyIsWide();

    float dt = (std::min)(io.DeltaTime, 0.1f);

    g_lobbyProgress =
        wide
        ? 1.0f
        : Approach(g_lobbyProgress, g_lobbyPanelOpen ? 1.0f : 0.0f, dt, 0.2f, 0.2f);

    RoomSidePanelModel panel;

    FillSidePeople(state, panel.people);

    panel.chat = &chat;
    panel.chatInput = g_chatInput;
    panel.chatInputSize = sizeof(g_chatInput);
    panel.focusChat = g_chatFocus && g_lobbyProgress >= 0.5f;
    panel.tab = g_lobbyTab;
    panel.unreadChat = unread;
    panel.progress = g_lobbyProgress;
    panel.docked = wide;
    panel.showGear = true;
    panel.showPin = false;

    RoomSidePanelActions actions;

    DrawRoomSidePanel(panel, actions);

    if (panel.focusChat)
    {
        g_chatFocus = false;
    }

    // Estreita: clicar fora fecha.
    if (!wide &&
        g_lobbyPanelOpen &&
        !togglePressed &&
        g_lobbyProgress >= 1.0f &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !actions.hovered &&
        !g_settingsOpen &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
        ImGui::IsMousePosValid() &&
        io.MousePos.x < io.DisplaySize.x - RoomSidePanelWidth())
    {
        g_lobbyPanelOpen = false;
    }

    if (actions.setTab >= 0)
    {
        g_lobbyTab = actions.setTab;

        g_chatFocus = actions.setTab == 1;
    }

    if (actions.close)
    {
        g_lobbyPanelOpen = false;
    }

    if (actions.widthChanged)
    {
        ReceiverSettings().SetInt(
            L"LarguraPainel",
            static_cast<int>(RoomSidePanelSavedWidth() + 0.5f));
    }

    if (actions.openVoiceSettings)
    {
        ToggleSettings(SETTINGS_TAB_VOICE);
    }

    ApplySidePeople(state, actions.people);

    return actions.sendChat;
}


// watching: vendo uma transmissao (false = esta pessoa
// transmite). others: outras telas pra trocar.
void DrawRoomControls(
    const RoomState& state,
    bool watching,
    const std::vector<std::string>& others,
    const std::vector<ChatLine>& chat,
    int unread,
    bool chatShortcut,
    bool peopleShortcut,
    RoomControlsResult& out)
{
    ImGuiIO& io = ImGui::GetIO();

    float dt = (std::min)(io.DeltaTime, 0.1f);

    // ---------------- Atalhos ----------------

    if (LocalShortcut(SHORTCUT_TOGGLE_UI))
    {
        g_controlsHidden = !g_controlsHidden;
    }

    if (peopleShortcut)
    {
        if (g_peopleOpen && !g_controlsHidden)
            CloseSidePanel();
        else
            OpenSidePanel(0);
    }

    // Atalho do chat (Enter por padrao) abre o chat.
    if (chatShortcut && (!g_videoChatOpen || g_controlsHidden))
    {
        OpenSidePanel(1);
    }

    bool sideOpen = g_peopleOpen || g_videoChatOpen;

    if (g_peopleOpen) g_sideTab = 0;
    if (g_videoChatOpen) g_sideTab = 1;

    // ---------------- Animacoes ----------------

    g_sideProgress =
        Approach(
            g_sideProgress,
            sideOpen && !g_controlsHidden ? 1.0f : 0.0f,
            dt, 0.2f, 0.2f);

    float sideEased =
        1.0f - (1.0f - g_sideProgress) * (1.0f - g_sideProgress);

    float panelWidth = RoomSidePanelWidth() * sideEased;

    // Barra: transmitindo ou esperando a imagem fica sempre;
    // vendo, so com o mouse perto da borda de baixo (ou em
    // cima dela / num popover). Entra em ~0,18s e sai em
    // ~0,35s - sem piscar.
    bool nearBottom = false;

    if (ImGui::IsMousePosValid())
    {
        ImVec2 mouse = io.MousePos;

        nearBottom =
            mouse.x >= 0.0f &&
            mouse.x < io.DisplaySize.x - panelWidth &&
            mouse.y <= io.DisplaySize.y &&
            mouse.y > io.DisplaySize.y - 130.0f * UiScale();
    }

    bool wantBar =
        !g_controlsHidden &&
        (!watching || !g_streamReceived || nearBottom || g_barHovered);

    g_barAlpha = Approach(g_barAlpha, wantBar ? 1.0f : 0.0f, dt, 0.18f, 0.35f);

    if (watching)
    {
        g_videoRightInset = panelWidth;
    }

    std::string myId = g_room.GetMemberId();

    // ---------------- Painel lateral ----------------

    RoomSidePanelModel panel;

    FillSidePeople(state, panel.people);

    panel.chat = &chat;
    panel.chatInput = g_chatInput;
    panel.chatInputSize = sizeof(g_chatInput);
    panel.focusChat = g_chatFocus && g_sideProgress >= 0.5f;
    panel.tab = g_sideTab;
    panel.pinned = g_sidePinned;
    panel.unreadChat = unread;
    panel.progress = g_sideProgress;

    RoomSidePanelActions panelActions;

    DrawRoomSidePanel(panel, panelActions);

    if (panel.focusChat)
    {
        g_chatFocus = false;
    }

    // ---------------- Quem fala (painel fechado) ----------------

    if (watching &&
        g_sideProgress <= 0.0f &&
        g_voice.IsJoined())
    {
        std::vector<std::string> speaking;

        for (const RoomMember& member : state.members)
        {
            if (member.id != myId && SpeakingNow(member.id))
            {
                speaking.push_back(member.name);
            }
        }

        DrawVoiceSpeakers(speaking, g_voice.IsMuted());
    }

    // ---------------- Barra de icones ----------------

    RoomBarModel bar;

    bar.alpha = SmoothStep01(g_barAlpha);
    bar.watching = watching && g_streamReceived;
    bar.voiceJoined = g_voice.IsJoined();
    bar.voiceJoining = g_voice.IsJoining();
    bar.voiceMuted = g_voice.IsMuted();
    bar.peopleOpen = g_peopleOpen && !g_controlsHidden;
    bar.chatOpen = g_videoChatOpen && !g_controlsHidden;
    bar.unreadChat = unread;
    bar.rightInset = panelWidth;
    bar.muteKey = ShortcutName(SHORTCUT_TOGGLE_MIC);
    bar.soundKey = ShortcutName(SHORTCUT_TOGGLE_SOUND);
    bar.peopleKey = ShortcutName(SHORTCUT_PEOPLE);
    bar.chatKey = ShortcutName(SHORTCUT_CHAT);
    bar.fullscreenKey = ShortcutName(SHORTCUT_FULLSCREEN);
    bar.volume = &g_volume;
    bar.muted = &g_muted;
    bar.fillWindow = &g_fillWindow;
    bar.fullscreen = g_fullscreen;
    bar.fps = g_fps.load();
    bar.width = g_frameWidth;
    bar.height = g_frameHeight;
    bar.lostNetwork = g_statLostNetwork.load();
    bar.recovered = g_statRecovered.load();
    bar.late = g_statLate.load();
    bar.presenterName = g_watchName;
    bar.otherPresenters = others;

    if (!watching)
    {
        bar.sharingLive = sender::IsLive();
        bar.livePanelOpen = sender::RoomPanelOpen();
        bar.viewers = sender::ViewerCount();
    }

    {
        std::string hint;

        auto add =
            [&hint](const std::string& key, const char* what)
            {
                if (key.empty())
                    return;

                if (!hint.empty())
                    hint += "  ·  ";

                hint += key + ": " + what;
            };

        add(ShortcutName(SHORTCUT_TOGGLE_SOUND), "som");
        add("setas", "volume");
        add(ShortcutName(SHORTCUT_TOGGLE_UI), "esconder controles");

        bar.keyHint = hint;
    }

    RoomBarActions barActions;

    DrawRoomBar(bar, barActions);

    g_barHovered = bar.alpha > 0.05f && barActions.hovered;

    // Painel da transmissao (quem transmite) abre logo acima.
    if (!watching)
    {
        sender::SetRoomPanelAnchor(
            barActions.top > 0.0f
            ? barActions.centerX
            : (io.DisplaySize.x - panelWidth) * 0.5f,
            barActions.top > 0.0f ? barActions.top : io.DisplaySize.y,
            g_controlsHidden);
    }

    // ---------------- Clique fora fecha (sem fixar) ----------------

    if (sideOpen &&
        !g_sidePinned &&
        !g_controlsHidden &&
        g_sideProgress >= 1.0f &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !panelActions.hovered &&
        !g_barHovered &&
        !g_settingsOpen &&
        ImGui::IsMousePosValid() &&
        io.MousePos.x < io.DisplaySize.x - RoomSidePanelWidth())
    {
        CloseSidePanel();
    }

    // ---------------- Acoes ----------------

    if (panelActions.setTab >= 0)
    {
        OpenSidePanel(panelActions.setTab);
    }

    if (panelActions.close)
    {
        CloseSidePanel();
    }

    if (panelActions.widthChanged)
    {
        ReceiverSettings().SetInt(
            L"LarguraPainel",
            static_cast<int>(RoomSidePanelSavedWidth() + 0.5f));
    }

    if (panelActions.togglePin)
    {
        g_sidePinned = !g_sidePinned;

        ReceiverSettings().SetInt(L"PainelFixo", g_sidePinned ? 1 : 0);
    }

    if (panelActions.sendChat)
    {
        out.sendChat = true;
    }

    ApplySidePeople(state, panelActions.people);

    if (barActions.joinVoice && !panelActions.people.voiceJoin)
    {
        StartVoice();
    }

    if (barActions.toggleMic)
    {
        g_voice.SetMuted(!g_voice.IsMuted());
    }

    if (barActions.togglePeople)
    {
        if (g_peopleOpen)
            CloseSidePanel();
        else
            OpenSidePanel(0);
    }

    if (barActions.toggleChat)
    {
        if (g_videoChatOpen)
            CloseSidePanel();
        else
            OpenSidePanel(1);
    }

    if (barActions.openSettings)
    {
        ToggleSettings(SETTINGS_TAB_VOICE);
    }

    if (barActions.toggleFullscreen)
    {
        out.toggleFullscreen = true;
    }

    if (barActions.backToRoom)
    {
        out.backToRoom = true;
    }

    if (barActions.toggleLivePanel)
    {
        sender::SetRoomPanelOpen(!sender::RoomPanelOpen());
    }

    if (barActions.stopSharing)
    {
        out.stopSharing = true;
    }

    out.switchTo = barActions.switchTo;
}


// Painel do video: visibilidade do ultimo frame (a barra da
// sala some junto) e se o mouse esta na barra (mantem os dois).
float g_overlayAlpha = 1.0f;

// Altura do painel de pessoas neste frame (o do video vai pra
// baixo dele em janelas estreitas).
float g_peoplePanelHeight = 0.0f;

bool g_roomBarHovered = false;


// Som (M) e volume (setas) do video. Devolve true se algo
// mudou.
bool HandleVideoKeys()
{
    if (ImGui::GetIO().WantTextInput)
        return false;

    bool changed = false;

    if (LocalShortcut(SHORTCUT_TOGGLE_SOUND))
    {
        g_muted = !g_muted;

        changed = true;
    }

    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
    {
        g_volume += 0.05f;

        g_muted = false;

        changed = true;
    }

    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
    {
        g_volume -= 0.05f;

        changed = true;
    }

    if (g_volume < 0.0f) g_volume = 0.0f;
    if (g_volume > 1.0f) g_volume = 1.0f;

    return changed;
}


void DrawVideoOverlay(
    ReceiverScreenActions& actions,
    bool inRoom,
    const std::string& presenterName,
    bool& outBackToRoom,
    const std::vector<std::string>& otherPresenters,
    int unreadChat,
    int* outSwitchTo,
    bool* outToggleChat,
    float topOffset)
{
    // ----------------------------------------------------
    // Painel sobre o video: aparece quando o mouse mexe e
    // some sozinho depois de uns segundos parado.
    // ----------------------------------------------------

    static double lastActivity = -100.0;

    static bool overlayHovered = false;

    ImGuiIO& io = ImGui::GetIO();

    double now = ImGui::GetTime();

    bool keyboardFree = !io.WantTextInput;

    if (io.MouseDelta.x != 0.0f ||
        io.MouseDelta.y != 0.0f ||
        overlayHovered ||
        g_roomBarHovered)
    {
        lastActivity = now;
    }

    // Atalhos de teclado (tambem mostram o painel).
    if (keyboardFree && HandleVideoKeys())
    {
        lastActivity = now;
    }

    // Visivel por 2,5s depois da ultima atividade, sumindo
    // ao longo de mais 0,5s.
    double idle = now - lastActivity;

    float alpha =
        idle < 2.5 ? 1.0f :
        idle < 3.0 ? static_cast<float>((3.0 - idle) / 0.5) :
        0.0f;

    StreamOverlayModel overlay;

    overlay.volume = &g_volume;
    overlay.muted = &g_muted;
    overlay.fillWindow = &g_fillWindow;
    overlay.fullscreen = g_fullscreen;
    overlay.collapsed = &g_overlayCollapsed;
    overlay.fps = g_fps.load();
    overlay.width = g_frameWidth;
    overlay.height = g_frameHeight;
    overlay.lostNetwork = g_statLostNetwork.load();
    overlay.recovered = g_statRecovered.load();
    overlay.late = g_statLate.load();
    overlay.alpha = alpha;
    overlay.topOffset = topOffset;
    overlay.besidePeoplePanel = inRoom && g_peopleOpen;
    overlay.peoplePanelHeight = g_peoplePanelHeight;

    g_overlayAlpha = alpha;

    overlay.inRoom = inRoom;
    overlay.presenterName = presenterName;
    overlay.otherPresenters = otherPresenters;
    overlay.unreadChat = unreadChat;
    overlay.voiceJoined = inRoom && g_voice.IsJoined();
    overlay.voiceMuted = g_voice.IsMuted();
    overlay.peopleOpen = g_peopleOpen;

    {
        // "M: som  ·  setas: volume  ·  F11: tela cheia ..."
        std::string hint;

        auto add =
            [&hint](const std::string& key, const char* what)
            {
                if (key.empty())
                    return;

                if (!hint.empty())
                    hint += "  ·  ";

                hint += key + ": " + what;
            };

        add(ShortcutName(SHORTCUT_TOGGLE_SOUND), "som");
        add("setas", "volume");
        add(ShortcutName(SHORTCUT_FULLSCREEN), "tela cheia");

        overlay.keyHint = hint;
    }

    StreamOverlayActions overlayActions;

    overlayHovered =
        DrawStreamOverlay(
            overlay,
            overlayActions);

    if (overlayActions.toggleFullscreen)
    {
        actions.toggleFullscreen = true;
    }

    if (overlayActions.backToRoom)
    {
        outBackToRoom = true;
    }

    if (overlayActions.toggleVoiceMute)
    {
        g_voice.SetMuted(!g_voice.IsMuted());
    }

    if (overlayActions.togglePeople)
    {
        g_peopleOpen = !g_peopleOpen;
    }

    if (overlayActions.openShortcuts)
    {
        OpenSettings(SETTINGS_TAB_SHORTCUTS);
    }

    if (outSwitchTo && overlayActions.switchTo >= 0)
    {
        *outSwitchTo = overlayActions.switchTo;
    }

    if (outToggleChat && overlayActions.toggleChat)
    {
        *outToggleChat = true;
    }
}


// ============================================================
//
// Chamada uma vez por frame, de dentro do RenderFrame, com o
// render target ja ativo. Durante o stream nao desenha nada -
// o video ocupa a janela inteira.
// ============================================================

void DrawReceiverUi()
{
    UiBeginFrame();

    UiState state =
        g_uiState.load();

    ReceiverScreenActions actions;

    AppMode mode =
        g_appMode.load();

    HomeScreenActions homeActions;

    bool shareGoHome = false;

    RoomScreenActions roomActions;

    bool backToRoom = false;

    // Sala: estado do servidor e o que a tela mostrou (pra
    // traduzir o clique em "Assistir" de volta pra pessoa).
    RoomState roomState;

    std::vector<RoomPresenter> shownPresenters;

    // Troca rapida pelo painel do video.
    std::vector<RoomPresenter> switchPresenters;

    int switchTo = -1;

    bool toggleChat = false;

    bool sendChat = false;

    // Atalhos locais deste frame (cada um lido uma vez).
    bool chatShortcut = LocalShortcut(SHORTCUT_CHAT);

    bool peopleShortcut = LocalShortcut(SHORTCUT_PEOPLE);

    if (LocalShortcut(SHORTCUT_FULLSCREEN))
    {
        ToggleFullscreen();
    }

    // Sem navegacao por teclado no video/transmitindo da sala:
    // Tab (esconder controles) e as setas (volume) nao mexem no
    // foco dos botoes. (Vale a partir do proximo frame.)
    {
        ImGuiIO& io = ImGui::GetIO();

        if (mode == AppMode::Room && g_roomView != RoomView::Lobby)
            io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
        else
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    }

    // Recalculado abaixo se o painel lateral estiver sobre o
    // video.
    g_videoRightInset = 0.0f;

    // O chat ja foi processado neste frame (senao, as mensagens
    // novas viram avisos mesmo assim - ex.: transmitindo).
    bool chatHandled = false;

    // Na tela inicial (sem criar/entrar em andamento), nenhuma
    // sala: vale o servidor das configuracoes.
    if (mode == AppMode::Home && !g_homeBusy)
    {
        SignalingSetRoomUrl(std::string());
    }

    if (mode == AppMode::Room)
    {
        // Previas: so baixa com a lista na tela.
        g_room.SetWantThumbnails(g_roomView == RoomView::Lobby);

        roomState = g_room.GetState();

        UpdateSpeakIndicators(roomState, ImGui::GetIO().DeltaTime);

        UpdateVoiceSounds(roomState);

        RoomSync(roomState);

        // RoomSync pode ter saido da sala.
        mode = g_appMode.load();
    }

    // Criar/entrar terminou (thread de trabalho)?
    if (!g_homeBusy &&
        g_homeResult != HomeResult::None)
    {
        HomeResult result =
            g_homeResult.exchange(HomeResult::None);

        if (g_homeThread.joinable())
        {
            g_homeThread.join();
        }

        if (result == HomeResult::Room)
        {
            g_roomTitleInput[0] = '\0';

            EnterRoom();

            RememberRoom(RoomShareCode(), g_room.GetState().title);

            roomState = g_room.GetState();
        }
        else if (result == HomeResult::Session)
        {
            // Codigo de quem transmite sem sala: o fluxo de
            // sempre do modo Assistir.
            std::string code;

            {
                std::lock_guard<std::mutex> lock(g_uiMutex);

                code = g_homeSessionCode;
            }

            strncpy_s(g_uiInput, code.c_str(), _TRUNCATE);

            g_appMode = AppMode::Watch;

            StartConnect();
        }
        else if (result == HomeResult::Error)
        {
            if (g_homeRoomGone)
            {
                ForgetRoom(g_homeAttemptCode);
            }

            std::lock_guard<std::mutex> lock(g_uiMutex);

            g_homeError = g_homeWorkerError;
        }

        mode = g_appMode.load();
        state = g_uiState.load();
    }


    // ffmpeg com problema vale pros dois modos (os dois usam):
    // a explicacao aparece antes de tudo.
    if (state == UiState::FfmpegProblem)
    {
        std::string problem;

        {
            std::lock_guard<std::mutex> lock(
                g_uiMutex
            );

            problem =
                g_ffmpegProblem;
        }

        DrawFfmpegProblemScreen(
            problem,
            actions
        );
    }
    else if (mode == AppMode::Home)
    {
        HomeScreenModel home;

        home.name = g_nameInput;
        home.nameSize = sizeof(g_nameInput);
        home.code = g_homeCodeInput;
        home.codeSize = sizeof(g_homeCodeInput);
        home.roomTitle = g_roomTitleInput;
        home.roomTitleSize = sizeof(g_roomTitleInput);
        home.avatar = MyAvatarTexture();
        home.avatarError = g_avatarError;
        home.firstRun = g_needProfile;

        // Convite de sala copiado (le a area de transferencia so
        // quando ela muda).
        {
            static DWORD lastSequence = 0;

            DWORD sequence = GetClipboardSequenceNumber();

            if (sequence != lastSequence)
            {
                lastSequence = sequence;

                g_clipboardInvite.clear();

                const char* text = ImGui::GetClipboardText();

                std::string roomCode;
                std::string secret;

                std::string invite;
                std::string server;

                if (text && strlen(text) < 600)
                {
                    invite = text;

                    SplitInviteServer(text, invite, server);
                }

                if (!invite.empty() &&
                    ParseRoomInvite(invite, roomCode, secret) &&
                    !secret.empty())
                {
                    g_clipboardInvite =
                        roomCode + "-" + secret +
                        (server.empty() ? std::string() : "@" + server);
                }
            }

            if (!g_clipboardInvite.empty() &&
                g_clipboardInvite != g_clipboardDismissed)
            {
                home.clipboardRoom = g_clipboardInvite.substr(
                    0, g_clipboardInvite.find('-'));
            }
        }

        for (size_t index : VisibleRecentRooms())
        {
            const RecentRoom& room = g_recentRooms[index];

            RecentRoomEntry entry;

            entry.title = room.title;
            entry.shortCode = ShortRoomCode(room.code);
            entry.when = TimeAgo(room.when);

            home.recent.push_back(entry);
        }

        for (const RecentRoom& room : g_pinnedRooms)
        {
            RecentRoomEntry entry;

            entry.title = room.title;
            entry.shortCode = ShortRoomCode(room.code);

            home.pinned.push_back(entry);
        }
        home.busy = g_homeBusy;
        home.error = g_homeError;

        {
            updater::Status status = updater::GetStatus();

            if (status == updater::Status::Available ||
                status == updater::Status::Downloading ||
                status == updater::Status::Ready)
            {
                home.updateVersion = updater::GetLatestVersion();
                home.updateCanInstall = updater::CanAutoInstall();
                home.updateDownloading = status != updater::Status::Available;
                home.updateProgress = updater::DownloadProgress();
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_uiMutex);

            home.status = g_homeStatus;
        }

        DrawHomeScreen(
            home,
            homeActions
        );
    }
    else if (mode == AppMode::Share)
    {
        sender::SetPreviewRightInset(0.0f);

        sender::Draw(
            shareGoHome
        );
    }
    else if (mode == AppMode::Room)
    {
        if (g_roomView == RoomView::Share)
        {
            // O painel Pessoas/Chat empurra a previa (valor do
            // frame anterior - a animacao e suave do mesmo jeito).
            sender::SetPreviewRightInset(
                RoomSidePanelWidth() *
                (1.0f - (1.0f - g_sideProgress) * (1.0f - g_sideProgress)));

            sender::Draw(
                shareGoHome
            );

            // Chat, pessoas e voz tambem enquanto transmite: o
            // mesmo painel lateral e a barra de icones do video.
            int unread = 0;

            std::vector<ChatLine> chat =
                CollectChat(g_videoChatOpen && !g_controlsHidden, unread);

            chatHandled = true;

            RoomControlsResult controls;

            DrawRoomControls(
                roomState,
                false,
                std::vector<std::string>(),
                chat,
                unread,
                chatShortcut,
                peopleShortcut,
                controls);

            sendChat |= controls.sendChat;

            if (controls.stopSharing)
            {
                sender::StopSharing();

                shareGoHome = true;
            }
            else if (controls.backToRoom)
            {
                shareGoHome = true;
            }
        }
        else if (g_roomView == RoomView::Watch)
        {
            // Outras pessoas transmitindo: troca rapida.
            std::string myId = g_room.GetMemberId();

            std::vector<std::string> others;

            for (const RoomPresenter& presenter :
                 roomState.presenters)
            {
                if (presenter.memberId == myId ||
                    presenter.sessionCode == g_watchSessionCode)
                {
                    continue;
                }

                others.push_back(
                    presenter.label.empty()
                    ? presenter.name
                    : presenter.name + "  ·  " + presenter.label);

                switchPresenters.push_back(presenter);
            }

            int unread = 0;

            std::vector<ChatLine> chat =
                CollectChat(g_videoChatOpen && !g_controlsHidden, unread);

            chatHandled = true;

            if (g_streamReceived)
            {
                HandleVideoKeys();
            }
            else
            {
                std::string versionWarning;
                std::string status;

                {
                    std::lock_guard<std::mutex> lock(g_uiMutex);

                    versionWarning = g_versionWarning;

                    status =
                        HostIsFull()
                        ? std::string(
                              "Transmissão cheia (8 pessoas "
                              "assistindo). Você entra assim que "
                              "alguém sair")
                        : g_uiState == UiState::Connected
                        ? std::string("Aguardando a imagem chegar")
                        : g_uiStatus;
                }

                DrawRoomWaitingScreen(
                    g_watchName,
                    status,
                    versionWarning,
                    backToRoom);
            }

            RoomControlsResult controls;

            DrawRoomControls(
                roomState,
                true,
                others,
                chat,
                unread,
                chatShortcut,
                peopleShortcut,
                controls);

            sendChat |= controls.sendChat;

            backToRoom |= controls.backToRoom;

            if (controls.switchTo >= 0)
            {
                switchTo = controls.switchTo;
            }

            if (controls.toggleFullscreen)
            {
                actions.toggleFullscreen = true;
            }
        }
        else
        {
            RoomScreenModel room;

            // Copiar codigo: com o servidor junto se nao for o
            // padrao; o link de convite ja e do proprio servidor.
            room.code = RoomShareCode();

            std::string plainCode = g_room.GetCode();

            // Link de convite: pagina do servidor que abre o
            // programa; o codigo vai depois do # (o navegador nao
            // manda essa parte pro servidor).
            {
                std::string server = GetSignalingUrl();

                if (server.rfind("https://", 0) == 0 ||
                    server.rfind("http://", 0) == 0)
                {
                    room.inviteLink = server + "/j#" + plainCode;
                }
            }

            std::string myId =
                g_room.GetMemberId();

            for (const RoomPresenter& presenter :
                 roomState.presenters)
            {
                RoomPresenterEntry entry;

                entry.name = presenter.name;
                entry.label = presenter.label;
                entry.isMe = presenter.memberId == myId;
                entry.watching =
                    !g_watchSessionCode.empty() &&
                    presenter.sessionCode == g_watchSessionCode;

                entry.avatar = MemberAvatar(presenter.memberId);

                if (const RoomThumbTexture* thumb =
                        RoomThumbnail(presenter.memberId))
                {
                    entry.thumbnail = thumb->view.Get();
                    entry.thumbWidth = static_cast<float>(thumb->width);
                    entry.thumbHeight = static_cast<float>(thumb->height);
                }

                room.presenters.push_back(entry);

                shownPresenters.push_back(presenter);
            }

            // Previas de quem parou de transmitir.
            for (auto it = g_roomThumbs.begin(); it != g_roomThumbs.end();)
            {
                bool presenting = false;

                for (const RoomPresenter& presenter : roomState.presenters)
                {
                    presenting |= presenter.memberId == it->first;
                }

                it = presenting ? std::next(it) : g_roomThumbs.erase(it);
            }

            for (const RoomMember& member : roomState.members)
            {
                room.members.push_back(
                    member.id == myId
                        ? member.name + " (você)"
                        : member.name);
            }

            room.sharing = sender::IsLive();

            if (room.sharing)
            {
                std::string code;
                std::string token;

                sender::GetPublishInfo(
                    code,
                    token,
                    room.sharingLabel);

                room.sharingViewers =
                    sender::ViewerCount();
            }

            room.connecting =
                g_connectBusy ||
                (!g_watchSessionCode.empty() &&
                 g_uiState == UiState::Connecting);

            room.connectingTo = g_watchName;
            room.notice = g_roomNotice;
            room.error = g_roomError;
            room.offline = g_room.IsOffline();

            for (const RoomMember& member : roomState.members)
            {
                bool live = false;

                for (const RoomPresenter& presenter :
                     roomState.presenters)
                {
                    if (presenter.memberId == member.id)
                    {
                        live = true;
                    }
                }

                room.memberLive.push_back(live);

                bool isMe = member.id == myId;

                MemberVoice voice = MemberVoiceState(member, isMe);

                room.memberSpeak.push_back(SpeakAmount(member.id));

                room.memberAvatar.push_back(MemberAvatar(member.id));

                room.memberIsMe.push_back(isMe);
                room.memberVoice.push_back(voice);
                room.memberVolume.push_back(
                    g_voice.PeerVolume(member.id));
            }

            room.voiceJoined = g_voice.IsJoined();
            room.voiceJoining = g_voice.IsJoining();
            room.voiceMuted = g_voice.IsMuted();
            room.voiceTransmitting = g_voice.IsTransmitting();
            room.voiceEchoCancel =
                !room.voiceJoined || g_voice.EchoCancellation();
            room.voiceMicLevel = g_voice.MicLevel();
            room.soundsEnabled = &g_soundsEnabled;
            room.soundsVolume = &g_soundsVolume;
            room.noiseSuppression = &g_noiseSuppression;

            room.voicePttKey = ShortcutName(SHORTCUT_PUSH_TO_TALK);
            room.voiceMuteKey = ShortcutName(SHORTCUT_TOGGLE_MIC);

            for (size_t i = 0; i < g_microphones.size(); ++i)
            {
                room.microphones.push_back(g_microphones[i].name);

                if (g_microphones[i].id == g_voiceMicrophone)
                {
                    room.microphone = static_cast<int>(i) + 1;
                }
            }

            for (size_t i = 0; i < g_speakers.size(); ++i)
            {
                room.speakers.push_back(g_speakers[i].name);

                if (g_speakers[i].id == g_voiceSpeaker)
                {
                    room.speaker = static_cast<int>(i) + 1;
                }
            }
            room.voiceError = g_voice.ErrorText();

            room.title = roomState.title;

            room.pinned = FindPinnedRoom(RoomShareCode()) >= 0;

            room.newLinkBusy = g_room.NewLinkPending();

            // Nome da sala mudou: atualiza as salas recentes.
            {
                static std::string rememberedTitle;
                static std::string rememberedCode;

                std::string code = RoomShareCode();

                if (code != rememberedCode || roomState.title != rememberedTitle)
                {
                    if (code == rememberedCode)
                    {
                        RememberRoom(code, roomState.title);

                        // Fixa: o nome novo vale pra ela tambem.
                        if (FindPinnedRoom(code) >= 0)
                        {
                            PinRoom(code, roomState.title);
                        }
                    }

                    rememberedCode = code;
                    rememberedTitle = roomState.title;
                }
            }
            room.memberCount = static_cast<int>(roomState.members.size());

            bool wide = LobbyIsWide();

            int unread = 0;

            std::vector<ChatLine> chat =
                CollectChat(
                    g_lobbyTab == 1 && (wide || g_lobbyPanelOpen),
                    unread);

            chatHandled = true;

            room.rightInset = wide ? RoomSidePanelWidth() : 0.0f;
            room.narrow = !wide;
            room.panelOpen = g_lobbyPanelOpen;
            room.unreadChat = unread;

            DrawRoomScreen(
                room,
                roomActions
            );

            if (roomActions.togglePanel)
            {
                g_lobbyPanelOpen = !g_lobbyPanelOpen;
            }

            if (DrawLobbySidePanel(
                    roomState, chat, unread, roomActions.togglePanel))
            {
                sendChat = true;
            }

            // Transmitindo: as opcoes da transmissao abrem aqui mesmo,
            // embaixo no meio da lista (sem ir pra tela da
            // transmissao).
            if (roomActions.toggleShareOptions)
            {
                sender::SetRoomPanelOpen(!sender::RoomPanelOpen());
            }

            if (sender::IsLive())
            {
                ImGuiIO& io = ImGui::GetIO();

                sender::SetRoomPanelAnchor(
                    (io.DisplaySize.x - room.rightInset) * 0.5f,
                    io.DisplaySize.y - 16.0f * UiScale(),
                    false);

                bool stopped = false;
                bool openShareView = false;

                sender::DrawOptionsPanel(stopped, openShareView);

                if (openShareView)
                {
                    g_roomView = RoomView::Share;
                }
            }

            if (roomActions.togglePin)
            {
                std::string code = RoomShareCode();

                // (O alfinete aceso ja mostra o estado: sem aviso.)
                if (FindPinnedRoom(code) >= 0)
                {
                    UnpinRoom(code);
                }
                else if (!PinRoom(code, roomState.title))
                {
                    AddToast("Já há 10 salas fixas: desafixe uma na tela inicial");
                }
            }

            if (roomActions.setTitle)
            {
                g_room.SetTitle(roomActions.titleText);
            }

            if (roomActions.newLink)
            {
                g_newLinkMine = true;

                g_room.RequestNewLink();
            }
        }
    }
    else if (state == UiState::Connect ||
             state == UiState::Connecting)
    {
        std::string error;
        std::string status;

        {
            std::lock_guard<std::mutex> lock(
                g_uiMutex
            );

            error =
                g_uiError;

            status =
                g_uiStatus;
        }

        DrawConnectScreen(
            g_uiInput,
            sizeof(g_uiInput),
            state == UiState::Connecting,
            status,
            error,
            actions
        );
    }
    else if (g_streamReceived)
    {
        bool unused = false;

        DrawVideoOverlay(
            actions,
            false,
            std::string(),
            unused);
    }
    else
    {
        std::string reply;

        {
            std::lock_guard<std::mutex> lock(
                g_replyMutex
            );

            reply =
                g_replyText;
        }

        std::string versionWarning;

        {
            std::lock_guard<std::mutex> lock(
                g_uiMutex
            );

            versionWarning =
                g_versionWarning;
        }

        DrawWaitingScreen(
            reply,
            versionWarning,
            HostIsFull()
        );
    }


    // Sala, sem o chat na tela (ex.: nas telas de transmitir):
    // mensagens novas viram avisos.
    if (g_appMode == AppMode::Room &&
        !chatHandled)
    {
        int unread = 0;

        CollectChat(false, unread);
    }

    // --------------------------------------------------------
    // Tela de atalhos (por cima de qualquer tela)
    // --------------------------------------------------------

    // Escolhendo uma tecla: os atalhos da voz nao disparam.
    g_voice.SetShortcutsPaused(g_settingsOpen && g_keyCapture.IsActive());

    if (g_settingsOpen)
    {
        // Esperando a tecla nova?
        if (g_captureRow >= 0 && g_keyCapture.IsActive())
        {
            int key = g_keyCapture.Poll();

            if (key >= 0)
            {
                g_shortcutKeys[g_captureRow] = key;

                SaveShortcuts();

                ApplyVoiceShortcuts();
            }

            if (key != -1)
            {
                g_captureRow = -1;
            }
        }

        SettingsModel shortcuts;

        shortcuts.openTab = g_settingsOpenTab;

        g_settingsOpenTab = -1;

        // Voz
        for (size_t i = 0; i < g_microphones.size(); ++i)
        {
            shortcuts.microphones.push_back(g_microphones[i].name);

            if (g_microphones[i].id == g_voiceMicrophone)
            {
                shortcuts.microphone = static_cast<int>(i) + 1;
            }
        }

        for (size_t i = 0; i < g_speakers.size(); ++i)
        {
            shortcuts.speakers.push_back(g_speakers[i].name);

            if (g_speakers[i].id == g_voiceSpeaker)
            {
                shortcuts.speaker = static_cast<int>(i) + 1;
            }
        }

        shortcuts.voiceJoined = g_voice.IsJoined();
        shortcuts.voiceTransmitting = g_voice.IsTransmitting();
        shortcuts.micLevel = g_voice.MicLevel();
        shortcuts.echoCancel =
            !shortcuts.voiceJoined || g_voice.EchoCancellation();
        shortcuts.noiseSuppression = &g_noiseSuppression;
        shortcuts.noiseStrength = &g_noiseStrength;
        shortcuts.soundsEnabled = &g_soundsEnabled;
        shortcuts.soundsVolume = &g_soundsVolume;

        // Geral
        shortcuts.lightTheme = &g_lightThemeSetting;
        shortcuts.closeToTray = &g_closeToTray;
        shortcuts.openLastRoom = &g_openLastRoom;

        shortcuts.netTestBusy = g_netTestBusy;

        {
            std::lock_guard<std::mutex> lock(g_uiMutex);

            shortcuts.netTestText = g_netTestText;
            shortcuts.netTestBad = g_netTestBad;
        }

        // Atualizacoes
        shortcuts.appVersion = STREAM_APP_VERSION;
        shortcuts.updateAuto = &g_updateAuto;
        shortcuts.updateStatus = UpdateStatusText(shortcuts.updateStatusError);

        {
            updater::Status status = updater::GetStatus();

            shortcuts.updateBusy =
                status == updater::Status::Checking ||
                status == updater::Status::Downloading ||
                status == updater::Status::Ready;

            if (status == updater::Status::Available)
            {
                shortcuts.updateVersion = updater::GetLatestVersion();
                shortcuts.updateCanInstall = updater::CanAutoInstall();
            }
        }

        // Servidor de sinalizacao
        {
            if (g_serverTest.valid() &&
                g_serverTest.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            {
                std::pair<bool, std::string> result = g_serverTest.get();

                g_serverStatusOk = result.first;
                g_serverStatus =
                    result.first
                    ? "Funcionando: o servidor respondeu."
                    : "Não funcionou: " + result.second + ".";
            }

            std::string configured = SignalingGetConfiguredUrl();

            shortcuts.serverInput = g_serverInput;
            shortcuts.serverInputSize = sizeof(g_serverInput);
            shortcuts.serverCurrent = configured;
            shortcuts.serverIsDefault = configured == GetDefaultSignalingUrl();
            shortcuts.serverStatus = g_serverStatus;
            shortcuts.serverStatusOk = g_serverStatusOk;
            shortcuts.serverTesting = g_serverTest.valid();
        }

        shortcuts.myAvatar = MyAvatarTexture();
        shortcuts.myName = CurrentName();
        shortcuts.avatarError = g_avatarError;

        // Teste do microfone (fora da voz)
        shortcuts.micTestRunning = g_micTester.IsRunning();
        shortcuts.micTestLevel = g_micTester.Level();
        shortcuts.micTestLoopback = &g_micTestLoopback;

        for (int i = 0; i < SHORTCUT_COUNT; ++i)
        {
            const ShortcutDef& def = GetShortcutDef(i);

            ShortcutRow row;

            row.label = def.label;
            row.help = def.help;
            row.keyName = ShortcutKeyName(g_shortcutKeys[i]);
            row.hasKey = g_shortcutKeys[i] != 0;
            row.global = def.global;

            shortcuts.rows.push_back(row);
        }

        shortcuts.capturing = g_captureRow;

        SettingsActions shortcutActions;

        DrawSettingsWindow(shortcuts, shortcutActions);

        // A parte de voz e tratada junto com as acoes da sala
        // (mais abaixo).
        if (shortcutActions.microphone >= 0)
            roomActions.voiceMicrophone = shortcutActions.microphone;

        if (shortcutActions.speaker >= 0)
            roomActions.voiceSpeaker = shortcutActions.speaker;

        roomActions.voiceRefreshDevices |= shortcutActions.refreshDevices;
        roomActions.voiceSettingsChanged |= shortcutActions.voiceSettingsChanged;
        roomActions.previewSound |= shortcutActions.previewSound;

        if (shortcutActions.micTestToggle)
        {
            g_micTestOn = !g_micTestOn;
        }

        if (shortcutActions.checkUpdate)
        {
            updater::CheckAsync();
        }

        if (shortcutActions.startUpdate)
        {
            RequestUpdate();
        }

        if (shortcutActions.updateAutoChanged)
        {
            ReceiverSettings().SetInt(
                L"ProcurarAtualizacoes", g_updateAuto ? 1 : 0);

            // Ligou agora: procura ja.
            if (g_updateAuto)
                g_updateNextCheck = GetTickCount64();
        }

        if (shortcutActions.openProjectPage)
        {
            ShellExecuteW(
                nullptr, L"open",
                L"https://github.com/Nikao1/Colae",
                nullptr, nullptr, SW_SHOWNORMAL);
        }

        if (shortcutActions.trayChanged)
        {
            ReceiverSettings().SetInt(
                L"FecharParaBandeja", g_closeToTray ? 1 : 0);
        }

        if (shortcutActions.netTest)
        {
            StartNetworkTest();
        }

        if (shortcutActions.openLastRoomChanged)
        {
            ReceiverSettings().SetInt(
                L"AbrirUltimaSala", g_openLastRoom ? 1 : 0);
        }

        if (shortcutActions.themeChanged)
        {
            UiSetLightTheme(g_lightThemeSetting);

            ApplyTitleBarTheme(g_lightThemeSetting);

            ReceiverSettings().SetInt(
                L"TemaClaro", g_lightThemeSetting ? 1 : 0);
        }

        if (shortcutActions.serverTest && !g_serverTest.valid())
        {
            std::string url = g_serverInput[0] ? std::string(g_serverInput) : GetDefaultSignalingUrl();

            g_serverTest =
                std::async(
                    std::launch::async,
                    [url]()
                    {
                        std::string error;

                        bool ok = SignalingTestServer(url, error);

                        return std::make_pair(ok, error);
                    });
        }

        if (shortcutActions.serverApply)
        {
            std::string typed = g_serverInput;

            std::string url = NormalizeSignalingUrl(typed);

            bool empty = typed.find_first_not_of(" \t") == std::string::npos;

            if (!empty && url.empty())
            {
                g_serverStatusOk = false;
                g_serverStatus =
                    "Endereço inválido. Use algo como https://meu-servidor.com "
                    "ou http://192.168.0.10:8080.";
            }
            else
            {
                if (url == GetDefaultSignalingUrl())
                {
                    url.clear();
                }

                SignalingSetConfiguredUrl(url);

                ReceiverSettings().SetString(L"Servidor", Utf8ToWide(url));

                strncpy_s(g_serverInput, url.c_str(), _TRUNCATE);

                g_serverStatusOk = true;
                g_serverStatus =
                    url.empty()
                    ? "Usando o servidor padrão."
                    : "Servidor salvo. Vale a partir da próxima sala.";
            }
        }

        if (shortcutActions.serverDefault)
        {
            SignalingSetConfiguredUrl(std::string());

            ReceiverSettings().SetString(L"Servidor", L"");

            g_serverInput[0] = '\0';

            g_serverStatusOk = true;
            g_serverStatus = "Usando o servidor padrão.";
        }

        if (shortcutActions.chooseAvatar)
        {
            ChooseAvatar();
        }

        if (shortcutActions.removeAvatar)
        {
            g_myAvatarJpeg.clear();
            g_myAvatarSerial++;

            g_avatarError.clear();

            DeleteFileW(
                ReceiverSettings().SiblingPath(L"foto.jpg").c_str());

            g_room.SetAvatar(g_myAvatarJpeg);
        }

        if (shortcutActions.capture >= 0)
        {
            g_captureRow = shortcutActions.capture;

            g_keyCapture.Start();
        }

        if (shortcutActions.cancelCapture)
        {
            g_keyCapture.Cancel();

            g_captureRow = -1;
        }

        if (shortcutActions.clear >= 0)
        {
            g_shortcutKeys[shortcutActions.clear] = 0;

            SaveShortcuts();

            ApplyVoiceShortcuts();
        }

        if (shortcutActions.restoreDefaults)
        {
            for (int i = 0; i < SHORTCUT_COUNT; ++i)
            {
                g_shortcutKeys[i] = GetShortcutDef(i).defaultKey;
            }

            SaveShortcuts();

            ApplyVoiceShortcuts();
        }

        if (shortcutActions.close)
        {
            CloseSettings();
        }
    }

    PollAvatarDialog();

    // Teste do microfone: so com as configuracoes abertas e fora
    // da voz (na voz, o nivel vem dela).
    g_micTester.SetNoiseStrength(g_noiseStrength);

    g_micTester.Set(
        g_settingsOpen && g_micTestOn && !g_voice.IsJoined(),
        g_voiceMicrophone,
        g_voiceSpeaker,
        g_micTestLoopback,
        g_noiseSuppression);

    // Atualizacoes: procura, avisos e a confirmacao.
    UpdateTick();

    if (g_updateConfirmOpen)
    {
        bool confirm = false;

        DrawUpdateConfirm(
            &g_updateConfirmOpen,
            updater::GetLatestVersion(),
            updater::GetNotes(),
            g_appMode == AppMode::Room,
            confirm);

        if (confirm)
        {
            g_updateInstallWanted = true;

            updater::StartDownload();
        }
    }

    DrawToasts(g_toasts);

    sender::EndFrame();


    UiEndFrame();


    // Volume escolhido na tela -> reproducao de audio.
    g_audioPlayback.SetVolume(g_volume);

    g_audioPlayback.SetMuted(g_muted);

    SaveReceiverSettingsIfChanged();


    // Assistindo: tela acesa e sem economia de energia (o
    // Windows nao sabe que tem video rolando, porque ninguem
    // mexe no mouse).
    PowerSetActive(
        g_uiState == UiState::Connected ||
        sender::IsLive() ||
        g_voice.IsJoined());


    // --------------------------------------------------------
    // Navegacao entre os modos
    // --------------------------------------------------------

    // Tela inicial
    if (homeActions.createRoom)
    {
        // Sala nova: no servidor das configuracoes.
        SignalingSetRoomUrl(std::string());

        StartHomeWorker(true, std::string());
    }

    if (homeActions.testMicrophone)
    {
        ToggleSettings(SETTINGS_TAB_VOICE);
    }

    if (homeActions.finishProfile)
    {
        SaveName();

        g_needProfile = false;

        if (g_inviteWaiting)
        {
            g_inviteWaiting = false;

            homeActions.enter = true;
        }
    }

    if (homeActions.nameChanged)
    {
        SaveName();
    }

    if (homeActions.chooseAvatar)
    {
        ChooseAvatar();
    }

    if (homeActions.removeAvatar)
    {
        g_myAvatarJpeg.clear();
        g_myAvatarSerial++;

        g_avatarError.clear();

        DeleteFileW(ReceiverSettings().SiblingPath(L"foto.jpg").c_str());
    }

    if (homeActions.joinClipboard && !g_clipboardInvite.empty())
    {
        strncpy_s(g_homeCodeInput, g_clipboardInvite.c_str(), _TRUNCATE);

        g_clipboardDismissed = g_clipboardInvite;

        homeActions.enter = true;
    }

    if (homeActions.dismissClipboard)
    {
        g_clipboardDismissed = g_clipboardInvite;
    }

    // (Os indices das recentes sao das que aparecem - sem as fixas.)
    {
        std::vector<size_t> visible = VisibleRecentRooms();

        auto recentAt =
            [&](int shown) -> const RecentRoom*
            {
                return shown >= 0 && shown < static_cast<int>(visible.size())
                    ? &g_recentRooms[visible[shown]]
                    : nullptr;
            };

        if (const RecentRoom* room = recentAt(homeActions.joinRecent))
        {
            strncpy_s(g_homeCodeInput, room->code.c_str(), _TRUNCATE);

            homeActions.enter = true;
        }

        if (const RecentRoom* room = recentAt(homeActions.pinRecent))
        {
            if (!PinRoom(room->code, room->title))
            {
                g_homeError = "Já há 10 salas fixas: desafixe uma antes.";
            }
        }

        if (const RecentRoom* room = recentAt(homeActions.forgetRecent))
        {
            std::string code = room->code;

            ForgetRoom(code);
        }
    }

    if (homeActions.joinPinned >= 0 &&
        homeActions.joinPinned < static_cast<int>(g_pinnedRooms.size()))
    {
        strncpy_s(
            g_homeCodeInput,
            g_pinnedRooms[homeActions.joinPinned].code.c_str(),
            _TRUNCATE);

        homeActions.enter = true;
    }

    if (homeActions.unpin >= 0 &&
        homeActions.unpin < static_cast<int>(g_pinnedRooms.size()))
    {
        std::string code = g_pinnedRooms[homeActions.unpin].code;

        UnpinRoom(code);
    }

    // Link de convite clicado: preenche o codigo e entra (se ja
    // tiver nome e estiver na tela inicial).
    if (!g_pendingInvite.empty())
    {
        std::string invite = g_pendingInvite;

        g_pendingInvite.clear();

        strncpy_s(g_homeCodeInput, invite.c_str(), _TRUNCATE);

        bool hasName =
            std::string(g_nameInput).find_first_not_of(" \t") !=
            std::string::npos;

        if (g_appMode == AppMode::Room)
        {
            AddToast(
                "Você já está numa sala. Saia dela para entrar na "
                "do convite (o código ficou na tela inicial).");
        }
        else if (g_appMode != AppMode::Home || g_homeBusy)
        {
            // Assistindo / transmitindo sem sala: nao interrompe.
            AddToast(
                "Convite recebido: o código está na tela inicial.");
        }
        else if (!hasName || g_needProfile)
        {
            // Entra depois de "Continuar" (nome e foto).
            g_inviteWaiting = true;

            g_needProfile = true;
        }
        else
        {
            homeActions.enter = true;
        }
    }

    if (homeActions.enter)
    {
        std::string code = g_homeCodeInput;

        size_t first = code.find_first_not_of(" \t");
        size_t last = code.find_last_not_of(" \t");

        code =
            first == std::string::npos
            ? std::string()
            : code.substr(first, last - first + 1);

        std::string roomCode;
        std::string secret;

        // Convite com servidor proprio junto ("@servidor", "?s=",
        // ou o link da pagina de convite de outro servidor).
        std::string inviteServer;

        {
            std::string invitePart;

            if (SplitInviteServer(code, invitePart, inviteServer))
            {
                code = invitePart;
            }
        }

        if (code.empty())
        {
            g_homeError =
                "Digite o código da sala (ex.: RWRSAP-K7F9QM2X).";
        }
        else if (ParseRoomInvite(code, roomCode, secret))
        {
            // A sala (e as transmissoes e a voz dela) ficam no
            // servidor do convite; sem servidor no convite, o das
            // configuracoes.
            SignalingSetRoomUrl(inviteServer);

            // Sala (com ou sem o segredo) ou codigo de sessao.
            StartHomeWorker(
                false,
                secret.empty() ? roomCode : roomCode + "-" + secret);
        }
        else
        {
            // Convite manual ou IP: o fluxo direto do modo
            // Assistir.
            SaveName();

            strncpy_s(g_uiInput, code.c_str(), _TRUNCATE);

            g_homeError.clear();

            g_appMode = AppMode::Watch;

            StartConnect();
        }
    }

    if (homeActions.openSettings)
    {
        ToggleSettings(SETTINGS_TAB_GENERAL);
    }

    if (homeActions.update)
    {
        RequestUpdate();
    }


    if (homeActions.shareWithoutRoom)
    {
        OpenShareMode();
    }

    // Sala
    if (roomActions.watch >= 0 &&
        roomActions.watch <
            static_cast<int>(shownPresenters.size()))
    {
        RoomWatch(
            shownPresenters[roomActions.watch]);
    }

    if (roomActions.openShare)
    {
        OpenRoomShare();
    }

    if (roomActions.stopShare)
    {
        sender::StopSharing();
    }

    if (roomActions.voiceJoin)
    {
        StartVoice();
    }

    if (roomActions.openShortcuts)
    {
        OpenSettings(SETTINGS_TAB_SHORTCUTS);
    }

    if (roomActions.openVoiceSettings)
    {
        ToggleSettings(SETTINGS_TAB_VOICE);
    }

    if (roomActions.voiceSettingsChanged)
    {
        g_sounds.SetEnabled(g_soundsEnabled);
        g_sounds.SetVolume(g_soundsVolume);

        g_voice.SetNoiseSuppression(g_noiseSuppression);

        g_voice.SetNoiseStrength(g_noiseStrength);

        AppSettings& settings = ReceiverSettings();

        settings.SetInt(L"SonsAviso", g_soundsEnabled ? 1 : 0);
        settings.SetInt(
            L"SonsVolume",
            static_cast<int>(g_soundsVolume * 100.0f + 0.5f));
        settings.SetInt(L"VozReduzirRuido", g_noiseSuppression ? 1 : 0);
        settings.SetInt(L"VozReduzirRuidoNivel", g_noiseStrength);
    }

    if (roomActions.previewSound)
    {
        g_sounds.Play(UiSound::MicOn);
    }

    if (roomActions.voiceRefreshDevices)
    {
        RequestDeviceLists();
    }

    PollDeviceLists();

    if (roomActions.voiceSpeaker >= 0)
    {
        int choice = roomActions.voiceSpeaker;

        g_voiceSpeaker =
            choice > 0 &&
            choice <= static_cast<int>(g_speakers.size())
            ? g_speakers[choice - 1].id
            : std::wstring();

        ReceiverSettings().SetString(
            L"VozSaida", g_voiceSpeaker);

        g_voice.SetSpeaker(g_voiceSpeaker);

        if (g_sounds.IsRunning())
        {
            g_sounds.StartAsync(g_voiceSpeaker);
        }
    }

    if (roomActions.voiceMicrophone >= 0)
    {
        int choice = roomActions.voiceMicrophone;

        g_voiceMicrophone =
            choice > 0 &&
            choice <= static_cast<int>(g_microphones.size())
            ? g_microphones[choice - 1].id
            : std::wstring();

        ReceiverSettings().SetString(
            L"VozMicrofone", g_voiceMicrophone);

        g_voice.SetMicrophone(g_voiceMicrophone);
    }

    if (roomActions.voiceLeave)
    {
        g_voice.Leave();
    }

    if (roomActions.voiceToggleMute)
    {
        g_voice.SetMuted(!g_voice.IsMuted());
    }

    if (backToRoom)
    {
        RoomStopWatching();

        g_videoChatOpen = false;
    }

    if (switchTo >= 0 &&
        switchTo < static_cast<int>(switchPresenters.size()))
    {
        RoomPresenter target = switchPresenters[switchTo];

        RoomWatch(target);

        // Fica no video: a tela de espera aparece ate a imagem
        // da outra pessoa chegar.
        g_roomView = RoomView::Watch;
    }

    if (toggleChat)
    {
        if (g_videoChatOpen)
            CloseSidePanel();
        else
            OpenSidePanel(1);
    }

    if (sendChat &&
        g_chatInput[0] != '\0')
    {
        g_room.SendChat(g_chatInput);

        g_chatInput[0] = '\0';
    }

    CheckReconnect();

    if (roomActions.leave)
    {
        LeaveRoom(std::string());
    }

    // "Voltar" nas telas do modo Transmitir / Assistir
    // A janela compartilhada fechou e ninguem escolheu outra: a
    // transmissao encerrou sozinha.
    if (sender::TakeAutoStopped())
    {
        AddToast("Transmissão encerrada: a janela foi fechada");

        if (g_appMode == AppMode::Room &&
            g_roomView == RoomView::Share)
        {
            shareGoHome = true;
        }
    }

    if (shareGoHome)
    {
        if (g_appMode == AppMode::Room)
        {
            g_roomView = RoomView::Lobby;
        }
        else
        {
            g_appMode = AppMode::Home;
        }
    }

    if (actions.goHome)
    {
        g_appMode = AppMode::Home;
    }

    UpdateWindowTitle();


    // --------------------------------------------------------
    // Estatisticas no log, a cada 5s durante o stream (pra
    // diagnosticar travadas: rede x este computador).
    // --------------------------------------------------------

    static ULONGLONG lastStatsLog = 0;

    ULONGLONG nowMs = GetTickCount64();

    if (g_streamReceived &&
        nowMs - lastStatsLog >= 5000)
    {
        lastStatsLog = nowMs;

        std::cout
            << "[stats] "
            << g_frameWidth
            << "x"
            << g_frameHeight
            << " "
            << g_fps.load()
            << " FPS | perdidos na rede: "
            << g_statLostNetwork.load()
            << " | descartados esperando keyframe: "
            << g_statSkippedForKeyframe.load()
            << " | atrasados: "
            << g_statLate.load()
            << " | salvos por reenvio: "
            << g_statRecovered.load()
            << " | ida e volta: "
            << g_statRoundTripMs.load()
            << " ms\n";
    }


    // --------------------------------------------------------
    // O que o usuario pediu nesta tela
    // --------------------------------------------------------

    if (actions.connect)
    {
        StartConnect();
    }

    if (actions.toggleFullscreen)
    {
        // Nao chamar ToggleFullscreen() aqui: esta funcao roda
        // dentro do RenderFrame, com g_rendererMutex travado. A
        // troca muda o tamanho da janela, o Windows manda WM_SIZE
        // na hora (mesma thread) e o ResizeRenderer tentaria
        // travar o mesmo mutex de novo -> excecao e crash. A
        // mensagem e tratada depois que o frame termina.
        PostMessageW(
            g_hwnd,
            WM_APP_TOGGLE_FULLSCREEN,
            0,
            0
        );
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
            g_uiState =
                UiState::Connect;
        }
        else
        {
            std::lock_guard<std::mutex> lock(
                g_uiMutex
            );

            g_ffmpegProblem =
                again;
        }
    }
}
