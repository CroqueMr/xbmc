/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <optional>
#include <vector>

#include "system_gl.h"

#include "FrameBufferObject.h"
#include "cores/VideoSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVMetadataBuffer.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "RenderInfo.h"
#include "BaseRenderer.h"
#ifdef HAVE_DVBRIDGE
#include "DVBridgeGLES.h"
#endif
#include "ColorManager.h"
#include "utils/Geometry.h"

extern "C" {
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
}

class CRenderSystemGL;

class CTexture;
namespace Shaders
{
namespace GL
{
class BaseYUV2RGBGLSLShader;
class BaseVideoFilterShader;
}
} // namespace Shaders

enum RenderMethod
{
  RENDER_GLSL=0x01,
  RENDER_CUSTOM=0x02
};

enum RenderQuality
{
  RQ_LOW=1,
  RQ_SINGLEPASS,
  RQ_MULTIPASS,
};

#define FIELD_FULL 0
#define FIELD_TOP 1
#define FIELD_BOT 2

class CLinuxRendererGL : public CBaseRenderer
{
public:
  CLinuxRendererGL();
  ~CLinuxRendererGL() override;

  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  // Player functions
  bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  void AddVideoPicture(const VideoPicture &picture, int index) override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  void SetBufferSize(int numBuffers) override { m_NumYUVBuffers = numBuffers; }
  void ReleaseBuffer(int idx) override;
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  bool HasRenderedFrame() const override { return m_frameRendered; }
  void Update() override;
  CRenderInfo GetRenderInfo() override;
  bool ConfigChanged(const VideoPicture &picture) override;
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

  bool IsGuiLayer() override;
#ifdef HAVE_DVBRIDGE
  void UpdateVideoRenderLayer() override;
  bool VideoRenderLayerPending() const override { return m_pendingHdrFbo.has_value(); }
#endif
  bool VideoBypassesFramebuffer() override { return false; }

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

  bool Render(unsigned int flags, int renderBuffer);
  void ClearBackBuffer();
  void ClearBackBufferQuad();
  void DrawBlackBars();

  bool ValidateRenderer();
  virtual bool ValidateRenderTarget();
  virtual void LoadShaders(int field=FIELD_FULL);
  void SetTextureFilter(GLenum method);
  ESCALINGMETHOD SelectScalingMethod() const;
  ESCALINGMETHOD ResolveScalingMethod(ESCALINGMETHOD method) const;
#ifdef HAVE_DVBRIDGE
  ESCALINGMETHOD AutoUpscalingOverride() const;
#endif
  void UpdateVideoFilter();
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

  bool UploadNV12Texture(int index);
  void DeleteNV12Texture(int index);
  bool CreateNV12Texture(int index);

  bool UploadPackedYUVTexture(int index);
  void DeletePackedYUVTexture(int index);
  bool CreatePackedYUVTexture(int index);

  void CalculateTextureSourceRects(int source, int num_planes);

  // renderers
  void RenderToFBO(int renderBuffer, int field, bool weave = false);
  void RenderFromFBO();
#ifdef HAVE_DVBRIDGE
  bool RunRCAS();
  CFrameBufferObject m_rcasInput;
  std::unique_ptr<Shaders::GL::BaseVideoFilterShader> m_rcasShader;
  int m_rcasWidth{}, m_rcasHeight{};
#endif
  void RenderSinglePass(int renderBuffer, int field); // single pass glsl renderer
  void RenderRGB(int renderBuffer, int field);      // render using vdpau/vaapi hardware
  void RenderProgressiveWeave(int renderBuffer, int field); // render using vdpau hardware

  struct CYuvPlane;
  struct CPictureBuffer;

  void SetBufferColorimetry(const CPictureBuffer& buf, bool toneMap);

  void BindPbo(CPictureBuffer& buff);
  void UnBindPbo(CPictureBuffer& buff);
  void LoadPlane(CYuvPlane& plane, int type,
                 unsigned width,  unsigned height,
                 int stride, int bpp, void* data);
  void GetPlaneTextureSize(CYuvPlane& plane);
  GLint GetInternalFormat(GLint format, int bpp);

  // hooks for HwDec Renderer
  virtual bool LoadShadersHook() { return false; }
  virtual bool RenderHook(int idx) { return false; }
#ifdef HAVE_DVBRIDGE
  // Failure is terminal for this frame: never silently use the ordinary shader.
  virtual bool RenderDVBridge(int idx);
  virtual bool BuildDVBridgeLayer(int idx, CDVBridgeGLES::Layer& layer);
  dvbridge_geometry DVBridgeGeometry();
  bool m_dvRequested{false};
  struct ShaderUpscaler;
  std::unique_ptr<ShaderUpscaler> m_shaderUpscaler;
  std::unique_ptr<ShaderUpscaler> m_ruleShaderUpscaler;
  bool RenderShaderUpscaler(int index, int preset, bool rule);
  virtual bool HasShaderUpscalerP010(int) const { return false; }

  int m_reportedUpscaler{-2};
  uint64_t m_reportedUpscalerGeneration{};
#endif
  virtual void AfterRenderHook(int idx) {}
  virtual bool CanSaveBuffers() { return true; }

  struct
  {
    CFrameBufferObject fbo;
    float width, height;
  } m_fbo;

  GLint m_intermediateFormat{GL_RGBA8};
  GLint m_intermediateType{GL_UNSIGNED_BYTE};
  bool m_intermediateGammaCorrection{false};

  int m_iYUVRenderBuffer = 0;
  int m_NumYUVBuffers = 0;

  bool m_bConfigured = false;
  bool m_bValidated = false;
  GLenum m_textureTarget = GL_TEXTURE_2D;
  int m_renderMethod = RENDER_GLSL;
  RenderQuality m_renderQuality = RQ_SINGLEPASS;
  CRenderSystemGL *m_renderSystem = nullptr;

  // Raw data used by renderer
  int m_currentField = FIELD_FULL;
  bool m_reloadShaders = false;

  struct CYuvPlane
  {
    GLuint id;
    GLuint pbo;
    CRect rect;
    float width;
    float height;
    unsigned texwidth;
    unsigned texheight;
    //pixels per texel
    unsigned pixpertex_x;
    unsigned pixpertex_y;
  };

  struct CPictureBuffer
  {
    CPictureBuffer();
    ~CPictureBuffer() = default;

    CYuvPlane fields[MAX_FIELDS][YuvImage::MAX_PLANES];
    YuvImage image;
    GLuint pbo[3]; // one pbo for 3 planes

    CVideoBuffer *videoBuffer;
    bool loaded;

    AVColorPrimaries m_srcPrimaries;
    AVColorSpace m_srcColSpace;
    AVColorTransferCharacteristic m_srcColTransfer;

    int m_srcBits = 8;
    int m_srcTextureBits = 8;
    bool m_srcFullRange;

    bool hasDisplayMetadata = false;
    AVMasteringDisplayMetadata displayMetadata;
    bool hasLightMetadata = false;
    AVContentLightMetadata lightMetadata;
    bool hasHDR10LightMetadata{false};
    StreamHdrType hdrType{StreamHdrType::HDR_TYPE_NONE};
    CDVMetadataBuffer doviMetadata;
#ifdef HAVE_DVBRIDGE
    std::shared_ptr<AVFrame> doviEnhancement;
    DVBRIDGE::SourceBinding doviEnhancementBinding{};
    std::shared_ptr<VideoPicture> doviSourcePicture;
    std::shared_ptr<VideoPicture> recycledSDRPicture;
    uint64_t informationGeneration{};
#endif
    double doviPts = DVD_NOPTS_VALUE;
  };

  // YUV decoder textures
  // field index 0 is full image, 1 is odd scanlines, 2 is even scanlines
  CPictureBuffer m_buffers[MAX_RENDER_BUFFERS];

  Shaders::GL::BaseYUV2RGBGLSLShader* m_pYUVShader = nullptr;
  Shaders::GL::BaseVideoFilterShader* m_pVideoFilterShader = nullptr;
  ESCALINGMETHOD m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  ESCALINGMETHOD m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  bool m_useDithering;
  unsigned int m_ditherDepth;
  bool m_fullRange;
  AVColorPrimaries m_srcPrimaries;
  bool m_toneMap = false;
  ETONEMAPMETHOD m_toneMapMethod = VS_TONEMAPMETHOD_OFF;
  bool m_passthroughHDR = false;
  bool m_hdrFboActive{false};
#ifdef HAVE_DVBRIDGE
  std::optional<bool> m_pendingHdrFbo;
#endif
  bool m_shaderSDRBT2020{false};
  bool m_pboSupported = true;
  bool m_pboUsed = false;
  bool m_nonLinStretch = false;
  bool m_nonLinStretchGui = false;
  float m_pixelRatio = 0.0f;
  CRect m_lastViewRect;
  CRect m_lastSourceRect;

  // color management
  std::unique_ptr<CColorManager> m_ColorManager;
  GLuint m_tCLUTTex;
  uint16_t *m_CLUT;
  int m_CLUTsize;
  int m_cmsToken;
  bool m_cmsOn;

  bool LoadCLUT();
  void DeleteCLUT();
};
