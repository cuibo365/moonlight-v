#pragma once

// Experimental libplacebo-on-D3D11 renderer (PoC).
//
// The stock Windows renderer (D3D11VARenderer) does its scaling with a single
// bilinear Sample() inside d3d11_yuv420_pixel.hlsl, i.e. the interpolation is
// delegated to the GPU's fixed-function texture units. This renderer keeps the
// exact same zero-copy decode path (D3D11VA -> NV12 texture array, no readback)
// but hands the frame to libplacebo's D3D11 backend, which generates a real
// multi-tap shader for scaling. That makes the scaling algorithm selectable.
//
// Scope of this PoC:
//   - SDR / 8-bit / 4:2:0 (NV12) only. 10-bit and 4:4:4 are rejected so the
//     decoder falls back to D3D11VARenderer on the next hwaccel pass.
//   - Selected by the streaming preference "videoScaler": the plain "bilinear"
//     entry means the native D3D11VARenderer, every other filter name lands
//     here. MOONLIGHT_PL_D3D11=1 still forces this renderer and =0 disables it,
//     which is what the A/B tests use.
//
// Environment variables:
//   MOONLIGHT_PL_D3D11=1          force this renderer regardless of preferences
//                                 0 disables it even if a filter is selected
//   MOONLIGHT_PL_D3D11_SCALE=...  overrides the preference-provided filter
//                                 (bilinear, bicubic, catmull_rom, mitchell,
//                                  gaussian, spline16, spline36, spline64,
//                                  lanczos, ewa_lanczos, ewa_lanczossharp)
//                                 read once at init, so changing it needs a restart
//   MOONLIGHT_PL_D3D11_CHROMA=... chroma upscaler, default "bilinear" (the
//                                 built-in texture-unit filter). "nearest" for
//                                 nearest, "same" for the same filter as
//                                 MOONLIGHT_PL_D3D11_SCALE (the old behaviour).
//                                 The chroma downscaler always follows
//                                 MOONLIGHT_PL_D3D11_SCALE.
//   MOONLIGHT_PL_D3D11_PASSES=0   stop dumping the per-pass GPU breakdown
//   MOONLIGHT_PL_D3D11_LOG=0..5   libplacebo log level (default: warning)
//   MOONLIGHT_PL_D3D11_FIXOFFSET=0  disable the vertical offset fix (see below)
//
// Vertical offset fix: hardware decoders align the picture height to the codec's
// coding tree block size (1080 -> 1152 rows for HEVC), and D3D11 samples the
// real allocation. Describing the plane view with the visible frame size makes
// libplacebo spread its UVs (0..1) over those extra padding rows, so the picture
// is squeezed vertically and no longer lines up with the mouse. The fix sizes
// the view to the real allocation and crops the padding away with the
// normalized pl_frame.crop.

#include "renderer.h"

#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <wrl/client.h>

extern "C" {
#include <libavutil/hwcontext_d3d11va.h>
}

#include <libplacebo/d3d11.h>
#include <libplacebo/filters.h>
#include <libplacebo/log.h>
#include <libplacebo/renderer.h>

#include <array>
#include <vector>

#include <QString>

class PlD3D11Renderer : public IFFmpegRenderer
{
public:
    // 'scaler' is the filter name chosen in the streaming preferences. It is
    // only a default: MOONLIGHT_PL_D3D11_SCALE still overrides it so A/B tests
    // keep working without touching the UI.
    explicit PlD3D11Renderer(const QString& scaler = QString());
    virtual ~PlD3D11Renderer() override;

    // Returns true if MOONLIGHT_PL_D3D11 was set to anything other than ""/"0"
    static bool isEnabled();

    virtual bool initialize(PDECODER_PARAMETERS params) override;
    virtual bool prepareDecoderContext(AVCodecContext* context, AVDictionary** options) override;
    virtual bool prepareDecoderContextInGetFormat(AVCodecContext* context, AVPixelFormat pixelFormat) override;
    virtual void renderFrame(AVFrame* frame) override;
    virtual bool testRenderFrame(AVFrame*) override;
    virtual void cleanupRenderContext() override;
    virtual bool notifyWindowChanged(PWINDOW_STATE_CHANGE_INFO stateInfo) override;
    virtual int getRendererAttributes() override;
    virtual int getDecoderColorspace() override;
    virtual int getDecoderColorRange() override;
    virtual int getDecoderCapabilities() override;

private:
    static void lockContext(void* lock_ctx);
    static void unlockContext(void* lock_ctx);

    bool createDevice();
    bool createHwDeviceContext();
    bool createPlaceboDevice();
    bool createSwapchain();
    bool createSwapchainDependentResources();
    bool wrapBackbuffer();
    bool setupDecoderTextures(AVHWFramesContext* framesContext);
    void releaseDecoderPlanes();
    pl_tex getDecoderPlane(int arrayIndex, int plane, int w, int h, DXGI_FORMAT fmt);
    bool fillImageFrame(const AVFrame* frame, pl_frame* image);
    void fillTargetFrame(pl_frame* target);
    const struct pl_filter_config* selectScaler(const char** outName) const;
    const struct pl_filter_config* selectPlaneUpscaler(const char** outName) const;
    void createTimestampQueries();
    void pollTimestampResults();
    void updateRenderStats(double cpuMs, bool firstFrame);
    static void renderInfoCallback(void* priv, const struct pl_render_info* info);

    struct PlaneCache {
        pl_tex tex = nullptr;
        int w = 0;
        int h = 0;
    };

    DECODER_PARAMETERS m_DecoderParams = {};
    int m_AdapterIndex;
    int m_OutputIndex;
    int m_DisplayWidth;
    int m_DisplayHeight;
    bool m_AllowTearing;

    Microsoft::WRL::ComPtr<IDXGIFactory5> m_Factory;
    Microsoft::WRL::ComPtr<ID3D11Device> m_Device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_DeviceContext;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> m_SwapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_RenderTargetView;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_DecoderTextureArray;

    SDL_mutex* m_ContextLock;
    AVBufferRef* m_HwDeviceContext;

    pl_log m_Log;
    pl_d3d11 m_D3D11;
    pl_gpu m_Gpu;
    pl_renderer m_Renderer;
    pl_tex m_Backbuffer;
    const struct pl_filter_config* m_Scaler;
    const char* m_ScalerName;
    // Filter name requested by the preferences, validated against k_Scalers
    // when it is resolved in selectScaler().
    QString m_RequestedScaler;

    // Chroma (plane) upscaler. NULL means "let the GPU's texture units do it",
    // which is all a 4:2:0 chroma plane needs and keeps the cost near zero.
    const struct pl_filter_config* m_PlaneUpscaler;
    const char* m_PlaneUpscalerName;

    // Decoder pool plane views, indexed by [array slice][plane]
    std::vector<std::array<PlaneCache, 2>> m_DecoderPlanes;

    // Real allocation size of the decoder pool (may be taller than the visible
    // frame because of CTB alignment), and whether the padding is cropped away.
    int m_TextureWidth;
    int m_TextureHeight;
    bool m_FixVerticalOffset;
    bool m_LoggedSourceInfo;

    // Pass log budget: how many libplacebo passes still to dump. Refilled
    // periodically so the 5s stats lines come with a fresh pass breakdown.
    int m_PassLogBudget;

    // GPU timing via D3D11 timestamp queries (results are polled one frame late)
    Microsoft::WRL::ComPtr<ID3D11Query> m_QueryDisjoint;
    Microsoft::WRL::ComPtr<ID3D11Query> m_QueryStart;
    Microsoft::WRL::ComPtr<ID3D11Query> m_QueryEnd;
    bool m_TimestampPending;

    // Render statistics
    bool m_FirstFrameDone;
    int m_StatFrames;
    double m_StatCpuMs;
    double m_StatGpuMs;
    int m_StatGpuSamples;
    Uint32 m_StatStartTime;
    Uint32 m_LastStatsLogTime;
};
