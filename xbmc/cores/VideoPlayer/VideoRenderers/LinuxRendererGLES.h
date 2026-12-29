/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>
#include <functional>
#include <vector>

#include "system_gl.h"

#include "BaseRenderer.h"
#ifdef HAVE_DVBRIDGE
#include "DVBridgeGLES.h"
#include "cores/VideoPlayer/CB1ToneCurveChoices.h"
namespace CB1::ToneCurves { class NativeDynamicPeak; class NativeDtmGpuTrace; }
namespace CB1::Processing
{
struct Config;
}
class NativeToneCurve;
#endif
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoSettings.h"
#include "FrameBufferObject.h"
#include "guilib/Shader.h"
#include "RenderFlags.h"
#include "RenderInfo.h"
#include "windowing/GraphicContext.h"

extern "C" {
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
}

class CRenderSystemGLES;

class CTexture;
namespace Shaders
{
namespace GLES
{
class BaseYUV2RGBGLSLShader;
class BaseVideoFilterShader;
}
} // namespace Shaders

enum RenderMethod
{
  RENDER_GLSL = 0x01,
  RENDER_CUSTOM = 0x02,
};

enum RenderQuality
{
  RQ_LOW = 1,
  RQ_SINGLEPASS,
  RQ_MULTIPASS,
  RQ_SOFTWARE
};

class CEvent;

class CLinuxRendererGLES : public CBaseRenderer
{
public:
  CLinuxRendererGLES();
  ~CLinuxRendererGLES() override;

  // Registration
  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  // Player functions
  bool SupportsContainerCrop() const override { return true; }
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  void SetBufferSize(int numBuffers) override { m_NumYUVBuffers = numBuffers; }
  bool IsGuiLayer() override;
#ifdef HAVE_DVBRIDGE
  void UpdateVideoRenderLayer() override;
  bool VideoRenderLayerPending() const override { return m_pendingHdrFbo.has_value(); }
#endif
  bool VideoBypassesFramebuffer() override { return false; }
  void ReleaseBuffer(int idx) override;
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
#ifdef HAVE_DVBRIDGE
  std::shared_ptr<const VideoPicture> ReferenceTestImage(int index) const
  { return m_renderOrientation == 0 && m_buffers[index].captureEligible ? m_buffers[index].doviSourcePicture : nullptr; }
#endif
  bool HasRenderedFrame() const override { return m_frameRendered; }
  void Update() override;
  CRenderInfo GetRenderInfo() override;
  bool ConfigChanged(const VideoPicture& picture) override;
#ifdef CB1_HAS_HDR10_AI
  void PreserveHDR10AIOutputOnReconfigure(const VideoPicture& picture) override;
  bool HDR10AIQueueEligible() const override { return m_softwareAIBuffers > NUM_BUFFERS; }
  bool HDR10AILookahead() const override { return HDR10AIQueueEligible() && m_aiLookahead; }
  bool HDR10AIFrameCommitted() const override;
  bool PrepareHDR10AIQueue(const std::deque<int>& queue, bool end, bool paused,
                          uint64_t presentationDeadline = 0) override;
  HDR10AIQueuePreparation CaptureHDR10AIQueue(const std::deque<int>& queue, bool end,
                                             bool paused, uint64_t presentationDeadline) override;
  bool HDR10AIFramePending() const override { return HDR10AILookahead() && !m_aiFrameRendered; }
#endif

  // Feature support
  bool SupportsMultiPassRendering() override;
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

protected:
  bool m_frameRendered{false};
  enum class RetainedOutput { None, NativeDV, HDR10 };
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation,
                 RetainedOutput retainedOutput);
  bool ConfigureVideoOutput(const VideoPicture& picture);
#ifdef CB1_HAS_HDR10_AI
  virtual bool HDR10AITextureReady(int index) const { return m_buffers[index].loaded; }
  unsigned m_softwareAIBuffers{NUM_BUFFERS};
  bool m_aiLookahead{};
  bool m_aiOutputPending{false};
  bool m_aiFrameRendered{true};
  bool m_preserveHLGOutput{false};
  bool m_planarRed8{false};
#endif
  // Returns 0 if scaling is below hqscalers threshold.
  // Otherwise returns the scale factor: < 1.0 = downscale, > 1.0 = upscale.
  float ScalingAboveThreshold() const;
  static const int FIELD_FULL{0};
  static const int FIELD_TOP{1};
  static const int FIELD_BOT{2};

  virtual bool Render(unsigned int flags, int index);
  virtual void RenderUpdateVideo(bool clear, unsigned int flags = 0, unsigned int alpha = 255);

  int NextYUVTexture();
  virtual bool ValidateRenderTarget();
  virtual void LoadShaders(int field=FIELD_FULL);
  virtual void ReleaseShaders();
  void SetTextureFilter(GLenum method);
  ESCALINGMETHOD SelectScalingMethod() const;
  ESCALINGMETHOD ResolveScalingMethod(ESCALINGMETHOD method) const;
#ifdef HAVE_DVBRIDGE
  ESCALINGMETHOD AutoUpscalingOverride() const;
#endif
  void UpdateVideoFilter();
  bool UsesSinglePassConvolution() const;
  void CheckVideoParameters(int index);
  void UpdateActiveArea(int index);
  AVColorPrimaries GetSrcPrimaries(AVColorPrimaries srcPrimaries, unsigned int width, unsigned int height);

  // textures
  virtual bool UploadTexture(int index);
  virtual void DeleteTexture(int index);
  virtual bool CreateTexture(int index);

  bool UploadPlanarYUVTexture(int index);
  void DeletePlanarYUVTexture(int index);
  bool CreatePlanarYUVTexture(int index);
  virtual bool SkipUploadYUV(int index) { return false; }

  bool UploadNV12Texture(int index);
  void DeleteNV12Texture(int index);
  bool CreateNV12Texture(int index);

  bool UploadPackedYUVTexture(int index);
  void DeletePackedYUVTexture(int index);
  bool CreatePackedYUVTexture(int index);

  void CalculateTextureSourceRects(int source, int num_planes);

  // renderers
  struct NativeCurveDraw;
  bool RenderToFBO(int index, int field, NativeCurveDraw* draw = nullptr);
  bool RenderFromFBO();
#ifdef HAVE_DVBRIDGE
  bool RunRCAS();
  CFrameBufferObject m_rcasInput;
  std::unique_ptr<Shaders::GLES::BaseVideoFilterShader> m_rcasShader;
  int m_rcasWidth{}, m_rcasHeight{};
#endif
  bool RenderSinglePass(int index, int field); // single pass glsl renderer

  // hooks for HwDec rendering
  virtual bool LoadShadersHook() { return false; }
  virtual bool RenderHook(int idx) { return false; }
#ifdef HAVE_DVBRIDGE
  // Failure is terminal for this frame: never silently use the ordinary shader.
  virtual bool RenderDVBridge(int idx);
  virtual bool BuildDVBridgeLayer(int idx, CDVBridgeGLES::Layer& layer);
  bool ConfigureP20Output(const VideoPicture& picture);
  bool RenderP20(int index);
  bool m_p20IPT{false};
  std::unique_ptr<class CP20GLESRenderer> m_p20Renderer;
  virtual bool SupportsNativePeakLookahead() const { return false; }
  virtual bool UploadNativePeakTexture(int index) { return false; }
  void ResetNativePeakLookahead();
  void SetNativePeakLookaheadSlot(int index) override { m_nativePeakLookaheadSlot = index; }
  int m_nativePeakLookaheadSlot{-1};
  dvbridge_geometry DVBridgeGeometry();
  bool m_dvRequested{false};
  struct ShaderUpscaler;
  std::array<std::unique_ptr<ShaderUpscaler>, 2> m_shaderUpscaler;
  std::array<std::unique_ptr<ShaderUpscaler>, 2> m_ruleShaderUpscaler;
  uint64_t m_shaderPicture{};
  bool RenderShaderUpscaler(int index, int preset, bool rule, bool& rejected);
  virtual bool HasShaderUpscalerP010(int) const { return false; }

  int m_reportedUpscaler{-2};
  uint64_t m_reportedUpscalerGeneration{};
#endif
  virtual void AfterRenderHook(int idx) {}

  struct
  {
    CFrameBufferObject fbo;
    float width{0.0};
    float height{0.0};
  } m_fbo;

  int m_iYUVRenderBuffer{0};
  int m_NumYUVBuffers{0};

  bool m_bConfigured{false};
  bool m_bValidated{false};
  GLenum m_textureTarget = GL_TEXTURE_2D;
  int m_renderMethod{RENDER_GLSL};
  RenderQuality m_renderQuality{RQ_SINGLEPASS};

  // Dithering
  bool m_useDithering{false};
  unsigned int m_ditherDepth{0};
  unsigned int m_srcColorBits{8};
  bool m_srcFullRange{false};
  GLuint m_ditherTex{0};

  // Raw data used by renderer
  int m_currentField{FIELD_FULL};
  bool m_reloadShaders{false};
  CRenderSystemGLES *m_renderSystem{nullptr};
  GLenum m_pixelStoreKey{0};

  struct CYuvPlane
  {
    GLuint id{0};
    CRect rect{0, 0, 0, 0};

    float width{0.0};
    float height{0.0};

    unsigned texwidth{0};
    unsigned texheight{0};

    //pixels per texel
    unsigned pixpertex_x{0};
    unsigned pixpertex_y{0};
  };

  struct CPictureBuffer
  {
    CYuvPlane fields[MAX_FIELDS][YuvImage::MAX_PLANES];
    YuvImage image;

    CVideoBuffer *videoBuffer{nullptr};
    bool loaded{false};

    AVColorPrimaries m_srcPrimaries;
    AVColorSpace m_srcColSpace;
    AVColorTransferCharacteristic m_srcColTransfer;

    int m_srcBits{8};
    bool cb1PlanarRed{false};
    int m_srcTextureBits{8};
    bool m_srcFullRange;

    bool hasDisplayMetadata{false};
    AVMasteringDisplayMetadata displayMetadata;
    bool hasLightMetadata{false};
    AVContentLightMetadata lightMetadata;
    bool hasHDR10LightMetadata{false};
    StreamHdrType hdrType{StreamHdrType::HDR_TYPE_NONE};
    CDVMetadataBuffer doviMetadata;
#ifdef HAVE_DVBRIDGE
    std::shared_ptr<AVFrame> doviEnhancement;
    DVBRIDGE::SourceBinding doviEnhancementBinding{};
    std::shared_ptr<VideoPicture> doviSourcePicture;
    std::shared_ptr<VideoPicture> recycledSDRPicture;
    bool captureEligible{};
    std::shared_ptr<const VideoSourceSideData> hdr10PlusCurveSource;
    double hdr10PlusCurvePts{DVD_NOPTS_VALUE};
    uint64_t shaderPicture{};
    uint64_t informationGeneration{}, sourceSerial{};
    StreamHdrType curveSource{StreamHdrType::HDR_TYPE_NONE};
    bool staticPQBase{};
#endif
    double doviPts = DVD_NOPTS_VALUE;
  };

#ifdef HAVE_DVBRIDGE
  struct NativeCurveDraw
  {
    CB1::ToneCurves::CurveCircuit circuit;
    uint64_t selectionRevision{}, curveId{}, profileRevision{}, configRevision{}, resourceRevision{};
    std::string name;
    bool pixelsChanged{}, rejected{}, available{}, dynamicSample{}, lookahead{};
    uint64_t redrawRevision{};
    float masteringNits{};
    NativeToneCurve* lut{};
    std::array<float, 3> dynamicPeak{};
  };
  std::optional<NativeCurveDraw> PrepareNativeCurve(const CPictureBuffer& buffer, int field,
                                                   CB1::Processing::Config* scaledProfile = nullptr,
                                                   bool multipass = false);
  void RefuseNativeCurve(NativeCurveDraw& draw, const CPictureBuffer& buffer, uint64_t requested, bool canPresentNone = true);
  std::optional<NativeCurveDraw> PrepareUnsupportedNativeCurve(const CPictureBuffer& buffer);
  void StageNativeCurve(const NativeCurveDraw& draw, const CPictureBuffer& buffer, bool sample = true);
  bool NativeStudioPeakRequested() const;
  void SampleNativeStudioPeak(const NativeCurveDraw& draw, const CPictureBuffer& buffer,
                              const std::function<bool(const float*)>& replay = {},
                              bool studio = true, bool analyzer = false);
  void AbandonNativeCurveFrame();
  bool EnsureNativeCurveShader(int domain);
  bool SelectNativeCurveShader(NativeCurveDraw& draw, const CPictureBuffer& buffer,
                               Shaders::GLES::BaseYUV2RGBGLSLShader*& shader, float alpha);
  void SampleNativeYuvPeak(const NativeCurveDraw& draw, const CPictureBuffer& buffer);
  void ReplayNativeYuvPeak(const NativeCurveDraw& draw, const CPictureBuffer& buffer, bool studio);
  std::unique_ptr<NativeToneCurve> m_nativeToneCurve, m_acceptedNativeToneCurve;
  std::unique_ptr<CB1::ToneCurves::NativeDynamicPeak> m_nativeDynamicPeak;
  std::unique_ptr<CB1::ToneCurves::NativeDtmGpuTrace> m_nativeDtmGpuTrace;
  std::unique_ptr<Shaders::GLES::BaseYUV2RGBGLSLShader> m_nativeCurveShader;
  int m_nativeCurveDomain{}, m_nativeCurveCompiledDomain{};
  ESCALINGMETHOD m_nativeCurveCompiledFilter{VS_SCALINGMETHOD_MAX};
  using NativeCurveKey = std::tuple<CB1::ToneCurves::CurveCircuit,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t>;
  NativeCurveKey m_nativeCurveKey{}, m_acceptedNativeCurveKey{};
  using NativeShaderKey = std::tuple<CB1::ToneCurves::CurveCircuit, uint64_t, uint64_t, uint64_t, uint64_t>;
  NativeShaderKey m_linkedNativeCurveKey{};
  NativeCurveKey m_scaledCurveKey{};
  uint64_t m_scaledCurveRevision{}, m_scaledRedrawRevision{};
  unsigned m_nativeCurveProgram{};
  int m_nativeCurveLimitedBits{};
  float m_nativeCurveAlpha{1.0f};
  std::tuple<uint64_t,uint64_t,uint64_t> m_nativeCurveRefusal{};
#endif
  // YUV decoder textures
  // field index 0 is full image, 1 is odd scanlines, 2 is even scanlines
  CPictureBuffer m_buffers[MAX_RENDER_BUFFERS];

  void LoadPlane(CYuvPlane& plane, int type,
                 unsigned width,  unsigned height,
                 int stride, int bpp, void* data);

  Shaders::GLES::BaseYUV2RGBGLSLShader* m_pYUVProgShader{nullptr};
  Shaders::GLES::BaseYUV2RGBGLSLShader* m_pYUVBobShader{nullptr};
  Shaders::GLES::BaseVideoFilterShader* m_pVideoFilterShader{nullptr};
  ESCALINGMETHOD m_scalingMethod{VS_SCALINGMETHOD_LINEAR};
  ESCALINGMETHOD m_scalingMethodGui{VS_SCALINGMETHOD_MAX};
  ESCALINGMETHOD m_warnedScalingMethod{VS_SCALINGMETHOD_MAX};
  bool m_fullRange;
  AVColorPrimaries m_srcPrimaries;
  bool m_toneMap = false;
  ETONEMAPMETHOD m_toneMapMethod = VS_TONEMAPMETHOD_OFF;
  bool m_passthroughHDR = false;
  GLint m_intermediateFormat{GL_RGBA};
  GLint m_intermediateType{GL_UNSIGNED_BYTE};
  // TODO: GL has m_intermediateGammaCorrection -- add when ported to GLES
  unsigned char* m_planeBuffer = nullptr;
  size_t m_planeBufferSize = 0;

  CRect m_lastViewRect;
  CRect m_lastSourceRect;

  // HDR FBO compositing: when active, IsGuiLayer() returns false so
  // video renders separately from GUI via RenderUpdateVideo()
  bool m_hdrFboActive{false};
#ifdef HAVE_DVBRIDGE
  std::optional<bool> m_pendingHdrFbo;
#endif
  bool m_shaderSDRBT2020{false};

private:
  void ClearBackBuffer();
  void ClearBackBufferQuad();
  void DrawBlackBars();
};
