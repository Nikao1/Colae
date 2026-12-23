// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#pragma once

// ============================================================
// RECEIVER - o que as partes do programa compartilham
// ============================================================
//
// O programa (janela, Direct3D, interface, modo Assistir e
// salas) e dividido em:
//
//   receiver.cpp          janela, configuracoes, bandeja,
//                         conexao, RenderFrame, WindowProc, main
//   receiver_stream.cpp   rede e decodificacao do que se assiste
//                         (video, som, sincronia)
//   receiver_render.cpp   desenho do video (Direct3D 11)
//   receiver_room.cpp     sala: entrar/sair, convites, salas
//                         recentes e fixas, voz, fotos, chat
//   receiver_ui.cpp       interface sobre o video e da sala
//                         (DrawReceiverUi)
//
// Aqui ficam os tipos, as constantes e as declaracoes das
// variaveis globais e funcoes (cada uma e definida, com o
// comentario dela, em uma das partes acima).
// ============================================================

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include "text_utf8.h"
#include <fstream>
#include <iterator>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <iostream>
#include <string>
#include <cstdint>
#include <vector>
#include <cctype>
#include <thread>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <atomic>
#include <cstring>
#include <ctime>

#include "h264_decoder.h"
#include "audio_protocol.h"
#include "audio_decoder.h"
#include "audio_playback.h"
#include "video_protocol.h"
#include "video_reassembly.h"
#include "signaling_client.h"
#include "nat_traversal.h"
#include "ffmpeg_check.h"
#include "stream_crypto.h"
#include "invite_code.h"
#include "ui_common.h"
#include "receiver_screens.h"
#include "ui_widgets.h"
#include "crash_report.h"
#include "app_settings.h"
#include "power_mode.h"
#include "sender.h"
#include "updater.h"
#include "room_client.h"
#include "room_crypto.h"
#include "voice_channel.h"
#include <map>
#include "shortcuts.h"
#include "ui_sounds.h"
#include "mic_tester.h"
#include <commdlg.h>
#include <dwmapi.h>
#include <set>
#include <future>
#include "image_codec.h"
#include "version.h"

#pragma comment(lib, "ws2_32.lib")


constexpr uint16_t UDP_PORT =
    5002;

constexpr uint16_t SERVER_UDP_PORT =
    5001;

constexpr int UDP_RECEIVE_BUFFER_SIZE =
    64 * 1024 * 1024;

extern HWND g_hwnd;

extern std::string g_serverIp;

extern uint16_t g_serverVideoPort;

extern uint16_t g_serverAudioPort;

extern CryptoKeyPair g_myKeys;

extern bool g_authenticatedMode;

extern std::mutex g_cryptoMutex;

extern std::atomic<bool> g_haveSessionKey;

extern uint8_t g_sessionKey[CRYPTO_KEY_SIZE];

bool EstablishSessionKey(
    const uint8_t hostPublicKey[CRYPTO_KEY_SIZE]);

bool GetSessionKey(
    uint8_t outKey[CRYPTO_KEY_SIZE]);

int BuildHelloPacket(
    uint8_t channel,
    uint8_t outPacket[CRYPTO_HELLO_AUTH_SIZE]);

int DecryptIncoming(
    uint8_t channel,
    const char* packet,
    int packetSize,
    char* outPlain);

extern uint16_t g_localVideoPort;

uint16_t BindUdpWithFallback(
    SOCKET socket,
    uint16_t preferredPort);

extern std::string g_sessionCode;

extern bool g_inviteMode;

extern std::mutex g_replyMutex;

extern StunResult g_myStun[2];

extern bool g_replyPrinted;

extern std::string g_replyText;

void AnnounceToSession(
    SOCKET socket,
    bool isAudio);

using Microsoft::WRL::ComPtr;

extern ComPtr<ID3D11Device> g_rendererDevice;

extern ComPtr<ID3D11DeviceContext> g_rendererContext;

extern ComPtr<IDXGISwapChain> g_swapChain;

extern ComPtr<ID3D11RenderTargetView> g_renderTargetView;

extern ComPtr<ID3D11VertexShader> g_vertexShader;

extern ComPtr<ID3D11PixelShader> g_pixelShader;

extern ComPtr<ID3D11SamplerState> g_samplerState;

extern ComPtr<ID3D11Buffer> g_transformBuffer;

extern ComPtr<ID3D11Texture2D> g_videoTexture;

extern ComPtr<ID3D11ShaderResourceView> g_videoSRV;

extern uint32_t g_videoTextureWidth;

extern uint32_t g_videoTextureHeight;

extern std::mutex g_rendererMutex;

extern SOCKET g_udpSocket;

extern sockaddr_in g_serverAddress;

extern std::string g_serverAltIp;

extern uint16_t g_serverAltVideoPort;

extern uint16_t g_serverAltAudioPort;

extern sockaddr_in g_serverAltAddress;

extern bool g_haveAltAddress;

bool SameEndpoint(
    const sockaddr_in& a,
    const sockaddr_in& b);

bool MakeEndpoint(
    const std::string& ip,
    uint16_t port,
    sockaddr_in& outAddress);

extern std::atomic<bool>
g_streamReceived;

extern H264Decoder g_decoder;

extern AudioDecoder g_audioDecoder;

extern AudioPlayback g_audioPlayback;

extern std::vector<unsigned char>
g_framePixels;

extern uint32_t g_shownWidth;

extern uint32_t g_shownHeight;

bool PixelsFit(
    const std::vector<unsigned char>& pixels,
    uint32_t width,
    uint32_t height);

extern uint32_t g_frameWidth;

extern uint32_t g_frameHeight;

extern uint64_t g_frameNumber;

extern std::mutex g_frameMutex;

extern std::atomic<bool>
g_running;

extern std::atomic<bool>
g_watching;

inline bool WatchKeepGoing()
{
    return g_running && g_watching;
}

extern std::atomic<ULONGLONG> g_lastVideoPacketMs;

extern std::atomic<ULONGLONG> g_hostFullAtMs;

bool HostIsFull();

extern std::atomic<bool> g_senderSendsAlive;

extern std::atomic<int>
g_fps;

extern int g_fpsFrameCount;

extern ULONGLONG g_fpsStartTime;

extern VideoReassembler g_reassembler;

double NowMs();

extern std::mutex g_syncMutex;

extern bool g_haveSyncBaseline;

extern ULONGLONG g_syncBaseline;

ULONGLONG EstablishSyncBaseline(
    uint32_t senderTimestampMs);

extern std::deque<uint32_t> g_videoTimestampQueue;

struct PendingVideoFrame
{
    std::vector<unsigned char> pixels;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t timestampMs = 0;
};

extern std::deque<PendingVideoFrame> g_pendingVideoFrames;

extern ULONGLONG g_lastDecoderRestart;

extern int g_decoderDeaths;

extern std::atomic<uint64_t> g_statLostNetwork;

extern std::atomic<uint64_t> g_statRecovered;

extern std::atomic<int> g_statRoundTripMs;

extern std::atomic<uint64_t> g_statSkippedForKeyframe;

extern std::atomic<uint64_t> g_statLate;

extern uint32_t g_resolutionFrameId;

extern bool g_haveResolutionFrameId;

extern uint64_t g_framesDropped;

void ProcessDecodedFrame();

void TryPresentPendingFrames();

void PrintDecoderLogTail();

extern uint64_t g_feedbackCounter;

void SendVideoNack(
    const uint8_t* nack,
    size_t size);

void SyncReassemblyStats();

void DeliverAssembledFrame(
    AssembledFrame& frame);

void ProcessUdpPacket(
    const char* buffer,
    int packetSize);

bool SendHello();

void ReceiverThread();

void AudioReceiverThread();

struct TransformData
{
    float scaleX;
    float scaleY;
    float padding0;
    float padding1;
};

bool CreateRenderTargetView();

bool InitializeD3D11Renderer(
    HWND hwnd);

bool EnsureVideoTexture(
    uint32_t width,
    uint32_t height);

void ResizeRenderer(
    uint32_t width,
    uint32_t height);

enum class UiState
{
    FfmpegProblem,
    Connect,
    Connecting,
    Connected
};

extern std::atomic<UiState> g_uiState;

enum class AppMode
{
    Home,
    Watch,
    Share,
    Room
};

extern std::atomic<AppMode> g_appMode;

extern std::string g_homeError;

extern std::mutex g_uiMutex;

extern std::string g_uiError;

extern std::string g_uiStatus;

extern std::string g_ffmpegProblem;

extern std::string g_versionWarning;

extern char g_uiInput[256];

extern float g_volume;

extern bool g_muted;

extern VoiceChannel g_voice;

extern UiSoundPlayer g_sounds;

extern bool g_soundsEnabled;

extern float g_soundsVolume;

extern bool g_noiseSuppression;

extern int g_noiseStrength;

extern bool g_closeToTray;

extern bool g_openLastRoom;

extern HANDLE g_instanceMarker;

extern bool g_updateAuto;

extern ULONGLONG g_updateNextCheck;

extern bool g_updateConfirmOpen;

extern bool g_updateInstallWanted;

extern std::string g_updateNotified;

extern MicTester g_micTester;

extern bool g_micTestOn;

extern bool g_micTestLoopback;

extern bool g_lightThemeSetting;

extern char g_serverInput[256];

extern std::string g_serverStatus;

extern bool g_serverStatusOk;

extern std::future<std::pair<bool, std::string>> g_serverTest;

extern bool g_sidePinned;

extern std::vector<uint8_t> g_myAvatarJpeg;

extern size_t g_myAvatarSerial;

extern std::string g_avatarError;

extern int g_shortcutKeys[SHORTCUT_COUNT];

extern bool g_settingsOpen;

extern int g_settingsOpenTab;

extern KeyCapture g_keyCapture;

extern int g_captureRow;

extern bool g_peopleOpen;

extern std::wstring g_voiceMicrophone;

extern std::vector<VoiceCapture::Device> g_microphones;

extern std::wstring g_voiceSpeaker;

extern std::vector<VoiceCapture::Device> g_speakers;

// As listas sao montadas numa thread (o Windows demora uns
// centesimos de segundo - a janela travava ao abrir a lista).
using DeviceLists =
    std::pair<std::vector<VoiceCapture::Device>,
              std::vector<VoiceCapture::Device>>;

extern std::future<DeviceLists> g_deviceLists;

void RequestDeviceLists();

void PollDeviceLists();

extern bool g_fillWindow;

extern bool g_overlayCollapsed;

extern bool g_fullscreen;

extern WINDOWPLACEMENT g_windowedPlacement;

AppSettings& ReceiverSettings();

void LoadReceiverSettings();

void SaveShortcuts();

void ApplyVoiceShortcuts();

std::string ShortcutName(
    int id);

bool LocalShortcut(
    int id);

void SaveReceiverSettingsIfChanged();

void SaveReceiverWindowPlacement();

// Pedido de tela cheia vindo da interface (botao do painel). Ver
// o comentario em DrawReceiverUi.
constexpr UINT WM_APP_TOGGLE_FULLSCREEN = WM_APP + 10;

// Icone da bandeja (clique) e "aparecer" (outra copia do
// programa aberta com a janela escondida na bandeja).
constexpr UINT WM_APP_TRAY = WM_APP + 11;

constexpr UINT WM_APP_SHOW = WM_APP + 12;

constexpr UINT TRAY_MENU_OPEN = 1;

constexpr UINT TRAY_MENU_QUIT = 2;

extern bool g_trayIconShown;

extern bool g_trayBalloonShown;

extern bool g_quitRequested;

extern UINT g_taskbarCreatedMessage;

void TrayFill(
    NOTIFYICONDATAW& data);

void TrayAdd();

void TrayRemove();

void HideToTray();

void RestoreFromTray();

void ShowTrayMenu();

void ToggleFullscreen();

extern std::atomic<bool> g_connectBusy;

extern std::atomic<bool> g_connectCancelled;

extern std::string g_lastWatchTarget;

extern std::thread g_connectThread;

extern std::thread g_receiverThread;

extern std::thread g_audioReceiverThread;

void SetUiStatus(
    const std::string& text);

void ResetConnectionState();

bool ResolveTarget(
    std::string input,
    std::string& outError);

bool SetupVideoSocket(
    std::string& outError);

void ConnectWorker(
    std::string input);

void StartConnect();

void ViewerDisconnect();

void OpenShareMode();

enum class RoomView
{
    Lobby,
    Watch,
    Share
};

extern RoomClient g_room;

extern RoomView g_roomView;

extern std::string g_watchSessionCode;

extern std::string g_watchName;

extern bool g_watchAutoShow;

extern std::string g_roomNotice;

extern std::string g_roomError;

extern char g_chatInput[300];

extern bool g_videoChatOpen;

extern bool g_chatFocus;

extern uint64_t g_chatSeenTotal;

extern uint64_t g_chatToastedTotal;

extern bool g_chatBaselineDone;

extern std::vector<Toast> g_toasts;

extern RoomState g_previousRoomState;

extern bool g_haveRoomBaseline;

extern std::atomic<bool> g_netTestBusy;

extern std::string g_netTestText;

extern bool g_netTestBad;

void StartNetworkTest();

extern uint64_t g_roomLinkChanges;

extern std::string g_roomLinkCode;

extern bool g_newLinkMine;

extern int g_reconnectAttempts;

void AddToast(
    const std::string& text);

std::string UpdateStatusText(
    bool& outError);

void RequestUpdate();

void UpdateTick();

extern char g_nameInput[64];

extern char g_homeCodeInput[256];

extern char g_roomTitleInput[33];

extern std::string g_myNote;

extern char g_noteInput[61];

extern std::string g_clipboardInvite;

extern std::string g_clipboardDismissed;

extern std::string g_pendingInvite;

void RegisterInviteProtocol();

std::string InviteFromCommandLine(
    const wchar_t* commandLine);

// Identificador da mensagem WM_COPYDATA com um convite.
constexpr ULONG_PTR INVITE_COPYDATA_ID = 0x53505631;

enum class HomeResult
{
    None,
    Room,
    Session,
    Error
};

extern std::atomic<bool> g_homeBusy;

extern std::atomic<HomeResult> g_homeResult;

extern std::thread g_homeThread;

extern std::string g_homeStatus;

extern std::string g_homeWorkerError;

extern std::string g_homeSessionCode;

extern bool g_needProfile;

extern bool g_inviteWaiting;

struct RecentRoom
{
    std::string code;
    std::string title;
    long long when = 0;
};

extern std::vector<RecentRoom> g_recentRooms;

constexpr size_t MAX_RECENT_ROOMS = 5;

void SaveRecentRooms();

void LoadRecentRooms();

std::string RoomShareCode();

void RememberRoom(
    const std::string& code,
    const std::string& title);

void ForgetRoom(
    const std::string& code);

extern std::vector<RecentRoom> g_pinnedRooms;

constexpr size_t MAX_PINNED_ROOMS = 10;

std::string ShortRoomCode(
    const std::string& code);

int FindPinnedRoom(
    const std::string& code);

void SavePinnedRooms();

void LoadPinnedRooms();

bool PinRoom(
    const std::string& code,
    const std::string& title);

void UnpinRoom(
    const std::string& code);

std::vector<size_t> VisibleRecentRooms();

std::string KnownRoomTitle(
    const std::string& code);

std::string TimeAgo(
    long long when);

void LoadName();

std::string CurrentName();

void SaveName();

extern std::atomic<bool> g_homeRoomGone;

extern std::string g_homeAttemptCode;

void HomeWorker(
    bool create,
    std::string code,
    std::string name,
    std::string title);

void StartHomeWorker(
    bool create,
    const std::string& code);

struct SpeakIndicator
{
    bool on = false;

    ULONGLONG lastActive = 0;

    // 0..1 (intensidade do anel)
    float amount = 0.0f;

    bool seen = false;
};

extern std::map<std::string, SpeakIndicator> g_speak;

constexpr ULONGLONG SPEAK_HOLD_MS = 300;

void UpdateSpeakIndicator(
    const std::string& id,
    bool aboveOn,
    bool aboveKeep,
    float dt);

void UpdateSpeakIndicators(
    const RoomState& state,
    float dt);

bool SpeakingNow(
    const std::string& id);

float SpeakAmount(
    const std::string& id);

MemberVoice MemberVoiceState(
    const RoomMember& member,
    bool isMe);

void UpdateVoiceSounds(
    const RoomState& state);

void ApplyTitleBarTheme(
    bool light);

extern std::future<std::wstring> g_avatarDialog;

void ChooseAvatar();

void PollAvatarDialog();

void OpenSettings(
    int tab);

void CloseSettings();

void ToggleSettings(
    int tab);

void StartVoice();

struct RoomThumbTexture
{
    std::string version;

    ComPtr<ID3D11ShaderResourceView> view;

    int width = 0;
    int height = 0;
};

extern std::map<std::string, RoomThumbTexture> g_roomThumbs;

ComPtr<ID3D11ShaderResourceView> TextureFromJpeg(
    const std::vector<uint8_t>& jpeg,
    int& outWidth,
    int& outHeight);

const RoomThumbTexture* RoomThumbnail(
    const std::string& memberId);

extern std::map<std::string, RoomThumbTexture> g_avatarTextures;

void* MemberAvatar(
    const std::string& memberId);

extern ComPtr<ID3D11ShaderResourceView> g_myAvatarTexture;

extern size_t g_myAvatarTextureFor;

void* MyAvatarTexture();

void EnterRoom();

void LeaveRoom(
    const std::string& message);

void RoomWatch(
    const RoomPresenter& presenter);

void RoomStopWatching();

void OpenRoomShare();

void RoomSync(
    const RoomState& state);

void CheckReconnect();

std::vector<ChatLine> CollectChat(
    bool chatVisible,
    int& outUnread);

void UpdateWindowTitle();

extern float g_sideProgress;

extern float g_barAlpha;

extern bool g_barHovered;

extern bool g_controlsHidden;

extern float g_videoRightInset;

extern int g_sideTab;

void OpenSidePanel(int tab);

void CloseSidePanel();

float Approach(float value, float target, float dt, float inTime, float outTime);

float SmoothStep01(float x);

struct ParsedStatus
{
    std::string note;
    std::map<std::string, char> links;
    bool hasLinks = false;
};

ParsedStatus ParseStatus(
    const std::string& text);

void UpdateVoiceRelays(
    const RoomState& state);

void PublishMyStatus(
    const RoomState& state);

std::string LinkSummary(
    const RoomState& state,
    const RoomMember& person,
    const ParsedStatus& status,
    const std::string& myId);

void FillSidePeople(
    const RoomState& state,
    PeoplePanelModel& people);

void ApplySidePeople(
    const RoomState& state,
    const PeoplePanelActions& people);

extern int g_lobbyTab;

extern bool g_lobbyPanelOpen;

extern float g_lobbyProgress;

bool LobbyIsWide();

bool DrawLobbySidePanel(
    const RoomState& state,
    const std::vector<ChatLine>& chat,
    int unread,
    bool togglePressed);

struct RoomControlsResult
{
    bool backToRoom = false;
    int switchTo = -1;
    bool sendChat = false;
    bool toggleFullscreen = false;
    bool stopSharing = false;
};

void DrawRoomControls(
    const RoomState& state,
    bool watching,
    const std::vector<std::string>& others,
    const std::vector<ChatLine>& chat,
    int unread,
    bool chatShortcut,
    bool peopleShortcut,
    RoomControlsResult& out);

extern float g_overlayAlpha;

extern float g_peoplePanelHeight;

extern bool g_roomBarHovered;

bool HandleVideoKeys();

void DrawVideoOverlay(
    ReceiverScreenActions& actions,
    bool inRoom,
    const std::string& presenterName,
    bool& outBackToRoom,
    const std::vector<std::string>& otherPresenters =
        std::vector<std::string>(),
    int unreadChat = 0,
    int* outSwitchTo = nullptr,
    bool* outToggleChat = nullptr,
    float topOffset = 0.0f);

void DrawReceiverUi();

void RenderFrame();

void BackgroundFrame();

LRESULT CALLBACK WindowProc(
    HWND hwnd,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam);

void ShowFatalError(
    const wchar_t* message);

int AppMain(
    const wchar_t* commandLine);

int WINAPI wWinMain(
    HINSTANCE,
    HINSTANCE,
    PWSTR commandLine,
    int);
