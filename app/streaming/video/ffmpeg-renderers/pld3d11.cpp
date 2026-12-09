#include "pld3d11.h"

#include "streaming/streamutils.h"

#include <QByteArray>

#include <SDL_syswm.h>

#include <cstdint>

// libplacebo log level override, mirrors PLVK_LOG_LEVEL
static void plD3D11LogCb(void*, enum pl_log_level level, const char* msg)
{
    switch (level) {
    case PL_LOG_FATAL:
        SDL_LogCritical(SDL_LOG_CATEGORY_APPLICATION, "libplacebo: %s", msg);
        break;
    case PL_LOG_ERR:
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "libplacebo: %s", msg);
        break;
    case PL_LOG_WARN:
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "libplacebo: %s", msg);
        break;
    case PL_LOG_INFO:
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "libplacebo: %s", msg);
        break;
    case PL_LOG_DEBUG:
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "libplacebo: %s", msg);
        break;
    case PL_LOG_NONE:
    case PL_LOG_TRACE:
    default:
        SDL_LogVerbose(SDL_LOG_CATEGORY_APPLICATION, "libplacebo: %s", msg);
        break;
    }
}

struct ScalerEntry {
    const char* name;
    const struct pl_filter_config* config;
};

static const ScalerEntry k_Scalers[] = {
    { "bilinear",         &pl_filter_bilinear },
    { "bicubic",          &pl_filter_bicubic },
    { "catmull_rom",      &pl_filter_catmull_rom },
    { "mitchell",         &pl_filter_mitchell },
    { "gaussian",         &pl_filter_gaussian },
    { "spline16",         &pl_filter_spline16 },
    { "spline36",         &pl_filter_spline36 },
    { "spline64",         &pl_filter_spline64 },
    { "lanczos",          &pl_filter_lanczos },
    { "ewa_lanczos",      &pl_filter_ewa_lanczos },
    { "ewa_lanczossharp", &pl_filter_ewa_lanczossharp },
};

static enum pl_color_system mapColorSystem(int avColorspace)
{
    switch (avColorspace) {
    case AVCOL_SPC_BT709:
        return PL_COLOR_SYSTEM_BT_709;
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_BT470BG:
        return PL_COLOR_SYSTEM_BT_601;
    case AVCOL_SPC_SMPTE240M:
        return PL_COLOR_SYSTEM_SMPTE_240M;
    case AVCOL_SPC_BT2020_NCL:
        return PL_COLOR_SYSTEM_BT_2020_NC;
    case AVCOL_SPC_BT2020_CL:
        return PL_COLOR_SYSTEM_BT_2020_C;
    default:
        // Moonlight's host side always encodes BT.709 for SDR streams
        return PL_COLOR_SYSTEM_BT_709;
    }
}

static enum pl_color_primaries mapPrimaries(int avPrimaries)
{
    switch (avPrimaries) {
    case AVCOL_PRI_BT709:
        return PL_COLOR_PRIM_BT_709;
    case AVCOL_PRI_BT470M:
        return PL_COLOR_PRIM_BT_470M;
    case AVCOL_PRI_BT470BG:
        return PL_COLOR_PRIM_BT_601_625;
    case AVCOL_PRI_SMPTE170M:
    case AVCOL_PRI_SMPTE240M:
        return PL_COLOR_PRIM_BT_601_525;
    case AVCOL_PRI_BT2020:
        return PL_COLOR_PRIM_BT_2020;
    default:
        return PL_COLOR_PRIM_BT_709;
    }
}

static enum pl_color_transfer mapTransfer(int avTrc)
{
    switch (avTrc) {
    case AVCOL_TRC_SMPTE2084:
        return PL_COLOR_TRC_PQ;
    case AVCOL_TRC_ARIB_STD_B67:
        return PL_COLOR_TRC_HLG;
    case AVCOL_TRC_IEC61966_2_1:
        return PL_COLOR_TRC_SRGB;
    case AVCOL_TRC_GAMMA22:
        return PL_COLOR_TRC_GAMMA22;
    case AVCOL_TRC_BT709:
    case AVCOL_TRC_SMPTE170M:
    default:
        // SDR video is mastered against BT.1886 (CRT gamma), which is what
        // the host's encoder targets.
        return PL_COLOR_TRC_BT_1886;
    }
}

static enum pl_chroma_location mapChromaLocation(int avLocation)
{
    switch (avLocation) {
    case AVCHROMA_LOC_CENTER:
        return PL_CHROMA_CENTER;
    case AVCHROMA_LOC_TOPLEFT:
        return PL_CHROMA_TOP_LEFT;
    case AVCHROMA_LOC_TOP:
        return PL_CHROMA_TOP_CENTER;
    case AVCHROMA_LOC_BOTTOMLEFT:
        return PL_CHROMA_BOTTOM_LEFT;
    case AVCHROMA_LOC_BOTTOM:
        return PL_CHROMA_BOTTOM_CENTER;
    case AVCHROMA_LOC_LEFT:
    default:
        return PL_CHROMA_LEFT;
    }
}

PlD3D11Renderer::PlD3D11Renderer(const QString& scaler) :
    IFFmpegRenderer(RendererType::PlD3D11),
    m_AdapterIndex(-1),
    m_OutputIndex(0),
    m_DisplayWidth(0),
    m_DisplayHeight(0),
    m_AllowTearing(false),
    m_ContextLock(nullptr),
    m_HwDeviceContext(nullptr),
    m_Log(nullptr),
    m_D3D11(nullptr),
    m_Gpu(nullptr),
    m_Renderer(nullptr),
    m_Backbuffer(nullptr),
    m_Scaler(&pl_filter_lanczos),
    m_ScalerName("lanczos"),
    m_RequestedScaler(scaler),
    m_PlaneUpscaler(nullptr),
    m_PlaneUpscalerName("bilinear"),
    m_TimestampPending(false),
    m_TextureWidth(0),
    m_TextureHeight(0),
    m_FixVerticalOffset(true),
    m_LoggedSourceInfo(false),
    m_PassLogBudget(0),
    m_FirstFrameDone(false),
    m_StatFrames(0),
    m_StatCpuMs(0.0),
    m_StatGpuMs(0.0),
    m_StatGpuSamples(0),
    m_StatStartTime(0),
    m_LastStatsLogTime(0)
{
    // The base class leaves this uninitialized; a garbage value would make the
    // decoder skip the remaining hwaccels or blacklist this renderer entirely.
    m_InitFailureReason = InitFailureReason::Unknown;
}

PlD3D11Renderer::~PlD3D11Renderer()
{
    // Everything allocated from pl_gpu must go before pl_d3d11_destroy()
    if (m_Gpu != nullptr) {
        pl_gpu_finish(m_Gpu);
    }

    releaseDecoderPlanes();

    if (m_Gpu != nullptr) {
        pl_tex_destroy(m_Gpu, &m_Backbuffer);
    }

    pl_renderer_destroy(&m_Renderer);
    pl_d3d11_destroy(&m_D3D11);
    pl_log_destroy(&m_Log);

    av_buffer_unref(&m_HwDeviceContext);

    if (m_ContextLock != nullptr) {
        SDL_DestroyMutex(m_ContextLock);
        m_ContextLock = nullptr;
    }
}

bool PlD3D11Renderer::isEnabled()
{
    QByteArray value = qgetenv("MOONLIGHT_PL_D3D11");
    return !value.isEmpty() && value != "0";
}

void PlD3D11Renderer::lockContext(void* lock_ctx)
{
    auto me = (PlD3D11Renderer*)lock_ctx;
    SDL_LockMutex(me->m_ContextLock);
}

void PlD3D11Renderer::unlockContext(void* lock_ctx)
{
    auto me = (PlD3D11Renderer*)lock_ctx;
    SDL_UnlockMutex(me->m_ContextLock);
}

bool PlD3D11Renderer::createDevice()
{
    const D3D_FEATURE_LEVEL supportedFeatureLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };

    HRESULT hr = CreateDXGIFactory2(0, __uuidof(IDXGIFactory5), (void**)&m_Factory);
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] CreateDXGIFactory2() failed: %x", hr);
        return false;
    }

    // Try the adapter driving the window's display first, then any other
    // hardware adapter. Software adapters are never acceptable here.
    for (int attempt = 0; attempt < 8; attempt++) {
        int adapterIndex = (attempt == 0) ? m_AdapterIndex : (attempt - 1);
        if (attempt > 0 && adapterIndex == m_AdapterIndex) {
            continue;
        }

        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        hr = m_Factory->EnumAdapters1(adapterIndex, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        else if (FAILED(hr)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] EnumAdapters1() failed: %x", hr);
            break;
        }

        DXGI_ADAPTER_DESC1 adapterDesc;
        if (FAILED(adapter->GetDesc1(&adapterDesc))) {
            continue;
        }
        if (adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            continue;
        }

        Microsoft::WRL::ComPtr<ID3D11Device> device;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceContext;
        D3D_FEATURE_LEVEL featureLevel;

        hr = D3D11CreateDevice(adapter.Get(),
                               D3D_DRIVER_TYPE_UNKNOWN,
                               nullptr,
                               D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               supportedFeatureLevels,
                               SDL_arraysize(supportedFeatureLevels),
                               D3D11_SDK_VERSION,
                               &device,
                               &featureLevel,
                               &deviceContext);
        if (FAILED(hr)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "[pl-d3d11] D3D11CreateDevice() failed on adapter %d: %x",
                        adapterIndex, hr);
            continue;
        }

        m_AdapterIndex = adapterIndex;
        m_Device = device;
        m_DeviceContext = deviceContext;

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] D3D11 device: %S (vendor %x device %x) feature level %x",
                    adapterDesc.Description,
                    adapterDesc.VendorId,
                    adapterDesc.DeviceId,
                    (int)featureLevel);
        return true;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] No usable D3D11 hardware device found");
    return false;
}

bool PlD3D11Renderer::createHwDeviceContext()
{
    m_ContextLock = SDL_CreateMutex();
    if (m_ContextLock == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] SDL_CreateMutex() failed: %s", SDL_GetError());
        return false;
    }

    m_HwDeviceContext = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (m_HwDeviceContext == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] Failed to allocate D3D11VA device context");
        return false;
    }

    AVHWDeviceContext* deviceContext = (AVHWDeviceContext*)m_HwDeviceContext->data;
    AVD3D11VADeviceContext* d3d11vaDeviceContext = (AVD3D11VADeviceContext*)deviceContext->hwctx;

    // FFmpeg takes ownership of these references
    m_Device.CopyTo(&d3d11vaDeviceContext->device);
    m_DeviceContext.CopyTo(&d3d11vaDeviceContext->device_context);

    d3d11vaDeviceContext->lock = lockContext;
    d3d11vaDeviceContext->unlock = unlockContext;
    d3d11vaDeviceContext->lock_ctx = this;

    int err = av_hwdevice_ctx_init(m_HwDeviceContext);
    if (err < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] av_hwdevice_ctx_init() failed: %d", err);
        return false;
    }

    return true;
}

bool PlD3D11Renderer::createPlaceboDevice()
{
    bool ok;

    pl_log_params logParams = pl_log_default_params;
    logParams.log_cb = plD3D11LogCb;
    logParams.log_level = (pl_log_level)qEnvironmentVariableIntValue("MOONLIGHT_PL_D3D11_LOG", &ok);
    if (!ok) {
        logParams.log_level = PL_LOG_WARN;
    }

    m_Log = pl_log_create(PL_API_VER, &logParams);
    if (m_Log == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] pl_log_create() failed");
        return false;
    }

    // Wrap the device we already use for decoding, so decoder output textures
    // can be wrapped zero-copy later on.
    struct pl_d3d11_params params = pl_d3d11_default_params;
    params.device = m_Device.Get();
    params.allow_software = false;

    m_D3D11 = pl_d3d11_create(m_Log, &params);
    if (m_D3D11 == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] pl_d3d11_create() failed");
        return false;
    }

    m_Gpu = m_D3D11->gpu;

    m_Renderer = pl_renderer_create(m_Log, m_Gpu);
    if (m_Renderer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] pl_renderer_create() failed");
        return false;
    }

    return true;
}

bool PlD3D11Renderer::createSwapchain()
{
    DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
    swapChainDesc.Stereo = FALSE;
    swapChainDesc.SampleDesc.Count = 1;
    swapChainDesc.SampleDesc.Quality = 0;
    swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapChainDesc.Scaling = DXGI_SCALING_STRETCH;
    swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swapChainDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

    // Same buffer count reasoning as D3D11VARenderer: 3 front buffers that
    // Present() replaces when SyncInterval is 0, one back buffer, and one for
    // DWM to hold for DirectFlip.
    swapChainDesc.BufferCount = 3 + 1 + 1;
    swapChainDesc.Width = m_DisplayWidth;
    swapChainDesc.Height = m_DisplayHeight;

    if (!m_DecoderParams.enableVsync) {
        BOOL allowTearing = FALSE;
        HRESULT hr = m_Factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                    &allowTearing,
                                                    sizeof(allowTearing));
        if (SUCCEEDED(hr) && allowTearing) {
            swapChainDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
            m_AllowTearing = true;
        }
    }

    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(m_DecoderParams.window, &info)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] SDL_GetWindowWMInfo() failed: %s", SDL_GetError());
        return false;
    }
    SDL_assert(info.subsystem == SDL_SYSWM_WINDOWS);

    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
    HRESULT hr = m_Factory->CreateSwapChainForHwnd(m_Device.Get(),
                                                   info.info.win.window,
                                                   &swapChainDesc,
                                                   nullptr,
                                                   nullptr,
                                                   &swapChain);
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] CreateSwapChainForHwnd() failed: %x", hr);
        return false;
    }

    hr = swapChain.As(&m_SwapChain);
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] QueryInterface(IDXGISwapChain4) failed: %x", hr);
        return false;
    }

    // Alt+Enter and window message snooping must be off to stay consistent with
    // the other renderers (rendering happens on its own thread).
    hr = m_Factory->MakeWindowAssociation(info.info.win.window, DXGI_MWA_NO_WINDOW_CHANGES);
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] MakeWindowAssociation() failed: %x", hr);
        return false;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[pl-d3d11] swapchain %dx%d, tearing %s",
                m_DisplayWidth, m_DisplayHeight, m_AllowTearing ? "enabled" : "disabled");

    return true;
}

bool PlD3D11Renderer::createSwapchainDependentResources()
{
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
    HRESULT hr = m_SwapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer));
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] IDXGISwapChain::GetBuffer() failed: %x", hr);
        return false;
    }

    hr = m_Device->CreateRenderTargetView(backbuffer.Get(), nullptr, &m_RenderTargetView);
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] CreateRenderTargetView() failed: %x", hr);
        return false;
    }

    return wrapBackbuffer();
}

bool PlD3D11Renderer::wrapBackbuffer()
{
    pl_tex_destroy(m_Gpu, &m_Backbuffer);

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer;
    HRESULT hr = m_SwapChain->GetBuffer(0, IID_PPV_ARGS(&backbuffer));
    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] GetBuffer() failed: %x", hr);
        return false;
    }

    struct pl_d3d11_wrap_params params = {};
    params.tex = backbuffer.Get();
    m_Backbuffer = pl_d3d11_wrap(m_Gpu, &params);
    if (m_Backbuffer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] pl_d3d11_wrap() on the swapchain backbuffer failed");
        return false;
    }

    // pl_render_image() requires its target plane to be renderable. If the
    // backend declined to expose the backbuffer as a render target we cannot
    // use it, and the whole point of this renderer would be lost.
    if (!m_Backbuffer->params.renderable) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "[pl-d3d11] swapchain backbuffer is not renderable through libplacebo");
        pl_tex_destroy(m_Gpu, &m_Backbuffer);
        return false;
    }

    return true;
}

bool PlD3D11Renderer::initialize(PDECODER_PARAMETERS params)
{
    m_DecoderParams = *params;

    // On by default; MOONLIGHT_PL_D3D11_FIXOFFSET=0 restores the old sampling
    // path (picture squeezed by the CTB padding) for A/B comparison on a driver
    // that rejects the padded view.
    if (qEnvironmentVariableIsSet("MOONLIGHT_PL_D3D11_FIXOFFSET")) {
        m_FixVerticalOffset = qEnvironmentVariableIntValue("MOONLIGHT_PL_D3D11_FIXOFFSET") != 0;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[pl-d3d11] vertical offset fix: %s",
                m_FixVerticalOffset ? "on (padded plane views)" : "off");

    // PoC scope: everything except 8-bit 4:2:0 is left to D3D11VARenderer.
    if (params->videoFormat & (VIDEO_FORMAT_MASK_10BIT | VIDEO_FORMAT_MASK_YUV444)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] Skipping video format 0x%x (PoC handles SDR 8-bit 4:2:0 only)",
                    params->videoFormat);
        return false;
    }

    if (!SDL_DXGIGetOutputInfo(SDL_GetWindowDisplayIndex(params->window),
                               &m_AdapterIndex, &m_OutputIndex)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "[pl-d3d11] SDL_DXGIGetOutputInfo() failed: %s",
                     SDL_GetError());
        return false;
    }

    SDL_GetWindowSize(params->window, &m_DisplayWidth, &m_DisplayHeight);
    if (m_DisplayWidth <= 0 || m_DisplayHeight <= 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "[pl-d3d11] Window has no drawable area (%dx%d)",
                     m_DisplayWidth, m_DisplayHeight);
        return false;
    }

    if (!createDevice()) {
        return false;
    }

    if (!createHwDeviceContext()) {
        return false;
    }

    if (!createPlaceboDevice()) {
        return false;
    }

    if (!createSwapchain()) {
        return false;
    }

    if (!createSwapchainDependentResources()) {
        return false;
    }

    // Resolve the scaler before anything logs a frame
    m_Scaler = selectScaler(&m_ScalerName);
    m_PlaneUpscaler = selectPlaneUpscaler(&m_PlaneUpscalerName);

    createTimestampQueries();

    m_StatStartTime = SDL_GetTicks();
    m_LastStatsLogTime = m_StatStartTime;

    // Dump the first frame's pass breakdown; refilled at every stats line.
    m_PassLogBudget = (qgetenv("MOONLIGHT_PL_D3D11_PASSES") == "0") ? 0 : 40;

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[pl-d3d11] Initialized: scaler=%s, chroma upscaler=%s, %dx%d -> %dx%d%s",
                m_ScalerName, m_PlaneUpscalerName,
                params->width, params->height,
                m_DisplayWidth, m_DisplayHeight,
                params->ignoreAspectRatio ? " (stretch)" : "");

    return true;
}

const struct pl_filter_config* PlD3D11Renderer::selectScaler(const char** outName) const
{
    // Priority: the environment variable (A/B testing) beats the preference
    // passed in by the renderer factory, which beats the plain default.
    QByteArray requested = qgetenv("MOONLIGHT_PL_D3D11_SCALE").trimmed().toLower();
    const bool fromEnv = !requested.isEmpty();
    if (!fromEnv) {
        requested = m_RequestedScaler.trimmed().toLower().toLatin1();
    }

    if (!requested.isEmpty()) {
        for (const ScalerEntry& entry : k_Scalers) {
            if (requested == entry.name) {
                *outName = entry.name;
                return entry.config;
            }
        }

        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] Unknown scaler '%s' (%s), falling back to bilinear",
                    requested.constData(), fromEnv ? "MOONLIGHT_PL_D3D11_SCALE" : "preference");
    }

    // Reaching this renderer with the plain "bilinear" preference means the
    // user forced it through the environment; keep it cheap rather than
    // silently picking something multi-tap.
    *outName = "bilinear";
    return &pl_filter_bilinear;
}

const struct pl_filter_config* PlD3D11Renderer::selectPlaneUpscaler(const char** outName) const
{
    // A 4:2:0 chroma plane is half resolution in both axes, so upsampling it
    // with a 4-tap spline buys nothing visible but costs a full extra pass over
    // the frame. Default to libplacebo's built-in (texture unit) bilinear
    // sampling instead.
    //
    // Note: NULL would NOT do that - libplacebo treats NULL as "no override",
    // i.e. inherit the frame upscaler. It has to be &pl_filter_bilinear.
    QByteArray requested = qgetenv("MOONLIGHT_PL_D3D11_CHROMA").trimmed().toLower();

    if (requested.isEmpty() || requested == "bilinear" || requested == "hw") {
        *outName = "bilinear";
        return &pl_filter_bilinear;
    }

    if (requested == "nearest") {
        *outName = "nearest";
        return &pl_filter_nearest;
    }

    if (requested == "same" || requested == "inherit") {
        // NULL = no override, i.e. chroma follows MOONLIGHT_PL_D3D11_SCALE
        *outName = m_ScalerName;
        return nullptr;
    }

    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "[pl-d3d11] Unknown MOONLIGHT_PL_D3D11_CHROMA '%s', using bilinear",
                requested.constData());

    *outName = "bilinear";
    return &pl_filter_bilinear;
}

bool PlD3D11Renderer::prepareDecoderContext(AVCodecContext* context, AVDictionary**)
{
    context->hw_device_ctx = av_buffer_ref(m_HwDeviceContext);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[pl-d3d11] Using libplacebo D3D11 renderer (scaler: %s)",
                m_ScalerName);

    return true;
}

bool PlD3D11Renderer::prepareDecoderContextInGetFormat(AVCodecContext* context, AVPixelFormat pixelFormat)
{
    av_buffer_unref(&context->hw_frames_ctx);
    int err = avcodec_get_hw_frames_parameters(context, m_HwDeviceContext, pixelFormat, &context->hw_frames_ctx);
    if (err < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] avcodec_get_hw_frames_parameters() failed: %d", err);
        return false;
    }

    auto framesContext = (AVHWFramesContext*)context->hw_frames_ctx->data;
    auto d3d11vaFramesContext = (AVD3D11VAFramesContext*)framesContext->hwctx;

    // We wrap the decoder textures as shader resource views, so the pool has to
    // be created with the SRV bind flag.
    d3d11vaFramesContext->BindFlags |= D3D11_BIND_SHADER_RESOURCE;

    // Mimic ff_decode_get_hw_frames_ctx() which adds a few extra frames
    if (framesContext->initial_pool_size) {
        framesContext->initial_pool_size += 3;
    }

    err = av_hwframe_ctx_init(context->hw_frames_ctx);
    if (err < 0) {
        av_buffer_unref(&context->hw_frames_ctx);
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] av_hwframe_ctx_init() failed: %d", err);
        return false;
    }

    if (!setupDecoderTextures(framesContext)) {
        av_buffer_unref(&context->hw_frames_ctx);
        return false;
    }

    return true;
}

bool PlD3D11Renderer::setupDecoderTextures(AVHWFramesContext* framesContext)
{
    releaseDecoderPlanes();
    m_DecoderTextureArray.Reset();

    auto d3d11vaFramesContext = (AVD3D11VAFramesContext*)framesContext->hwctx;

    ID3D11Texture2D* arrayTexture = d3d11vaFramesContext->texture;
    if (arrayTexture == nullptr && d3d11vaFramesContext->texture_infos != nullptr) {
        arrayTexture = d3d11vaFramesContext->texture_infos[0].texture;
    }
    if (arrayTexture == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] Decoder pool is not backed by a texture array");
        return false;
    }

    arrayTexture->AddRef();
    m_DecoderTextureArray.Attach(arrayTexture);

    D3D11_TEXTURE2D_DESC desc;
    m_DecoderTextureArray->GetDesc(&desc);

    // The allocation is CTB-aligned, so it can be taller than the visible frame.
    // These are the dimensions the GPU really samples from.
    m_TextureWidth = (int)desc.Width;
    m_TextureHeight = (int)desc.Height;

    // Size the plane cache by the real array size: FFmpeg hands us slice
    // indices from frame->data[1] and they must all be addressable.
    m_DecoderPlanes.resize(desc.ArraySize);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[pl-d3d11] Decoder pool: %u slices, %ux%u, format %u",
                (unsigned)desc.ArraySize, (unsigned)desc.Width, (unsigned)desc.Height,
                (unsigned)desc.Format);

    return true;
}

void PlD3D11Renderer::releaseDecoderPlanes()
{
    if (m_Gpu == nullptr) {
        m_DecoderPlanes.clear();
        return;
    }

    for (auto& entry : m_DecoderPlanes) {
        for (auto& plane : entry) {
            pl_tex_destroy(m_Gpu, &plane.tex);
            plane.w = 0;
            plane.h = 0;
        }
    }

    m_DecoderPlanes.clear();
}

pl_tex PlD3D11Renderer::getDecoderPlane(int arrayIndex, int plane, int w, int h, DXGI_FORMAT fmt)
{
    auto& cache = m_DecoderPlanes[arrayIndex][plane];
    if (cache.tex != nullptr && cache.w == w && cache.h == h) {
        return cache.tex;
    }

    pl_tex_destroy(m_Gpu, &cache.tex);

    struct pl_d3d11_wrap_params params = {};
    params.tex = m_DecoderTextureArray.Get();
    params.array_slice = arrayIndex;
    // For video resources the requested view format selects the plane:
    // R8_UNORM is luma, R8G8_UNORM is interleaved chroma.
    params.fmt = fmt;
    params.w = w;
    params.h = h;

    cache.tex = pl_d3d11_wrap(m_Gpu, &params);
    if (cache.tex == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "[pl-d3d11] pl_d3d11_wrap() failed for slice %d plane %d (%dx%d, fmt %u)",
                     arrayIndex, plane, w, h, (unsigned)fmt);
        cache.w = 0;
        cache.h = 0;
        return nullptr;
    }

    cache.w = w;
    cache.h = h;
    return cache.tex;
}

bool PlD3D11Renderer::fillImageFrame(const AVFrame* frame, pl_frame* image)
{
    if (frame->format != AV_PIX_FMT_D3D11 || m_DecoderTextureArray == nullptr) {
        return false;
    }

    const int arrayIndex = (int)(intptr_t)frame->data[1];
    if (arrayIndex < 0 || arrayIndex >= (int)m_DecoderPlanes.size()) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] Unexpected texture index %d", arrayIndex);
        return false;
    }

    // The hardware decoder allocates the pool CTB-aligned, so 1080 rows become
    // 1152 for HEVC, and D3D11 always samples the real allocation. Describing
    // the view with the visible frame size therefore makes libplacebo spread its
    // UVs over all 1152 rows: the picture is squeezed vertically and stops
    // lining up with the mouse. Describe the allocation here instead.
    //
    // The crop below is deliberately left untouched: it already says "1080 of
    // 1152" in whatever unit this renderer was initialised with, so this is the
    // only variable being changed.
    int texW = frame->width;
    int texH = frame->height;
    if (m_FixVerticalOffset && m_TextureHeight > frame->height) {
        texW = m_TextureWidth > 0 ? m_TextureWidth : frame->width;
        texH = m_TextureHeight;
    }

    pl_tex luma = getDecoderPlane(arrayIndex, 0,
                                  texW, texH,
                                  DXGI_FORMAT_R8_UNORM);
    pl_tex chroma = getDecoderPlane(arrayIndex, 1,
                                    (texW + 1) / 2, (texH + 1) / 2,
                                    DXGI_FORMAT_R8G8_UNORM);
    if (luma == nullptr || chroma == nullptr) {
        // Wrapping the padded allocation was refused. Retry with the visible
        // frame size: the picture is squeezed again, but a squeezed picture
        // still beats a black window.
        texW = frame->width;
        texH = frame->height;
        luma = getDecoderPlane(arrayIndex, 0, texW, texH, DXGI_FORMAT_R8_UNORM);
        chroma = getDecoderPlane(arrayIndex, 1, (texW + 1) / 2, (texH + 1) / 2,
                                 DXGI_FORMAT_R8G8_UNORM);
        if (luma == nullptr || chroma == nullptr) {
            return false;
        }
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] padded plane views rejected, fell back to %dx%d views",
                    texW, texH);
    }

    *image = {};

    image->num_planes = 2;

    image->planes[0].texture = luma;
    image->planes[0].components = 1;
    image->planes[0].component_mapping[0] = 0;   // Y

    image->planes[1].texture = chroma;
    image->planes[1].components = 2;
    image->planes[1].component_mapping[0] = 1;   // Cb
    image->planes[1].component_mapping[1] = 2;   // Cr

    image->repr.sys = mapColorSystem(frame->colorspace);
    switch (frame->color_range) {
    case AVCOL_RANGE_JPEG:
        image->repr.levels = PL_COLOR_LEVELS_FULL;
        break;
    case AVCOL_RANGE_MPEG:
        image->repr.levels = PL_COLOR_LEVELS_LIMITED;
        break;
    default:
        // Unspecified: we asked the host for full range output
        image->repr.levels = PL_COLOR_LEVELS_FULL;
        break;
    }

    image->color.primaries = mapPrimaries(frame->color_primaries);
    image->color.transfer = mapTransfer(frame->color_trc);

    image->crop.x0 = 0.0f;
    image->crop.y0 = 0.0f;
    image->crop.x1 = (float)frame->width;
    image->crop.y1 = (float)frame->height;

    if (!m_LoggedSourceInfo) {
        m_LoggedSourceInfo = true;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] source: frame %dx%d, view %dx%d, crop %.0f x %.0f",
                    frame->width, frame->height, texW, texH,
                    image->crop.x1, image->crop.y1);
    }

    // Fills in the per-plane chroma sample offsets from the plane sizes
    pl_frame_set_chroma_location(image, mapChromaLocation(frame->chroma_location));

    return true;
}

void PlD3D11Renderer::fillTargetFrame(pl_frame* target)
{
    *target = {};

    target->num_planes = 1;
    target->planes[0].texture = m_Backbuffer;
    target->planes[0].components = 4;
    for (int i = 0; i < 4; i++) {
        target->planes[0].component_mapping[i] = i;
    }

    // The swapchain holds plain UNORM data that Windows treats as sRGB
    target->repr.sys = PL_COLOR_SYSTEM_RGB;
    target->repr.levels = PL_COLOR_LEVELS_FULL;
    target->repr.alpha = PL_ALPHA_UNKNOWN;
    target->color.primaries = PL_COLOR_PRIM_BT_709;
    target->color.transfer = PL_COLOR_TRC_SRGB;

    SDL_Rect src = { 0, 0, m_DecoderParams.width, m_DecoderParams.height };
    SDL_Rect dst = { 0, 0, m_DisplayWidth, m_DisplayHeight };
    if (!m_DecoderParams.ignoreAspectRatio) {
        StreamUtils::scaleSourceToDestinationSurface(&src, &dst);
    }

    target->crop.x0 = (float)dst.x;
    target->crop.y0 = (float)dst.y;
    target->crop.x1 = (float)(dst.x + dst.w);
    target->crop.y1 = (float)(dst.y + dst.h);
}

void PlD3D11Renderer::createTimestampQueries()
{
    D3D11_QUERY_DESC desc = {};

    desc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    if (FAILED(m_Device->CreateQuery(&desc, &m_QueryDisjoint))) {
        m_QueryDisjoint.Reset();
        return;
    }

    desc.Query = D3D11_QUERY_TIMESTAMP;
    if (FAILED(m_Device->CreateQuery(&desc, &m_QueryStart)) ||
        FAILED(m_Device->CreateQuery(&desc, &m_QueryEnd))) {
        m_QueryDisjoint.Reset();
        m_QueryStart.Reset();
        m_QueryEnd.Reset();
    }
}

void PlD3D11Renderer::pollTimestampResults()
{
    if (!m_TimestampPending || !m_QueryDisjoint) {
        return;
    }

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    if (m_DeviceContext->GetData(m_QueryDisjoint.Get(), &disjoint, sizeof(disjoint), 0) != S_OK) {
        // Not ready yet, try again next frame
        return;
    }

    UINT64 start = 0;
    UINT64 end = 0;
    if (!disjoint.Disjoint && disjoint.Frequency != 0 &&
        m_DeviceContext->GetData(m_QueryStart.Get(), &start, sizeof(start), 0) == S_OK &&
        m_DeviceContext->GetData(m_QueryEnd.Get(), &end, sizeof(end), 0) == S_OK &&
        end > start) {
        m_StatGpuMs += (double)(end - start) * 1000.0 / (double)disjoint.Frequency;
        m_StatGpuSamples++;
    }

    m_TimestampPending = false;
}

void PlD3D11Renderer::updateRenderStats(double cpuMs, bool firstFrame)
{
    m_StatFrames++;
    m_StatCpuMs += cpuMs;

    if (firstFrame) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] First frame submitted in %.1f ms (includes shader compilation)",
                    cpuMs);
    }

    Uint32 now = SDL_GetTicks();
    if (m_StatFrames >= 300 || (now - m_LastStatsLogTime) >= 5000) {
        double frames = (double)m_StatFrames;
        double gpuMs = (m_StatGpuSamples > 0) ? (m_StatGpuMs / m_StatGpuSamples) : 0.0;

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] %d frames / %u ms | scaler=%s %dx%d -> %dx%d | "
                    "cpu %.2f ms/frame | gpu %.2f ms/frame (%d samples)",
                    m_StatFrames, now - m_StatStartTime, m_ScalerName,
                    m_DecoderParams.width, m_DecoderParams.height,
                    m_DisplayWidth, m_DisplayHeight,
                    m_StatCpuMs / frames,
                    gpuMs, m_StatGpuSamples);

        m_StatFrames = 0;
        m_StatCpuMs = 0.0;
        m_StatGpuMs = 0.0;
        m_StatGpuSamples = 0;
        m_StatStartTime = now;
        m_LastStatsLogTime = now;

        // Dump a fresh pass breakdown next to this stats line
        if (qgetenv("MOONLIGHT_PL_D3D11_PASSES") != "0") {
            m_PassLogBudget = 16;
        }
    }
}

void PlD3D11Renderer::renderInfoCallback(void* priv, const struct pl_render_info* info)
{
    auto me = static_cast<PlD3D11Renderer*>(priv);
    if (me->m_PassLogBudget <= 0) {
        return;
    }
    me->m_PassLogBudget--;

    const struct pl_dispatch_info* pass = info->pass;
    const char* desc = (pass != nullptr && pass->shader != nullptr && pass->shader->description != nullptr) ?
                       pass->shader->description : "(no description)";

    // Sample times are in nanoseconds; num_samples is 0 when the backend cannot
    // time individual passes.
    if (pass != nullptr && pass->num_samples > 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] pass #%d stage=%d | %s | gpu last %.2f / avg %.2f / peak %.2f ms (%d samples)",
                    info->index, (int)info->stage, desc,
                    pass->last / 1e6, pass->average / 1e6, pass->peak / 1e6,
                    pass->num_samples);
    }
    else {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[pl-d3d11] pass #%d stage=%d | %s | (no gpu samples)",
                    info->index, (int)info->stage, desc);
    }
}

void PlD3D11Renderer::renderFrame(AVFrame* frame)
{
    if (m_Gpu == nullptr || m_SwapChain == nullptr || m_Backbuffer == nullptr) {
        return;
    }

    if (pl_gpu_is_failed(m_Gpu)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] GPU is in failed state, resetting renderer");
        SDL_Event event = {};
        event.type = SDL_RENDER_DEVICE_RESET;
        SDL_PushEvent(&event);
        return;
    }

    // FFmpeg may be submitting decode work on this same context from the decode
    // thread, so serialize access exactly like D3D11VARenderer does.
    lockContext(this);

    pollTimestampResults();

    pl_frame image;
    if (!fillImageFrame(frame, &image)) {
        unlockContext(this);
        return;
    }

    pl_frame target;
    fillTargetFrame(&target);

    // Clear the letterbox bars. libplacebo only draws inside target.crop.
    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    m_DeviceContext->ClearRenderTargetView(m_RenderTargetView.Get(), black);

    if (m_QueryDisjoint) {
        m_DeviceContext->Begin(m_QueryDisjoint.Get());
        m_DeviceContext->End(m_QueryStart.Get());
    }

    // Start from libplacebo's recommended defaults (correct color management,
    // dithering to 8-bit) and only swap in the requested scalers.
    struct pl_render_params renderParams = pl_render_default_params;
    renderParams.upscaler = m_Scaler;
    renderParams.downscaler = m_Scaler;
    // Chroma upsampling does not need the multi-tap filter (see selectPlaneUpscaler)
    renderParams.plane_upscaler = m_PlaneUpscaler;
    renderParams.plane_downscaler = m_Scaler;

    // Diagnostic: each pass libplacebo runs for this frame gets logged with its
    // own GPU sample statistics (when the backend supports timing).
    renderParams.info_callback = renderInfoCallback;
    renderParams.info_priv = this;

    Uint64 startTicks = SDL_GetPerformanceCounter();
    bool rendered = pl_render_image(m_Renderer, &image, &target, &renderParams);
    Uint64 endTicks = SDL_GetPerformanceCounter();

    if (m_QueryDisjoint) {
        m_DeviceContext->End(m_QueryEnd.Get());
        // The disjoint query must be closed too, otherwise GetData() on it never
        // returns S_OK and every sample is silently discarded.
        m_DeviceContext->End(m_QueryDisjoint.Get());
        m_TimestampPending = true;
    }

    if (!rendered) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] pl_render_image() failed");
        // Fall through: the back buffer still needs to be presented so the
        // swapchain doesn't deadlock, and the frame is simply missing.
    }

    // Make sure everything libplacebo queued is actually submitted before the
    // implicit Present() ordering takes over.
    pl_gpu_flush(m_Gpu);

    HRESULT hr = m_SwapChain->Present(0, m_AllowTearing ? DXGI_PRESENT_ALLOW_TEARING : 0);

    unlockContext(this);

    if (FAILED(hr)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] IDXGISwapChain::Present() failed: %x", hr);
        SDL_Event event = {};
        event.type = SDL_RENDER_DEVICE_RESET;
        SDL_PushEvent(&event);
        return;
    }

    double cpuMs = (double)(endTicks - startTicks) * 1000.0 /
                   (double)SDL_GetPerformanceFrequency();
    updateRenderStats(cpuMs, !m_FirstFrameDone);
    m_FirstFrameDone = true;
}

bool PlD3D11Renderer::testRenderFrame(AVFrame*)
{
    // initialize() already validated the swapchain and the wrap target, and
    // fillImageFrame() covers the rest at runtime.
    return true;
}

void PlD3D11Renderer::cleanupRenderContext()
{
    // Nothing is left pending: every renderFrame() submits and presents
    // synchronously, so there is no swapchain frame to hand back.
}

bool PlD3D11Renderer::notifyWindowChanged(PWINDOW_STATE_CHANGE_INFO stateInfo)
{
    if (stateInfo->stateChangeFlags & WINDOW_STATE_CHANGE_DISPLAY) {
        int adapterIndex, outputIndex;
        if (!SDL_DXGIGetOutputInfo(stateInfo->displayIndex, &adapterIndex, &outputIndex)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] SDL_DXGIGetOutputInfo() failed: %s", SDL_GetError());
            return false;
        }

        // Moving to a different GPU invalidates our device
        if (adapterIndex != m_AdapterIndex) {
            return false;
        }

        if (!m_Factory->IsCurrent()) {
            return false;
        }

        m_OutputIndex = outputIndex;
        stateInfo->stateChangeFlags &= ~WINDOW_STATE_CHANGE_DISPLAY;
    }

    if (stateInfo->stateChangeFlags & WINDOW_STATE_CHANGE_SIZE) {
        if (stateInfo->width <= 0 || stateInfo->height <= 0) {
            stateInfo->stateChangeFlags &= ~WINDOW_STATE_CHANGE_SIZE;
        }
        else if (stateInfo->width != m_DisplayWidth || stateInfo->height != m_DisplayHeight) {
            lockContext(this);

            m_DisplayWidth = stateInfo->width;
            m_DisplayHeight = stateInfo->height;

            // Every reference to the back buffers must be gone before resize
            pl_tex_destroy(m_Gpu, &m_Backbuffer);
            m_RenderTargetView.Reset();
            m_DeviceContext->Flush();

            DXGI_SWAP_CHAIN_DESC1 swapchainDesc = {};
            m_SwapChain->GetDesc1(&swapchainDesc);

            HRESULT hr = m_SwapChain->ResizeBuffers(0, m_DisplayWidth, m_DisplayHeight,
                                                    DXGI_FORMAT_UNKNOWN, swapchainDesc.Flags);
            if (FAILED(hr)) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[pl-d3d11] ResizeBuffers() failed: %x", hr);
                unlockContext(this);
                return false;
            }

            bool ok = createSwapchainDependentResources();
            unlockContext(this);

            if (!ok) {
                return false;
            }

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "[pl-d3d11] Resized to %dx%d", m_DisplayWidth, m_DisplayHeight);
            stateInfo->stateChangeFlags &= ~WINDOW_STATE_CHANGE_SIZE;
        }
        else {
            stateInfo->stateChangeFlags &= ~WINDOW_STATE_CHANGE_SIZE;
        }
    }

    return stateInfo->stateChangeFlags == 0;
}

int PlD3D11Renderer::getRendererAttributes()
{
    int attributes = 0;

    // No HDR: this PoC only handles 8-bit SDR, so we must not advertise
    // RENDERER_ATTRIBUTE_HDR_SUPPORT or the host may start sending PQ/HLG.
    if (m_DecoderParams.window != nullptr &&
        (SDL_GetWindowFlags(m_DecoderParams.window) & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN) {
        attributes |= RENDERER_ATTRIBUTE_FORCE_PACING;
    }

    return attributes;
}

int PlD3D11Renderer::getDecoderColorspace()
{
    // libplacebo handles the YUV->RGB conversion, so we request the same
    // primaries as the sRGB output surface.
    return COLORSPACE_REC_709;
}

int PlD3D11Renderer::getDecoderColorRange()
{
    // Full range avoids the limited-range round trip and keeps blacks stable,
    // matching what the other libplacebo-based renderers request.
    return COLOR_RANGE_FULL;
}

int PlD3D11Renderer::getDecoderCapabilities()
{
    return CAPABILITY_REFERENCE_FRAME_INVALIDATION_HEVC |
           CAPABILITY_REFERENCE_FRAME_INVALIDATION_AV1;
}
