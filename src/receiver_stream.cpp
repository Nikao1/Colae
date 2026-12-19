// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "receiver_internal.h"


// ============================================================
// Variáveis globais
// ============================================================

HWND g_hwnd =
    nullptr;


// IP do computador que roda o stream-client - preenchido pelo
// prompt no início de main(). Padrão 127.0.0.1 (mesma máquina).
std::string g_serverIp =
    "127.0.0.1";


// Portas do client (video/audio). Os valores padrao valem pra
// conexao por IP; entrando por codigo de sessao, vem do
// servidor de sinalizacao.
uint16_t g_serverVideoPort =
    SERVER_UDP_PORT;

uint16_t g_serverAudioPort =
    AUDIO_SERVER_UDP_PORT;


// ============================================================
// Criptografia do canal (ver stream_crypto.h)
// ============================================================

// Par de chaves desta execucao.
CryptoKeyPair g_myKeys{};

// true = entramos por codigo de sessao e ja temos a chave
// publica de quem transmite -> HELLO com prova ("HEL2").
// false = conexao direta por IP -> HELLO sem prova ("HEL1"),
// e a chave publica do outro lado chega num pacote "HKEY".
bool g_authenticatedMode =
    false;

std::mutex g_cryptoMutex;

std::atomic<bool> g_haveSessionKey{ false };

uint8_t g_sessionKey[CRYPTO_KEY_SIZE]{};


// Calcula e guarda a chave de sessao a partir da chave publica
// de quem transmite. Nao troca uma chave ja estabelecida.
bool EstablishSessionKey(
    const uint8_t hostPublicKey[CRYPTO_KEY_SIZE])
{
    std::lock_guard<std::mutex> lock(
        g_cryptoMutex
    );

    if (g_haveSessionKey)
        return true;

    if (!CryptoDeriveSessionKey(
            g_myKeys.secretKey,
            hostPublicKey,
            hostPublicKey,
            g_myKeys.publicKey,
            g_sessionKey))
    {
        return false;
    }

    g_haveSessionKey =
        true;

    return true;
}


bool GetSessionKey(
    uint8_t outKey[CRYPTO_KEY_SIZE])
{
    if (!g_haveSessionKey)
        return false;

    std::lock_guard<std::mutex> lock(
        g_cryptoMutex
    );

    std::memcpy(
        outKey,
        g_sessionKey,
        CRYPTO_KEY_SIZE
    );

    return true;
}


// Monta o HELLO deste receiver pro canal dado. Devolve o
// tamanho do pacote.
int BuildHelloPacket(
    uint8_t channel,
    uint8_t outPacket[CRYPTO_HELLO_AUTH_SIZE])
{
    uint8_t key[CRYPTO_KEY_SIZE];

    if (g_authenticatedMode &&
        GetSessionKey(key))
    {
        CryptoBuildAuthHello(
            g_myKeys.publicKey,
            key,
            channel,
            outPacket
        );

        return static_cast<int>(
            CRYPTO_HELLO_AUTH_SIZE);
    }

    CryptoBuildAnonHello(
        g_myKeys.publicKey,
        outPacket
    );

    return static_cast<int>(
        CRYPTO_HELLO_ANON_SIZE);
}


// Trata um pacote recem-chegado: se for a chave publica de
// quem transmite ("HKEY", so na conexao direta), guarda; se
// for dado cifrado, decifra pra outPlain. Devolve o tamanho do
// conteudo decifrado, ou 0 se nao ha nada pra processar.
int DecryptIncoming(
    uint8_t channel,
    const char* packet,
    int packetSize,
    char* outPlain)
{
    const uint8_t* bytes =
        reinterpret_cast<const uint8_t*>(packet);

    size_t size =
        static_cast<size_t>(packetSize);

    if (size == CRYPTO_HOST_KEY_PACKET_SIZE &&
        CryptoHasTag(bytes, size, "HKEY"))
    {
        if (!g_authenticatedMode)
        {
            EstablishSessionKey(bytes + 4);
        }

        return 0;
    }

    uint8_t key[CRYPTO_KEY_SIZE];

    if (!GetSessionKey(key))
        return 0;

    size_t plainSize = 0;

    if (!CryptoOpen(
            key,
            channel,
            bytes,
            size,
            reinterpret_cast<uint8_t*>(outPlain),
            plainSize))
    {
        return 0;
    }

    return static_cast<int>(plainSize);
}


// Porta local realmente usada pelo socket de video (pode nao
// ser a padrao, se ela ja estiver ocupada).
uint16_t g_localVideoPort =
    UDP_PORT;


// ============================================================
// BindUdpWithFallback
// ============================================================
//
// Tenta a porta padrao; se ja estiver em uso (ex.: outro
// receiver aberto nesta mesma maquina), deixa o Windows
// escolher uma porta livre. Funciona porque o client responde
// pro endereco de onde o HELLO veio, seja qual for a porta.
//
// Devolve a porta usada, ou 0 se nao deu.
// ============================================================

uint16_t BindUdpWithFallback(
    SOCKET socket,
    uint16_t preferredPort)
{
    sockaddr_in address{};

    address.sin_family =
        AF_INET;

    address.sin_addr.s_addr =
        htonl(INADDR_ANY);

    address.sin_port =
        htons(preferredPort);

    if (bind(
            socket,
            reinterpret_cast<sockaddr*>(&address),
            sizeof(address)) == 0)
    {
        return preferredPort;
    }

    address.sin_port =
        0;

    if (bind(
            socket,
            reinterpret_cast<sockaddr*>(&address),
            sizeof(address)) != 0)
    {
        return 0;
    }

    sockaddr_in bound{};

    int boundSize =
        sizeof(bound);

    if (getsockname(
            socket,
            reinterpret_cast<sockaddr*>(&bound),
            &boundSize) != 0)
    {
        return 0;
    }

    return ntohs(bound.sin_port);
}


// Codigo da sessao em que entramos (vazio = conexao direta por
// IP, sem servidor de sinalizacao).
std::string g_sessionCode;


// ============================================================
// AnnounceToSession
// ============================================================
//
// Hole punching, lado do receiver: descobre o endereco publico
// deste socket (STUN) e avisa o host pelo servidor de
// sinalizacao. Com isso o host manda pacotes pra ca e o
// roteador dele passa a aceitar os nossos HELLOs.
//
// Chamar logo depois do bind, antes de comecar a ler do
// socket. Nao faz nada em conexao direta por IP.
// ============================================================

// Modo de convite manual (ver invite_code.h): entramos colando
// o CONVITE de quem transmite, sem servidor de sinalizacao.
bool g_inviteMode =
    false;

std::mutex g_replyMutex;

StunResult g_myStun[2];

bool g_replyPrinted =
    false;

// Texto da RESPOSTA (convite manual), pra interface mostrar com
// um botao de copiar. Protegido por g_replyMutex.
std::string g_replyText;


void AnnounceToSession(
    SOCKET socket,
    bool isAudio)
{
    if (g_sessionCode.empty() &&
        !g_inviteMode)
    {
        return;
    }


    const char* channel =
        isAudio ? "audio" : "video";


    StunResult stun =
        StunDiscover(socket);


    if (!stun.ok)
    {
        std::cout
            << "STUN ("
            << channel
            << "): sem resposta - conexao so pela rede "
            << "local.\n";

        return;
    }


    std::cout
        << "Endereco publico ("
        << channel
        << "): "
        << stun.publicIp
        << ":"
        << stun.publicPort
        << "\n";


    if (stun.symmetric)
    {
        std::cout
            << "AVISO: esta rede usa NAT simetrico. A conexao "
            << "com outra rede pode nao funcionar.\n";
    }


    // --------------------------------------------------------
    // Sessao por codigo: o servidor de sinalizacao repassa o
    // nosso endereco pra quem transmite.
    // --------------------------------------------------------

    if (!g_sessionCode.empty())
    {
        std::string error;

        if (!SignalingAnnounceViewer(
                g_sessionCode,
                isAudio,
                stun.publicIp,
                stun.publicPort,
                error))
        {
            std::cout
                << "Sinalizacao ("
                << channel
                << "): "
                << error
                << "\n";
        }

        return;
    }


    // --------------------------------------------------------
    // Convite manual: quem repassa e o proprio usuario. Quando
    // os dois canais (video e audio) tiverem endereco, mostra
    // a RESPOSTA pra ele enviar de volta.
    // --------------------------------------------------------

    std::lock_guard<std::mutex> lock(
        g_replyMutex
    );

    g_myStun[isAudio ? 1 : 0] =
        stun;

    ViewerReply reply;

    if (g_replyPrinted ||
        !g_myStun[0].ok ||
        !g_myStun[1].ok ||
        !ParseIpv4(
            g_myStun[0].publicIp,
            reply.publicIp))
    {
        return;
    }

    reply.publicVideoPort =
        g_myStun[0].publicPort;

    reply.publicAudioPort =
        g_myStun[1].publicPort;

    g_replyPrinted =
        true;

    g_replyText =
        EncodeViewerReply(reply);

    std::cout
        << "\n========================================\n"
        << "RESPOSTA - copie e envie pra quem transmite:\n\n"
        << EncodeViewerReply(reply)
        << "\n\n"
        << "(necessaria quando voces estao em redes\n"
        << "diferentes; na mesma rede conecta sem ela)\n"
        << "========================================\n\n";
}


// ============================================================
// Renderizador Direct3D 11
//
// Substitui o desenho via GDI (StretchDIBits/BitBlt) por uma
// textura + shader simples. Motivo: GDI tem um histórico de
// comportamentos dependentes de driver difíceis de prever (um
// deles já causou distorção real neste projeto); D3D11 dá
// controle total sobre exatamente como o frame é escalado,
// sem depender de como cada driver interpreta chamadas GDI
// legadas.
//
// Funciona em qualquer GPU (Intel/AMD/NVIDIA) - D3D11 é uma
// API padrão do Windows, não específica de fabricante.
// ============================================================


ComPtr<ID3D11Device> g_rendererDevice;
ComPtr<ID3D11DeviceContext> g_rendererContext;
ComPtr<IDXGISwapChain> g_swapChain;
ComPtr<ID3D11RenderTargetView> g_renderTargetView;

ComPtr<ID3D11VertexShader> g_vertexShader;
ComPtr<ID3D11PixelShader> g_pixelShader;
ComPtr<ID3D11SamplerState> g_samplerState;
ComPtr<ID3D11Buffer> g_transformBuffer;

ComPtr<ID3D11Texture2D> g_videoTexture;
ComPtr<ID3D11ShaderResourceView> g_videoSRV;

uint32_t g_videoTextureWidth =
    0;

uint32_t g_videoTextureHeight =
    0;

std::mutex g_rendererMutex;


SOCKET g_udpSocket =
    INVALID_SOCKET;


// ============================================================
// Endereço do servidor
//
// É preenchido no main() depois de configurar
// 127.0.0.1:5001.
// ============================================================

sockaddr_in g_serverAddress{};


// ============================================================
// Caminho alternativo ate o client
// ============================================================
//
// Entrando por codigo de sessao recebemos DOIS enderecos do
// client: o local (mesma rede) e o publico (internet). O
// servidor de sinalizacao chuta qual usar, mas pode errar -
// ex.: duas maquinas na mesma casa, uma saindo por IPv4 e a
// outra por IPv6, parecem estar em redes diferentes.
//
// Entao mandamos HELLO pros dois e seguimos com o caminho por
// onde o stream de fato chegar.
// ============================================================

std::string g_serverAltIp;

uint16_t g_serverAltVideoPort =
    0;

uint16_t g_serverAltAudioPort =
    0;

sockaddr_in g_serverAltAddress{};

bool g_haveAltAddress =
    false;


bool SameEndpoint(
    const sockaddr_in& a,
    const sockaddr_in& b)
{
    return
        a.sin_addr.s_addr == b.sin_addr.s_addr &&
        a.sin_port == b.sin_port;
}


// Monta um sockaddr_in a partir de IP + porta. false se o IP
// nao for um IPv4 valido.
bool MakeEndpoint(
    const std::string& ip,
    uint16_t port,
    sockaddr_in& outAddress)
{
    outAddress = {};

    outAddress.sin_family =
        AF_INET;

    outAddress.sin_port =
        htons(port);

    return
        port != 0 &&
        inet_pton(
            AF_INET,
            ip.c_str(),
            &outAddress.sin_addr) == 1;
}


// ============================================================
// Controle do stream
//
// false = ainda não recebemos vídeo válido
// true  = já recebemos pelo menos um pacote de vídeo válido
// ============================================================

std::atomic<bool>
g_streamReceived{ false };


// ============================================================
// Decoder
// ============================================================

H264Decoder g_decoder;

AudioDecoder g_audioDecoder;

AudioPlayback g_audioPlayback;


// ============================================================
// Frame decodificado
// ============================================================

std::vector<unsigned char>
g_framePixels;


// Dimensoes DO FRAME QUE ESTA EM g_framePixels - mudam junto
// com ele (sob g_frameMutex), na hora em que o frame vai pra
// tela.
//
// Nao confundir com g_frameWidth/g_frameHeight logo abaixo,
// que sao a resolucao do STREAM e mudam assim que chega um
// pacote com resolucao nova - enquanto g_framePixels ainda
// guarda o ultimo frame no tamanho antigo. Desenhar usando
// uma com os pixels da outra fazia o receiver ler alem do fim
// do buffer e fechar sozinho quando quem transmite trocava a
// janela compartilhada.
uint32_t g_shownWidth =
    0;

uint32_t g_shownHeight =
    0;


// true se "pixels" tem pelo menos width x height x 4 bytes.
bool PixelsFit(
    const std::vector<unsigned char>& pixels,
    uint32_t width,
    uint32_t height)
{
    return
        width > 0 &&
        height > 0 &&
        pixels.size() >=
            static_cast<size_t>(width) * height * 4;
}


uint32_t g_frameWidth =
    0;


uint32_t g_frameHeight =
    0;


uint64_t g_frameNumber =
    0;


// ============================================================
// Mutex do frame
// ============================================================

std::mutex g_frameMutex;


// ============================================================
// Controle
// ============================================================

std::atomic<bool>
g_running{ true };

// true enquanto as threads de video/audio do modo Assistir devem
// rodar. Desligar (ViewerDisconnect) encerra so a conexao - o
// programa continua (ex.: trocar de tela numa sala).
std::atomic<bool>
g_watching{ false };


// Ultimo pacote valido (video ou sinal de vida) de quem
// transmite - pra perceber conexao caida (reconexao automatica).
std::atomic<ULONGLONG> g_lastVideoPacketMs{ 0 };

// Ultimo aviso de "transmissao lotada" (0 = nenhum nesta
// conexao).
std::atomic<ULONGLONG> g_hostFullAtMs{ 0 };


// Quem transmite disse "lotado" ha pouco e a imagem ainda nao
// chegou.
bool HostIsFull()
{
    ULONGLONG at = g_hostFullAtMs;

    return
        at != 0 &&
        !g_streamReceived &&
        GetTickCount64() - at < 3000;
}

// Quem transmite manda sinal de vida (versao 0.6.0 em diante).
// So com ele da pra distinguir "tela parada" de "conexao caiu".
std::atomic<bool> g_senderSendsAlive{ false };


// ============================================================
// FPS
// ============================================================

std::atomic<int>
g_fps{ 0 };


int g_fpsFrameCount =
    0;


ULONGLONG g_fpsStartTime =
    GetTickCount64();


// ============================================================
// Montagem dos frames (com pedido de reenvio - ver
// video_reassembly.h). So a thread de video mexe nela.
// ============================================================

VideoReassembler g_reassembler;


// Relogio em ms com fracao (GetTickCount64 so anda de ~15 em
// ~15 ms - grosso demais pra medir a ida e volta da rede).
double NowMs()
{
    static LARGE_INTEGER frequency = []
    {
        LARGE_INTEGER value;

        QueryPerformanceFrequency(&value);

        return value;
    }();

    LARGE_INTEGER counter;

    QueryPerformanceCounter(&counter);

    return
        static_cast<double>(counter.QuadPart) * 1000.0 /
        static_cast<double>(frequency.QuadPart);
}


// ============================================================
// Sincronização A/V
// ============================================================
//
// video e audio chegam com timestamps relativos à MESMA
// origem de tempo no client (ver g_streamClockStart em
// main.cpp). Aqui calibramos, no primeiro pacote (de
// qualquer um dos dois streams) que chegar, a tradução desse
// tempo do sender pro relógio local do receiver:
//
//   local_target_time = g_syncBaseline + sender_timestamp_ms
//
// O vídeo usa isso pra segurar a exibição de um frame até a
// hora certa (em vez de mostrar assim que decodifica). O
// áudio não precisa desse tratamento - o WASAPI já toca no
// ritmo real (hardware clock), então só participamos da
// calibração do relógio comum por ele também.
// ============================================================

std::mutex g_syncMutex;

bool g_haveSyncBaseline =
    false;

ULONGLONG g_syncBaseline =
    0;


ULONGLONG EstablishSyncBaseline(
    uint32_t senderTimestampMs)
{
    std::lock_guard<std::mutex> lock(
        g_syncMutex
    );


    if (!g_haveSyncBaseline)
    {
        g_syncBaseline =
            GetTickCount64() -
            senderTimestampMs;

        g_haveSyncBaseline =
            true;
    }


    return g_syncBaseline;
}


// Timestamps dos frames de vídeo, na mesma ordem em que foram
// entregues ao decoder (fila FIFO - o decoder não reordena).
std::deque<uint32_t> g_videoTimestampQueue;


// Frames já decodificados, aguardando a hora certa (segundo o
// relógio sincronizado) de aparecer na tela.
std::deque<PendingVideoFrame> g_pendingVideoFrames;


// ============================================================
// Estatísticas
// ============================================================

ULONGLONG g_lastDecoderRestart =
    0;

// Quantas vezes o decoder morreu nesta execucao. Na segunda,
// troca a decodificacao por GPU pela de CPU (mais compativel).
int g_decoderDeaths =
    0;

// ------------------------------------------------------------
// Estatisticas por causa (vao pro log a cada 5s e pra tela, no
// painel de volume). Servem pra separar "a rede perdeu" de "o
// computador nao deu conta" quando a imagem trava.
// ------------------------------------------------------------

// Frames que nao chegaram inteiros (pacote perdido na rede e o
// reenvio nao chegou a tempo).
std::atomic<uint64_t> g_statLostNetwork{ 0 };

// Frames que perderam pedacos, mas foram salvos pelo reenvio.
std::atomic<uint64_t> g_statRecovered{ 0 };

// Ida e volta ate quem transmite (ms), medida pelos reenvios.
std::atomic<int> g_statRoundTripMs{ 0 };

// Frames que chegaram, mas foram descartados esperando o
// proximo keyframe (consequencia de uma perda anterior).
std::atomic<uint64_t> g_statSkippedForKeyframe{ 0 };

// Frames decodificados descartados por atraso (este computador
// nao conseguiu mostrar a tempo).
std::atomic<uint64_t> g_statLate{ 0 };


// frameId do primeiro pacote da resolucao atual. Pela internet
// os pacotes podem chegar fora de ordem: logo depois de uma
// troca de resolucao (ex.: quem transmite maximizou a janela),
// ainda chegam pacotes atrasados do tamanho antigo. Sem esta
// marca, cada um deles parecia "outra troca" e o decoder era
// reiniciado de novo e de novo.
uint32_t g_resolutionFrameId =
    0;

bool g_haveResolutionFrameId =
    false;


uint64_t g_framesDropped =
    0;


// ============================================================
// Processar frame decodificado
// ============================================================

void TryPresentPendingFrames();

void ProcessDecodedFrame()
{
    std::vector<unsigned char>
        decodedFrame;


    // ========================================================
    // Pode haver mais de um frame esperando no decoder.
    // Pegamos todos, ficando no final com o mais recente.
    // ========================================================

    while (
        g_decoder.GetFrame(
            decodedFrame
        ))
    {
        if (decodedFrame.empty())
        {
            return;
        }


        // Frame que ainda saiu do decoder antigo, logo depois de
        // uma troca de resolucao: o tamanho nao bate com a
        // resolucao atual. Descarta.
        if (decodedFrame.size() !=
            static_cast<size_t>(g_frameWidth) *
                g_frameHeight * 4)
        {
            decodedFrame.clear();

            continue;
        }


        uint32_t width =
            g_frameWidth;


        uint32_t height =
            g_frameHeight;


        // ====================================================
        // Timestamp correspondente (FIFO - mesma ordem em que
        // os frames foram entregues ao decoder via WriteData).
        // ====================================================

        uint32_t timestampMs =
            0;


        {
            std::lock_guard<std::mutex> lock(
                g_frameMutex
            );


            if (!g_videoTimestampQueue.empty())
            {
                timestampMs =
                    g_videoTimestampQueue.front();

                g_videoTimestampQueue.pop_front();
            }


            // ------------------------------------------------
            // Enfileirar pra apresentação sincronizada, em vez
            // de exibir imediatamente.
            // ------------------------------------------------

            PendingVideoFrame pending;

            pending.pixels =
                std::move(decodedFrame);

            pending.width =
                width;

            pending.height =
                height;

            pending.timestampMs =
                timestampMs;


            g_pendingVideoFrames.push_back(
                std::move(pending)
            );


            // ------------------------------------------------
            // Limite de seguranca: se acumular demais (ex:
            // calibracao de relogio ruim, ou decoder muito a
            // frente do relogio de sincronizacao), descarta os
            // mais antigos em vez de deixar o atraso crescer
            // sem controle.
            // ------------------------------------------------

            constexpr size_t MAX_PENDING_VIDEO_FRAMES =
                12;


            while (g_pendingVideoFrames.size() >
                   MAX_PENDING_VIDEO_FRAMES)
            {
                g_pendingVideoFrames.pop_front();

                g_framesDropped++;

                g_statLate++;
            }
        }


        decodedFrame.clear();
    }


    // ========================================================
    // Libera pra exibição os frames cuja hora (segundo o
    // relógio sincronizado com o áudio) já chegou.
    // ========================================================

    TryPresentPendingFrames();
}


// ============================================================
// TryPresentPendingFrames
// ============================================================
//
// Percorre g_pendingVideoFrames em ordem e promove pra exibição
// (g_framePixels) todo frame cuja hora alvo já chegou, segundo
// o relógio sincronizado (g_syncBaseline + timestampMs do
// frame). Isso é o que efetivamente sincroniza o vídeo com o
// áudio: em vez de mostrar assim que decodifica, ele espera a
// vez certa.
// ============================================================

void TryPresentPendingFrames()
{
    bool presented =
        false;


    {
        std::lock_guard<std::mutex> lock(
            g_frameMutex
        );


        std::lock_guard<std::mutex> syncLock(
            g_syncMutex
        );


        ULONGLONG now =
            GetTickCount64();


        while (!g_pendingVideoFrames.empty())
        {
            PendingVideoFrame& front =
                g_pendingVideoFrames.front();


            ULONGLONG targetTime =
                g_syncBaseline +
                front.timestampMs;


            if (g_haveSyncBaseline &&
                now < targetTime)
            {
                // Ainda não é a vez deste frame.
                break;
            }


            // Frame com tamanho que nao bate (sobra de antes de
            // uma troca de resolucao): descarta.
            if (!PixelsFit(
                    front.pixels,
                    front.width,
                    front.height))
            {
                g_pendingVideoFrames.pop_front();

                continue;
            }


            g_framePixels =
                std::move(
                    front.pixels
                );

            g_shownWidth =
                front.width;

            g_shownHeight =
                front.height;


            g_pendingVideoFrames.pop_front();


            g_frameNumber++;


            presented =
                true;
        }
    }


    if (!presented)
    {
        return;
    }


    // ========================================================
    // FPS
    // ========================================================

    g_fpsFrameCount++;


    ULONGLONG now =
        GetTickCount64();


    if (
        now -
        g_fpsStartTime >=
        1000)
    {
        g_fps =
            g_fpsFrameCount;


        g_fpsFrameCount =
            0;


        g_fpsStartTime =
            now;
    }


    // (O titulo da janela e atualizado pela thread da janela -
    // ver UpdateWindowTitle. Daqui, da thread de video, o
    // SetWindowText faria esta thread esperar pela da janela,
    // e a janela pode estar esperando esta thread terminar.)
}


// ============================================================
// PrintDecoderLogTail
// ============================================================
//
// Mostra no console as ultimas mensagens de erro do ffmpeg
// (arquivo ffmpeg-decoder.log) - e o que diz POR QUE o decoder
// parou.
// ============================================================

void PrintDecoderLogTail()
{
    std::ifstream file(
        "ffmpeg-decoder.log",
        std::ios::binary
    );

    if (!file)
    {
        std::cout
            << "(sem ffmpeg-decoder.log)\n";

        return;
    }

    std::string content(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>()
    );

    const size_t maxTail = 900;

    if (content.size() > maxTail)
    {
        content =
            content.substr(content.size() - maxTail);
    }

    std::cout
        << "---- ffmpeg disse: ----\n"
        << (content.empty()
            ? std::string("(nada)\n")
            : content)
        << "\n-----------------------\n";
}


// ============================================================
// SendVideoNack
// ============================================================
//
// Pedido de reenvio montado pelo g_reassembler: cifra com a
// chave de sessao (canal proprio) e manda pra quem transmite,
// pelo mesmo caminho do stream.
// ============================================================

uint64_t g_feedbackCounter =
    0;

void SendVideoNack(
    const uint8_t* nack,
    size_t size)
{
    uint8_t key[CRYPTO_KEY_SIZE];

    if (!GetSessionKey(key) ||
        size > VIDEO_NACK_MAX_SIZE)
    {
        return;
    }

    uint8_t sealed[VIDEO_NACK_MAX_SIZE + CRYPTO_OVERHEAD];

    size_t sealedSize =
        CryptoSeal(
            key,
            CRYPTO_CHANNEL_VIDEO_FEEDBACK,
            g_feedbackCounter++,
            nack,
            size,
            sealed
        );

    sendto(
        g_udpSocket,
        reinterpret_cast<const char*>(sealed),
        static_cast<int>(sealedSize),
        0,
        reinterpret_cast<sockaddr*>(&g_serverAddress),
        sizeof(g_serverAddress)
    );
}


// Copia os contadores do g_reassembler pras estatisticas que a
// tela e o log leem.
void SyncReassemblyStats()
{
    g_statLostNetwork =
        g_reassembler.LostFrames();

    g_statSkippedForKeyframe =
        g_reassembler.SkippedForKeyframe();

    g_statRecovered =
        g_reassembler.RecoveredFrames();

    g_statRoundTripMs =
        static_cast<int>(g_reassembler.RoundTripMs() + 0.5);
}


// ============================================================
// DeliverAssembledFrame
// ============================================================
//
// Frame completo (e na ordem) vindo do g_reassembler: vai pro
// decoder. O g_reassembler ja garante que, depois de uma perda,
// o primeiro frame entregue e um keyframe.
// ============================================================

void DeliverAssembledFrame(
    AssembledFrame& frame)
{
    EstablishSyncBaseline(
        frame.timestampMs
    );


    {
        std::lock_guard<std::mutex> lock(
            g_frameMutex
        );


        g_videoTimestampQueue.push_back(
            frame.timestampMs
        );
    }


    if (!g_decoder.WriteData(
            reinterpret_cast<const char*>(
                frame.data.data()
            ),
            static_cast<uint32_t>(
                frame.data.size()
            )))
    {
        // O ffmpeg do decoder morreu. Reinicia (no maximo uma
        // vez por segundo) e espera o proximo keyframe.
        ULONGLONG nowMs =
            GetTickCount64();

        if (nowMs - g_lastDecoderRestart >= 1000)
        {
            g_lastDecoderRestart =
                nowMs;

            std::cout
                << "\nDecoder parou - reiniciando...\n";

            PrintDecoderLogTail();

            g_decoderDeaths++;

            if (g_decoderDeaths == 2)
            {
                std::cout
                    << "Trocando para decodificacao por "
                    << "software (CPU).\n";

                g_decoder.SetHardwareDecode(false);
            }

            g_decoder.Stop();

            if (!g_decoder.Start(
                    g_frameWidth,
                    g_frameHeight))
            {
                std::cout
                    << "Falha ao reiniciar decoder H264.\n";
            }
        }

        {
            std::lock_guard<std::mutex> lock(
                g_frameMutex
            );

            g_videoTimestampQueue.clear();
            g_pendingVideoFrames.clear();
        }

        g_reassembler.RequireKeyframe();

        return;
    }


    // ========================================================
    // Verificar se o decoder já produziu frame
    // ========================================================

    ProcessDecodedFrame();
}


// ============================================================
// Processar pacote UDP
// ============================================================

void ProcessUdpPacket(
    const char* buffer,
    int packetSize)
{
    // ========================================================
    // Tamanho mínimo
    // ========================================================

    if (
        packetSize <
        static_cast<int>(
            VIDEO_HEADER_SIZE
        ))
    {
        return;
    }


    // ========================================================
    // Ler header
    // ========================================================

    VideoFrameFragmentHeader header{};


    std::memcpy(
        &header,
        buffer,
        sizeof(header)
    );


    // ========================================================
    // Converter ordem de bytes
    // ========================================================

    header.magic =
        ntohl(header.magic);

    header.frameId =
        ntohl(header.frameId);

    header.fragIndex =
        ntohl(header.fragIndex);

    header.fragCount =
        ntohl(header.fragCount);

    header.frameSize =
        ntohl(header.frameSize);

    header.fragSize =
        ntohl(header.fragSize);

    header.width =
        ntohl(header.width);

    header.height =
        ntohl(header.height);

    header.flags =
        ntohl(header.flags);

    header.timestampMs =
        ntohl(header.timestampMs);


    // ========================================================
    // Validações básicas
    // ========================================================

    if (header.magic !=
        VIDEO_PROTOCOL_MAGIC)
    {
        return;
    }


    if (header.fragCount == 0 ||
        header.fragIndex >=
            header.fragCount)
    {
        return;
    }


    if (header.frameSize == 0 ||
        header.fragSize == 0 ||
        header.fragSize >
            VIDEO_UDP_PAYLOAD_SIZE)
    {
        return;
    }


    if (header.width == 0 ||
        header.height == 0)
    {
        return;
    }


    constexpr uint32_t MAX_WIDTH =
        7680;

    constexpr uint32_t MAX_HEIGHT =
        4320;


    if (header.width > MAX_WIDTH ||
        header.height > MAX_HEIGHT)
    {
        return;
    }


    const int expectedSize =
        static_cast<int>(
            VIDEO_HEADER_SIZE +
            header.fragSize
        );


    if (packetSize !=
        expectedSize)
    {
        return;
    }


    // ========================================================
    // Detectar mudança de resolução
    // ========================================================

    // Pacote atrasado de antes da ultima troca de resolucao:
    // descarta. (Um salto MUITO pra tras significa que quem
    // transmite reiniciou a contagem - ai vale normalmente.)
    if (g_haveResolutionFrameId &&
        header.frameId < g_resolutionFrameId &&
        g_resolutionFrameId - header.frameId < 600)
    {
        return;
    }


    if (
        header.width != g_frameWidth ||
        header.height != g_frameHeight)
    {
        std::cout
            << "\n========================================\n"
            << "Resolucao: "
            << g_frameWidth
            << "x"
            << g_frameHeight
            << " -> "
            << header.width
            << "x"
            << header.height
            << "\n"
            << "Reiniciando decoder H264...\n"
            << "========================================\n";


        g_decoder.Stop();


        if (!g_decoder.Start(
                header.width,
                header.height))
        {
            std::cout
                << "Falha ao iniciar decoder H264.\n";


            g_frameWidth = 0;
            g_frameHeight = 0;

            return;
        }


        g_frameWidth =
            header.width;

        g_frameHeight =
            header.height;

        g_resolutionFrameId =
            header.frameId;

        g_haveResolutionFrameId =
            true;


        // Qualquer montagem em andamento não serve mais.

        g_reassembler.Reset();


        {
            std::lock_guard<std::mutex> lock(
                g_frameMutex
            );


            g_videoTimestampQueue.clear();

            g_pendingVideoFrames.clear();
        }


        std::cout
            << "Decoder H264 iniciado com sucesso.\n";
    }


    // ========================================================
    // Montagem (pede reenvio do que faltar; entrega os frames
    // completos, na ordem, via DeliverAssembledFrame)
    // ========================================================

    g_reassembler.AddFragment(
        header,
        reinterpret_cast<const unsigned char*>(
            buffer + VIDEO_HEADER_SIZE),
        NowMs()
    );

    SyncReassemblyStats();
}


// ============================================================
// Enviar HELLO para o servidor
// ============================================================

bool SendHello()
{
    uint8_t hello[CRYPTO_HELLO_AUTH_SIZE];

    int helloSize =
        BuildHelloPacket(
            CRYPTO_CHANNEL_VIDEO,
            hello
        );


    if (g_haveAltAddress)
    {
        sendto(
            g_udpSocket,
            reinterpret_cast<const char*>(hello),
            helloSize,
            0,
            reinterpret_cast<sockaddr*>(
                &g_serverAltAddress
            ),
            sizeof(g_serverAltAddress)
        );
    }


    int sent =
        sendto(
            g_udpSocket,
            reinterpret_cast<const char*>(hello),
            helloSize,
            0,
            reinterpret_cast<sockaddr*>(
                &g_serverAddress
            ),
            sizeof(g_serverAddress)
        );


    if (
        sent ==
        SOCKET_ERROR)
    {
        std::cout
            << "Falha ao enviar HELLO. Erro: "
            << WSAGetLastError()
            << "\n";


        return false;
    }


    return true;
}


// ============================================================
// Thread UDP
// ============================================================

void ReceiverThread()
{
    std::cout
        << "Aguardando stream H264 UDP...\n";


    std::cout
        << "Porta local: "
        << g_localVideoPort
        << "\n";


    std::cout
        << "========================================\n\n";


    // Pacote como chega da rede (cifrado, um pouco maior)...
    std::vector<char> buffer(
        VIDEO_UDP_PACKET_SIZE +
        CRYPTO_OVERHEAD
    );

    // ...e o conteudo depois de decifrado.
    std::vector<char> plainBuffer(
        VIDEO_UDP_PACKET_SIZE
    );


    // ========================================================
    // Controle do intervalo entre HELLOs
    // ========================================================

    ULONGLONG lastHelloTime =
        0;


    g_reassembler.SetCallbacks(
        DeliverAssembledFrame,
        SendVideoNack
    );


    while (WatchKeepGoing())
    {
        // ====================================================
        // Perdas: pede reenvio do que faltou / desiste do que
        // demorou demais (tambem quando nao chega pacote).
        // ====================================================

        g_reassembler.Service(
            NowMs());

        SyncReassemblyStats();

        // ====================================================
        // Reenviar HELLO periodicamente
        //
        // Enquanto ainda não recebemos vídeo, enviamos
        // um HELLO a cada 1 segundo.
        // ====================================================

        ULONGLONG now =
            GetTickCount64();


        if (
            !g_streamReceived &&
            (
                lastHelloTime == 0 ||
                now - lastHelloTime >= 1000
            ))
        {
            if (SendHello())
            {
                std::cout
                    << "HELLO UDP enviado para "
                    << g_serverIp
                    << ":"
                    << g_serverVideoPort
                    << "\n";
            }


            lastHelloTime =
                now;
        }


        // ====================================================
        // Keepalive durante o stream
        //
        // Roteadores so mantem a porta UDP aberta enquanto
        // sair trafego daqui - e, com o stream rodando, o
        // receiver so recebe. Um pacote minusculo a cada 5s
        // mantem o caminho aberto (o client descarta).
        // ====================================================

        if (
            g_streamReceived &&
            now - lastHelloTime >= 5000)
        {
            sendto(
                g_udpSocket,
                "KEEP",
                4,
                0,
                reinterpret_cast<sockaddr*>(
                    &g_serverAddress
                ),
                sizeof(g_serverAddress)
            );


            lastHelloTime =
                now;
        }


        // ====================================================
        // Esperar dados UDP por até 200 ms
        //
        // Usamos select() para não ficar bloqueado
        // indefinidamente no recvfrom().
        // ====================================================

        fd_set readSet{};


        FD_ZERO(
            &readSet
        );


        FD_SET(
            g_udpSocket,
            &readSet
        );


        timeval timeout{};


        timeout.tv_sec =
            0;


        // Com frame em montagem, acorda a cada 5 ms pra
        // perceber perdas rapido; sem nada pendente, 200 ms.
        timeout.tv_usec =
            g_reassembler.HasPending()
            ? 5000
            : 200000;


        int result =
            select(
                0,
                &readSet,
                nullptr,
                nullptr,
                &timeout
            );


        if (!WatchKeepGoing())
            break;


        // ====================================================
        // Timeout
        // ====================================================

        if (result == 0)
            continue;


        // ====================================================
        // Erro
        // ====================================================

        if (result == SOCKET_ERROR)
        {
            int error =
                WSAGetLastError();


            if (g_running)
            {
                std::cout
                    << "\nselect() erro: "
                    << error
                    << "\n";
            }


            break;
        }


        // ====================================================
        // Há dados no socket
        // ====================================================

        if (!FD_ISSET(
                g_udpSocket,
                &readSet))
        {
            continue;
        }


        sockaddr_in senderAddress{};


        int senderAddressSize =
            sizeof(senderAddress);


        int received =
            recvfrom(
                g_udpSocket,

                buffer.data(),

                static_cast<int>(
                    buffer.size()
                ),

                0,

                reinterpret_cast<sockaddr*>(
                    &senderAddress
                ),

                &senderAddressSize
            );


        if (
            received ==
            SOCKET_ERROR)
        {
            if (!WatchKeepGoing())
                break;


            int error =
                WSAGetLastError();


            std::cout
                << "\nrecvfrom() erro: "
                << error
                << "\n";


            continue;
        }


        if (received <= 0)
            continue;


        // ====================================================
        // Recebemos alguma coisa.
        //
        // ProcessUdpPacket() verifica se é um pacote
        // de vídeo válido.
        // ====================================================

        // Tudo que chega do client vem cifrado. Pacote que nao
        // decifra (de outra origem, adulterado, ou anterior a
        // troca de chaves) e simplesmente ignorado.
        int plainSize =
            DecryptIncoming(
                CRYPTO_CHANNEL_VIDEO,
                buffer.data(),
                received,
                plainBuffer.data()
            );

        if (plainSize <= 0)
            continue;

        // Transmissao lotada: so avisa (o HELLO continua, e
        // entramos sozinhos quando alguem sair).
        if (plainSize == static_cast<int>(sizeof(VIEWERS_FULL_TAG)) &&
            std::memcmp(
                plainBuffer.data(),
                VIEWERS_FULL_TAG,
                sizeof(VIEWERS_FULL_TAG)) == 0)
        {
            if (g_hostFullAtMs == 0)
            {
                std::cout
                    << "Transmissao lotada - esperando vaga.\n";
            }

            g_hostFullAtMs = GetTickCount64();

            continue;
        }

        g_lastVideoPacketMs = GetTickCount64();

        // Sinal de vida (tela parada do outro lado): nada a
        // montar.
        if (plainSize == static_cast<int>(sizeof(VIDEO_ALIVE_TAG)) &&
            std::memcmp(
                plainBuffer.data(),
                VIDEO_ALIVE_TAG,
                sizeof(VIDEO_ALIVE_TAG)) == 0)
        {
            g_senderSendsAlive = true;

            continue;
        }


        ProcessUdpPacket(
            plainBuffer.data(),
            plainSize
        );


        // ====================================================
        // Se já temos resolução configurada, significa que
        // recebemos pelo menos um pacote de vídeo válido.
        // ====================================================

        if (
            g_frameWidth > 0 &&
            g_frameHeight > 0)
        {
            if (!g_streamReceived)
            {
                g_streamReceived =
                    true;

                // O stream veio pelo caminho alternativo?
                // Entao e por ele que seguem os keepalives.
                if (g_haveAltAddress &&
                    SameEndpoint(
                        senderAddress,
                        g_serverAltAddress))
                {
                    g_serverAddress =
                        g_serverAltAddress;
                }


                std::cout
                    << "\n========================================\n"
                    << "STREAM UDP RECEBIDO!\n"
                    << "Resolucao: "
                    << g_frameWidth
                    << "x"
                    << g_frameHeight
                    << "\n"
                    << "HELLO nao sera mais reenviado.\n"
                    << "========================================\n\n";
            }
        }
    }


    // Saindo so desta conexao (o programa continua): avisa
    // quem transmite pra liberar a vaga na hora, em vez de
    // esperar os 15 s sem sinal de vida.
    if (g_running &&
        g_udpSocket != INVALID_SOCKET)
    {
        sendto(
            g_udpSocket,
            "BYE1",
            4,
            0,
            reinterpret_cast<sockaddr*>(&g_serverAddress),
            sizeof(g_serverAddress)
        );
    }

    std::cout
        << "\nThread UDP encerrada.\n";
}


// ============================================================
// AudioReceiverThread
// ============================================================
//
// Auto-contida: cria seu próprio socket UDP (porta
// AUDIO_UDP_PORT), envia HELLO pro client (AUDIO_SERVER_UDP_PORT)
// e recebe/decodifica/toca o áudio - tudo em thread e socket
// independentes do vídeo, de propósito (evita que áudio fique
// enfileirado atrás do processamento de frames de vídeo).
// ============================================================

void AudioReceiverThread()
{
    // ========================================================
    // Socket
    // ========================================================

    SOCKET audioSocket =
        socket(
            AF_INET,
            SOCK_DGRAM,
            IPPROTO_UDP
        );


    if (audioSocket ==
        INVALID_SOCKET)
    {
        std::cout
            << "AudioReceiver: falha ao criar socket. "
            << "Erro: "
            << WSAGetLastError()
            << "\n";

        return;
    }


    sockaddr_in localAddress{};

    localAddress.sin_family =
        AF_INET;

    localAddress.sin_addr.s_addr =
        htonl(INADDR_ANY);

    localAddress.sin_port =
        htons(AUDIO_UDP_PORT);


    uint16_t localAudioPort =
        BindUdpWithFallback(
            audioSocket,
            AUDIO_UDP_PORT
        );

    if (localAudioPort == 0)
    {
        std::cout
            << "AudioReceiver: falha no bind. Erro: "
            << WSAGetLastError()
            << "\n";

        closesocket(audioSocket);

        return;
    }


    sockaddr_in serverAddress{};

    serverAddress.sin_family =
        AF_INET;

    serverAddress.sin_port =
        htons(g_serverAudioPort);


    inet_pton(
        AF_INET,
        g_serverIp.c_str(),
        &serverAddress.sin_addr
    );


    AnnounceToSession(
        audioSocket,
        true
    );


    // Caminho alternativo (ver g_serverAltIp).
    sockaddr_in altAddress{};

    bool haveAlt =
        !g_serverAltIp.empty() &&
        MakeEndpoint(
            g_serverAltIp,
            g_serverAltAudioPort,
            altAddress) &&
        !SameEndpoint(
            altAddress,
            serverAddress);


    std::cout
        << "AudioReceiver: escutando na porta "
        << localAudioPort
        << ", servidor em "
        << g_serverIp
        << ":"
        << g_serverAudioPort
        << "\n";


    // ========================================================
    // Decoder + playback
    // ========================================================

    if (!g_audioDecoder.Start())
    {
        std::cout
            << "AudioReceiver: falha ao iniciar "
            << "decoder Opus.\n";

        closesocket(audioSocket);

        return;
    }


    if (!g_audioPlayback.Start())
    {
        std::cout
            << "AudioReceiver: falha ao iniciar "
            << "reprodução.\n";

        g_audioDecoder.Stop();

        closesocket(audioSocket);

        return;
    }


    // ========================================================
    // Estado de sequência (deteccao de perda p/ PLC)
    // ========================================================

    bool haveSequence =
        false;

    uint32_t lastSequence =
        0;

    bool streamReceived =
        false;


    std::vector<char> buffer(
        AUDIO_UDP_PACKET_SIZE +
        CRYPTO_OVERHEAD
    );

    std::vector<char> plainAudio(
        AUDIO_UDP_PACKET_SIZE
    );


    ULONGLONG lastHelloTime =
        0;


    while (WatchKeepGoing())
    {
        // ====================================================
        // Reenviar HELLO periodicamente ate receber audio
        // ====================================================

        ULONGLONG now =
            GetTickCount64();


        if (!streamReceived &&
            (lastHelloTime == 0 ||
             now - lastHelloTime >= 1000))
        {
            uint8_t hello[CRYPTO_HELLO_AUTH_SIZE];

            int helloSize =
                BuildHelloPacket(
                    CRYPTO_CHANNEL_AUDIO,
                    hello
                );

            sendto(
                audioSocket,
                reinterpret_cast<const char*>(hello),
                helloSize,
                0,
                reinterpret_cast<sockaddr*>(
                    &serverAddress
                ),
                sizeof(serverAddress)
            );

            if (haveAlt)
            {
                sendto(
                    audioSocket,
                    reinterpret_cast<const char*>(hello),
                    helloSize,
                    0,
                    reinterpret_cast<sockaddr*>(
                        &altAddress
                    ),
                    sizeof(altAddress)
                );
            }


            lastHelloTime =
                now;
        }


        // Keepalive durante o stream (mesmo motivo do video:
        // manter a porta aberta no roteador).
        if (streamReceived &&
            now - lastHelloTime >= 5000)
        {
            sendto(
                audioSocket,
                "KEEP",
                4,
                0,
                reinterpret_cast<sockaddr*>(
                    &serverAddress
                ),
                sizeof(serverAddress)
            );

            lastHelloTime =
                now;
        }


        // ====================================================
        // Esperar dados por ate 200ms
        // ====================================================

        fd_set readSet{};

        FD_ZERO(&readSet);

        FD_SET(
            audioSocket,
            &readSet
        );


        timeval timeout{};

        timeout.tv_sec = 0;

        timeout.tv_usec = 200000;


        int result =
            select(
                0,
                &readSet,
                nullptr,
                nullptr,
                &timeout
            );


        if (!WatchKeepGoing())
            break;


        if (result <= 0)
            continue;


        sockaddr_in fromAddress{};

        int fromSize =
            sizeof(fromAddress);


        int received =
            recvfrom(
                audioSocket,
                buffer.data(),
                static_cast<int>(
                    buffer.size()
                ),
                0,
                reinterpret_cast<sockaddr*>(
                    &fromAddress
                ),
                &fromSize
            );


        if (received <= 0)
        {
            continue;
        }


        // Decifra e segue trabalhando no mesmo buffer, ja com
        // o conteudo original (header + Opus).
        {
            int plainSize =
                DecryptIncoming(
                    CRYPTO_CHANNEL_AUDIO,
                    buffer.data(),
                    received,
                    plainAudio.data()
                );

            if (plainSize <= 0)
                continue;

            std::memcpy(
                buffer.data(),
                plainAudio.data(),
                static_cast<size_t>(plainSize)
            );

            received =
                plainSize;
        }


        if (received <
            static_cast<int>(
                AUDIO_HEADER_SIZE
            ))
        {
            continue;
        }


        // ====================================================
        // Parse header
        // ====================================================

        AudioPacketHeader header{};

        std::memcpy(
            &header,
            buffer.data(),
            AUDIO_HEADER_SIZE
        );


        header.magic =
            ntohl(header.magic);

        header.sequence =
            ntohl(header.sequence);

        header.timestampMs =
            ntohl(header.timestampMs);

        header.payloadSize =
            ntohl(header.payloadSize);


        if (header.magic !=
            AUDIO_PROTOCOL_MAGIC)
        {
            continue;
        }


        if (header.payloadSize == 0 ||
            header.payloadSize >
                AUDIO_UDP_MAX_PAYLOAD)
        {
            continue;
        }


        if (received !=
            static_cast<int>(
                AUDIO_HEADER_SIZE +
                header.payloadSize))
        {
            continue;
        }


        if (!streamReceived)
        {
            streamReceived =
                true;

            if (haveAlt &&
                SameEndpoint(
                    fromAddress,
                    altAddress))
            {
                serverAddress =
                    altAddress;
            }


            std::cout
                << "\n========================================\n"
                << "STREAM DE AUDIO RECEBIDO!\n"
                << "========================================\n\n";
        }


        EstablishSyncBaseline(
            header.timestampMs
        );


        // ====================================================
        // Deteccao de perda -> PLC (packet loss concealment)
        // ====================================================

        if (haveSequence)
        {
            uint32_t expected =
                lastSequence + 1;


            if (header.sequence >
                expected)
            {
                uint32_t missing =
                    header.sequence -
                    expected;


                // Limite de seguranca - nao gera concealment
                // absurdo em reconexoes/saltos grandes.

                if (missing > 10)
                {
                    missing = 10;
                }


                for (uint32_t i = 0;
                     i < missing;
                     ++i)
                {
                    std::vector<float> concealed;


                    if (g_audioDecoder.DecodeLost(
                            concealed))
                    {
                        g_audioPlayback.PushSamples(
                            concealed
                        );
                    }
                }
            }
        }


        haveSequence =
            true;

        lastSequence =
            header.sequence;


        // ====================================================
        // Decode + tocar
        // ====================================================

        std::vector<float> pcm;


        if (g_audioDecoder.Decode(
                reinterpret_cast<const unsigned char*>(
                    buffer.data() +
                        AUDIO_HEADER_SIZE
                ),
                header.payloadSize,
                pcm))
        {
            g_audioPlayback.PushSamples(
                pcm
            );
        }
    }


    g_audioPlayback.Stop();

    g_audioDecoder.Stop();

    // (ver o fim do ReceiverThread)
    if (g_running)
    {
        sendto(
            audioSocket,
            "BYE1",
            4,
            0,
            reinterpret_cast<sockaddr*>(&serverAddress),
            sizeof(serverAddress)
        );
    }

    closesocket(
        audioSocket
    );


    std::cout
        << "\nThread de audio encerrada.\n";
}
