// Colaê - tela, som e voz direto entre amigos
// Copyright (c) 2026 Nikao1 (github.com/Nikao1) - licença MIT (ver LICENSE)

#include "receiver_internal.h"


// ============================================================
// RENDERIZADOR DIRECT3D 11
// ============================================================
//
// Shaders embutidos como texto HLSL, compilados em tempo de
// execução. Desenha um quad de tela cheia (sem vertex buffer -
// os 4 cantos vêm direto do SV_VertexID) escalado pelo fator
// calculado no cbuffer, preservando a proporção (letterbox) -
// exatamente a mesma lógica de antes, só que feita pela GPU
// via shader em vez de aritmética manual + StretchDIBits.
// ============================================================

static const char* kShaderSource =
    "cbuffer TransformBuffer : register(b0)\n"
    "{\n"
    "    float2 scale;\n"
    "    float2 padding;\n"
    "};\n"
    "\n"
    "struct VSOutput\n"
    "{\n"
    "    float4 pos : SV_POSITION;\n"
    "    float2 uv : TEXCOORD0;\n"
    "};\n"
    "\n"
    "VSOutput VSMain(uint id : SV_VertexID)\n"
    "{\n"
    "    float2 positions[4] =\n"
    "    {\n"
    "        float2(-1.0, -1.0),\n"
    "        float2(-1.0,  1.0),\n"
    "        float2( 1.0, -1.0),\n"
    "        float2( 1.0,  1.0)\n"
    "    };\n"
    "\n"
    "    float2 uvs[4] =\n"
    "    {\n"
    "        float2(0.0, 1.0),\n"
    "        float2(0.0, 0.0),\n"
    "        float2(1.0, 1.0),\n"
    "        float2(1.0, 0.0)\n"
    "    };\n"
    "\n"
    "    VSOutput output;\n"
    "    output.pos = float4(positions[id] * scale, 0.0, 1.0);\n"
    "    output.uv = uvs[id];\n"
    "    return output;\n"
    "}\n"
    "\n"
    "Texture2D videoTexture : register(t0);\n"
    "SamplerState videoSampler : register(s0);\n"
    "\n"
    "float4 PSMain(VSOutput input) : SV_TARGET\n"
    "{\n"
    "    return videoTexture.Sample(videoSampler, input.uv);\n"
    "}\n";


// ============================================================
// CreateRenderTargetView
// ============================================================
//
// (Re)cria a view do back buffer atual do swap chain. Chamado
// na inicialização e sempre que o swap chain é redimensionado.
// ============================================================

bool CreateRenderTargetView()
{
    ComPtr<ID3D11Texture2D> backBuffer;


    HRESULT hr =
        g_swapChain->GetBuffer(
            0,
            __uuidof(ID3D11Texture2D),
            reinterpret_cast<void**>(
                backBuffer.GetAddressOf()
            )
        );


    if (FAILED(hr))
    {
        std::cout
            << "Renderer: falha ao obter back buffer. "
            << "HRESULT: 0x"
            << std::hex
            << hr
            << std::dec
            << "\n";

        return false;
    }


    hr =
        g_rendererDevice->CreateRenderTargetView(
            backBuffer.Get(),
            nullptr,
            g_renderTargetView.ReleaseAndGetAddressOf()
        );


    return SUCCEEDED(hr);
}


// ============================================================
// InitializeD3D11Renderer
// ============================================================

bool InitializeD3D11Renderer(
    HWND hwnd)
{
    RECT clientRect{};

    GetClientRect(
        hwnd,
        &clientRect
    );


    UINT initialWidth =
        static_cast<UINT>(
            clientRect.right - clientRect.left
        );

    UINT initialHeight =
        static_cast<UINT>(
            clientRect.bottom - clientRect.top
        );


    if (initialWidth == 0)
        initialWidth = 1;

    if (initialHeight == 0)
        initialHeight = 1;


    // --------------------------------------------------------
    // Device + swap chain
    // --------------------------------------------------------

    DXGI_SWAP_CHAIN_DESC scd{};

    scd.BufferCount = 1;
    scd.BufferDesc.Width = initialWidth;
    scd.BufferDesc.Height = initialHeight;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.SampleDesc.Quality = 0;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;


    D3D_FEATURE_LEVEL featureLevel{};


    HRESULT hr =
        D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            0,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &scd,
            g_swapChain.GetAddressOf(),
            g_rendererDevice.GetAddressOf(),
            &featureLevel,
            g_rendererContext.GetAddressOf()
        );


    if (FAILED(hr))
    {
        std::cout
            << "Renderer: D3D11CreateDeviceAndSwapChain "
            << "falhou. HRESULT: 0x"
            << std::hex
            << hr
            << std::dec
            << "\n";

        return false;
    }


    if (!CreateRenderTargetView())
    {
        return false;
    }


    // --------------------------------------------------------
    // Shaders
    // --------------------------------------------------------

    ComPtr<ID3DBlob> vsBlob;
    ComPtr<ID3DBlob> psBlob;
    ComPtr<ID3DBlob> errorBlob;


    hr =
        D3DCompile(
            kShaderSource,
            strlen(kShaderSource),
            nullptr,
            nullptr,
            nullptr,
            "VSMain",
            "vs_4_0",
            0,
            0,
            vsBlob.GetAddressOf(),
            errorBlob.GetAddressOf()
        );


    if (FAILED(hr))
    {
        std::cout
            << "Renderer: falha ao compilar vertex shader. "
            << (errorBlob
                ? static_cast<const char*>(
                    errorBlob->GetBufferPointer())
                : "erro desconhecido")
            << "\n";

        return false;
    }


    errorBlob.Reset();


    hr =
        D3DCompile(
            kShaderSource,
            strlen(kShaderSource),
            nullptr,
            nullptr,
            nullptr,
            "PSMain",
            "ps_4_0",
            0,
            0,
            psBlob.GetAddressOf(),
            errorBlob.GetAddressOf()
        );


    if (FAILED(hr))
    {
        std::cout
            << "Renderer: falha ao compilar pixel shader. "
            << (errorBlob
                ? static_cast<const char*>(
                    errorBlob->GetBufferPointer())
                : "erro desconhecido")
            << "\n";

        return false;
    }


    hr =
        g_rendererDevice->CreateVertexShader(
            vsBlob->GetBufferPointer(),
            vsBlob->GetBufferSize(),
            nullptr,
            g_vertexShader.GetAddressOf()
        );

    if (FAILED(hr))
        return false;


    hr =
        g_rendererDevice->CreatePixelShader(
            psBlob->GetBufferPointer(),
            psBlob->GetBufferSize(),
            nullptr,
            g_pixelShader.GetAddressOf()
        );

    if (FAILED(hr))
        return false;


    // --------------------------------------------------------
    // Sampler (filtragem bilinear - suaviza o escalonamento)
    // --------------------------------------------------------

    D3D11_SAMPLER_DESC sampDesc{};

    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;


    hr =
        g_rendererDevice->CreateSamplerState(
            &sampDesc,
            g_samplerState.GetAddressOf()
        );

    if (FAILED(hr))
        return false;


    // --------------------------------------------------------
    // Constant buffer (fator de escala do letterbox)
    // --------------------------------------------------------

    D3D11_BUFFER_DESC cbDesc{};

    cbDesc.ByteWidth = sizeof(TransformData);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;


    hr =
        g_rendererDevice->CreateBuffer(
            &cbDesc,
            nullptr,
            g_transformBuffer.GetAddressOf()
        );

    if (FAILED(hr))
        return false;


    std::cout
        << "Renderer: Direct3D 11 inicializado com sucesso.\n";


    return true;
}


// ============================================================
// EnsureVideoTexture
// ============================================================
//
// Cria (ou recria, se o tamanho mudou) a textura dinâmica que
// recebe os pixels BGRA decodificados a cada frame.
// ============================================================

bool EnsureVideoTexture(
    uint32_t width,
    uint32_t height)
{
    if (g_videoTexture &&
        width == g_videoTextureWidth &&
        height == g_videoTextureHeight)
    {
        return true;
    }


    D3D11_TEXTURE2D_DESC desc{};

    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;


    ComPtr<ID3D11Texture2D> texture;


    HRESULT hr =
        g_rendererDevice->CreateTexture2D(
            &desc,
            nullptr,
            texture.GetAddressOf()
        );


    if (FAILED(hr))
    {
        std::cout
            << "Renderer: falha ao criar textura de video "
            << "("
            << width
            << "x"
            << height
            << "). HRESULT: 0x"
            << std::hex
            << hr
            << std::dec
            << "\n";

        return false;
    }


    ComPtr<ID3D11ShaderResourceView> srv;


    hr =
        g_rendererDevice->CreateShaderResourceView(
            texture.Get(),
            nullptr,
            srv.GetAddressOf()
        );


    if (FAILED(hr))
    {
        return false;
    }


    g_videoTexture =
        texture;

    g_videoSRV =
        srv;

    g_videoTextureWidth =
        width;

    g_videoTextureHeight =
        height;


    return true;
}


// ============================================================
// ResizeRenderer
// ============================================================
//
// Chamado no WM_SIZE. Libera a render target view antiga,
// redimensiona os buffers do swap chain, e recria a view.
// ============================================================

void ResizeRenderer(
    uint32_t width,
    uint32_t height)
{
    if (!g_swapChain ||
        width == 0 ||
        height == 0)
    {
        return;
    }


    std::lock_guard<std::mutex> lock(
        g_rendererMutex
    );


    g_renderTargetView.Reset();


    HRESULT hr =
        g_swapChain->ResizeBuffers(
            0,
            width,
            height,
            DXGI_FORMAT_UNKNOWN,
            0
        );


    if (FAILED(hr))
    {
        std::cout
            << "Renderer: ResizeBuffers falhou. HRESULT: 0x"
            << std::hex
            << hr
            << std::dec
            << "\n";

        return;
    }


    CreateRenderTargetView();
}
