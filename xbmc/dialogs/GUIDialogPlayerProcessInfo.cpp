/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogPlayerProcessInfo.h"

#include "CB1TabFont.h"

#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#ifdef HAVE_DVBRIDGE
#include "DVPlaybackModes.h"
#include "GUIDialogSelect.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUICoverage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/TextureManager.h"
#include "guilib/WindowIDs.h"
#include "VideoAnalyzerPanel.h"
#include "OmniphonyScope.h"
#include "LangInfo.h"
#include "ServiceBroker.h"
#include "DVPixelFormat.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerSettings.h"
#include "cores/VideoSourceSideData.h"
#include "guilib/guiinfo/VideoProcessingInfoGUI.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/CPUInfo.h"
#include "utils/DVBridgeOverlayTrace.h"
#include "utils/MemUtils.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "rendering/RenderSystem.h"
#include "guilib/GUIMessage.h"
#include "filesystem/File.h"
#include "guilib/GUIControlGroupList.h"
#include "guilib/GUIFont.h"
#include "guilib/GUITextLayout.h"
#include "guilib/GUIFontManager.h"
#include "utils/TimeUtils.h"
#include "windowing/WinSystem.h"
#include "windowing/GraphicContext.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <vector>
#ifdef HAVE_GBM
#include "jobs/JobManager.h"
#include "utils/DVNvidiaRenderUsage.h"
#include "windowing/gbm/OutputSignal.h"
#include "windowing/gbm/WinSystemGbm.h"
#endif
#endif

#if defined(HAVE_DVBRIDGE) && defined(HAVE_GBM)
namespace
{
std::string NvidiaRenderPci()
{
  using namespace KODI::WINDOWING::GBM;
  auto* window = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  const auto drm = window ? window->GetDrm() : nullptr;
  if (!drm)
    return {};

  const int renderFd = drm->GetRenderNodeFileDescriptor();
  drmDevicePtr device = nullptr;
  if (drmGetDevice2(renderFd >= 0 ? renderFd : drm->GetFileDescriptor(), 0, &device) != 0)
    return {};
  std::string pci;
  if (device->bustype == DRM_BUS_PCI && device->deviceinfo.pci && device->businfo.pci &&
      device->deviceinfo.pci->vendor_id == 0x10de)
  {
    const auto& bus = *device->businfo.pci;
    pci = StringUtils::Format("{:08x}:{:02x}:{:02x}.{:x}", bus.domain, bus.bus, bus.dev, bus.func);
  }
  drmFreeDevice(&device);
  return pci;
}
} // namespace

std::optional<double> CGUIDialogPlayerProcessInfo::SampleNvidiaRenderUsage()
{
  using Clock = std::chrono::steady_clock;
  const auto now = Clock::now();
  if (m_nvidiaRenderJob.valid() &&
      m_nvidiaRenderJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
  {
    try
    {
      m_nvidiaRenderUsage = m_nvidiaRenderJob.get();
    }
    catch (const std::future_error&)
    {
      m_nvidiaRenderUsage.reset();
    }
    m_nvidiaRenderReadAt = m_nvidiaRenderNext - std::chrono::seconds(1);
  }
  if (!m_nvidiaRenderJob.valid() && now >= m_nvidiaRenderNext)
  {
    const auto jobs = CServiceBroker::GetJobManager();
    if (!jobs)
      return {};
    m_nvidiaRenderNext = now + std::chrono::seconds(1);
    auto task = std::make_shared<std::packaged_task<std::optional<double>()>>(
        [pci = m_nvidiaRenderPci] {
          static const DVBRIDGE::NvidiaRenderUsage nvml;
          return nvml.Read(pci);
        });
    m_nvidiaRenderJob = task->get_future();
    jobs->Submit([task] { (*task)(); });
  }
  return now - m_nvidiaRenderReadAt <= std::chrono::seconds(3) ?
             m_nvidiaRenderUsage : std::nullopt;
}
#endif

CGUIDialogPlayerProcessInfo::CGUIDialogPlayerProcessInfo(void)
    : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "DialogPlayerProcessInfo.xml")
{
#ifdef HAVE_DVBRIDGE
  // Parsing the CB1 layout on the first O press can cost a video frame.
  m_loadType = DVBRIDGE::EnhancedInfoEnabled() ? LOAD_ON_GUI_INIT : KEEP_IN_MEMORY;
#else
  m_loadType = KEEP_IN_MEMORY;
#endif
}

CGUIDialogPlayerProcessInfo::~CGUIDialogPlayerProcessInfo(void) = default;

#ifdef HAVE_DVBRIDGE
void CGUIDialogPlayerProcessInfo::AllocResources(bool forceLoad)
{
  const bool enhanced = DVBRIDGE::EnhancedInfoEnabled();
  const std::string file = enhanced ?
      "special://xbmc/media/cb1/DialogPlayerProcessInfo.xml" :
      "DialogPlayerProcessInfo.xml";
  if (GetProperty("xmlfile").asString() != file)
  {
    FreeResources(true);
    SetProperty("xmlfile", file);
  }
  if (enhanced)
  {
    const RESOLUTION_INFO resolution(1920, 1080);
    SetCoordsRes(resolution);
    // Noto Sans ships with Estuary, which every Kodi installs; DejaVu Sans is the fallback.
    const std::string noto = "special://xbmc/addons/skin.estuary/fonts/NotoSans-Regular.ttf";
    const auto lang = g_langInfo.GetLocale().GetLanguageCode();
    const bool broadFont = lang == "zh" || lang == "ja" || lang == "ko" || lang == "ar" ||
        lang == "fa" || lang == "he" || lang == "hy" || lang == "hi" || lang == "th" ||
        lang == "ta" || lang == "te" || lang == "ml" || lang == "si" || lang == "my";
    const std::string face = !broadFont && XFILE::CFile::Exists(noto) ? noto : "special://xbmc/media/Fonts/arial.ttf";
    g_fontManager.LoadTTF("CB1.InfoCaption", face, 0xfff4f6f6, 0, 16,
                          FONT_STYLE_BOLD | FONT_STYLE_UPPERCASE, false, 1.0f, 1.0f, &resolution);
    g_fontManager.LoadTTF("CB1.InfoBody", face, 0xfff4f6f6, 0, 20, FONT_STYLE_NORMAL, false,
                          1.0f, 1.0f, &resolution);
    g_fontManager.LoadTTF("CB1.InfoLead", face, 0xfff4f6f6, 0, 22, FONT_STYLE_NORMAL, false,
                          1.0f, 1.0f, &resolution);
    CB1::LoadTabFont("CB1.AnalyzerTab", 21, face, resolution);
    g_fontManager.LoadTTF("CB1.AnalyzerTitle", face, 0xfff4f6f6, 0, 24, FONT_STYLE_BOLD, false,
                          1.0f, 1.0f, &resolution);
#ifdef CB1_HAS_OMNIPHONY
    g_fontManager.LoadTTF("CB1.ObjectCount", face, 0xfff4f6f6, 0, 44, FONT_STYLE_BOLD, false,
                          1.0f, 1.0f, &resolution);
#endif
    g_fontManager.LoadTTF("CB1.InfoMetric", face, 0xfff4f6f6, 0, 26, FONT_STYLE_BOLD, false,
                          1.0f, 1.0f, &resolution);
    g_fontManager.LoadTTF("CB1.InfoHero", face, 0xfff4f6f6, 0, 32, FONT_STYLE_BOLD, false,
                          1.0f, 1.0f, &resolution);
    g_fontManager.LoadTTF("CB1.InfoBodyCompact", face, 0xfff4f6f6, 0, 16, FONT_STYLE_NORMAL, false,
                          1.0f, 1.0f, &resolution);
    g_fontManager.LoadTTF("CB1.InfoLeadCompact", face, 0xfff4f6f6, 0, 18, FONT_STYLE_NORMAL, false,
                          1.0f, 1.0f, &resolution);
    g_fontManager.LoadTTF("CB1.InfoCaptionCompact", face, 0xfff4f6f6, 0, 13,
                          FONT_STYLE_BOLD | FONT_STYLE_UPPERCASE, false, 1.0f, 1.0f, &resolution);
  }
  CGUIDialog::AllocResources(forceLoad);
  // The dynamic palette path otherwise defers PNG decoding until the first video frame with OSD.
  if (enhanced && m_windowLoaded && m_panelTexture.empty())
  {
    auto* gui = CServiceBroker::GetGUI();
    const auto& palette = gui->GetColorManager().GetCB1Palette();
    const std::string path = "special://xbmc/media/cb1/" + palette + "/cb1-switch-panel.png";
    if (gui->GetTextureManager().Load(path).size() > 0)
      m_panelTexture = path;
  }
  // Resolve the initial skin conditions during preload. OnInitWindow refreshes
  // them with the current picture's properties each time the dialog opens.
  if (enhanced && !m_active && m_windowLoaded)
    SetInitialVisibility();
}

void CGUIDialogPlayerProcessInfo::OnWindowUnload()
{
  if (!m_panelTexture.empty())
  {
    CServiceBroker::GetGUI()->GetTextureManager().ReleaseTexture(m_panelTexture);
    m_panelTexture.clear();
  }
  CGUIDialog::OnWindowUnload();
}
#endif

bool CGUIDialogPlayerProcessInfo::OnMessage(CGUIMessage& message)
{
#ifdef HAVE_DVBRIDGE
  if (message.GetMessage() == GUI_MSG_WINDOW_INIT && message.GetStringParam() == "omniphony")
  {
    const bool initialized = CGUIDialog::OnMessage(message);
    if (initialized)
      ShowScope(true, true, true);
    return initialized;
  }
  if (message.GetMessage() == GUI_MSG_WINDOW_INIT && DVBRIDGE::OverlayDebugEnabled())
  {
    const auto begin = DVBRIDGE::OverlayClock::now();
    DVBRIDGE::overlayTrace.Observe(DVBRIDGE::EnhancedInfoEnabled() ? DVBRIDGE::PLAYER_INFO_CB1
                                                                 : DVBRIDGE::PLAYER_INFO_KODI);
    const bool initialized = CGUIDialog::OnMessage(message);
    CLog::Log(LOGDEBUG, "CB1 Player Info open: kind={} opened_ms={} init_total_us={}",
              DVBRIDGE::overlayTrace.kind, DVBRIDGE::overlayTrace.openedMs,
              DVBRIDGE::OverlayElapsedUs(begin));
    return initialized;
  }
#endif
  return CGUIDialog::OnMessage(message);
}

void CGUIDialogPlayerProcessInfo::OnInitWindow()
{
#ifdef HAVE_DVBRIDGE
  const bool enhanced = DVBRIDGE::EnhancedInfoEnabled();
  SetProperty("DV.Enhanced", enhanced);
  SetProperty("DV.Analyzer", false);
  SetProperty("CB1.ExpandedAudio", false);
  if (auto* panel = GetControl(9602))
  {
    panel->SetPosition(32, 780);
    panel->SetHeight(276);
  }
  m_nextRefresh = 0;
  m_renderUsage.Reset();
#ifdef HAVE_GBM
  m_nvidiaRenderPci = enhanced ? NvidiaRenderPci() : std::string{};
  m_nvidiaRenderJob = {};
  m_nvidiaRenderUsage.reset();
  m_nvidiaRenderNext = {};
  m_nvidiaRenderReadAt = {};
#endif
  SetProperty("DV.GPUAvailable", false);
  SetProperty("DV.GPURender", "N/A");
  if (enhanced)
  {
    const auto* renderSystem = CServiceBroker::GetRenderSystem();
    SetProperty("DV.RenderBackend",
                renderSystem ? renderSystem->GetRenderRenderer() : std::string{});
    RefreshInfo();
    m_nextRefresh = CTimeUtils::GetFrameTime() + (m_renderUsage.Available() ? 200 : 500);
  }
#endif
  CGUIDialog::OnInitWindow();
#ifdef HAVE_DVBRIDGE
  if (enhanced)
    UpdatePanelHeight();
  m_motion.OnOpen(*this);
#endif
}

void CGUIDialogPlayerProcessInfo::OnDeinitWindow(int nextWindowID)
{
#ifdef HAVE_DVBRIDGE
  if (DVBRIDGE::IsPlayerInfoTrace() && DVBRIDGE::OverlayDebugEnabled())
    CLog::Log(LOGDEBUG, "CB1 Player Info close: kind={} opened_ms={} now_ms={}",
              DVBRIDGE::overlayTrace.kind, DVBRIDGE::overlayTrace.openedMs, DVBRIDGE::DiagnosticNowMs());
  m_motion.Reset();
  m_analyzer.reset();
  m_renderUsage.Reset();
#endif
  CGUIDialog::OnDeinitWindow(nextWindowID);
}

#ifdef HAVE_DVBRIDGE
namespace
{
const std::string& Text(unsigned id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

struct OutputReport
{
  std::string connection;
  std::string display;
  std::string requested;
  std::string active;
  std::string colour;
  std::string container;
  unsigned usefulBits{};
  bool minimum{};
};

#ifdef HAVE_GBM
using namespace KODI::WINDOWING::GBM;

std::string SignalFormat(unsigned format, unsigned bits, bool fallback = false)
{
  std::string value = format ? OutputFormatName(format) : Text(40984);
  if (bits)
  {
    auto depth = StringUtils::Format("{}-bit", bits);
    if (fallback)
      depth = "[COLOR FFF2C46D]" + depth + " " + Text(41637) + "[/COLOR]";
    value += " · " + depth;
  }
  return value;
}

OutputReport ReadOutputReport(const VideoProcessingInfo& data)
{
  OutputReport report;
  auto* window = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (!window)
    return report;
  const auto sample = window->ReadOutputSample(data);
  if (sample.connection.empty())
    return report;

  if (sample.refresh > 0)
    report.display = StringUtils::Format("{}x{}{} / {:.3f} Hz", sample.width, sample.height,
                                        sample.interlaced ? "i" : "p", sample.refresh);

  const auto& output = data.output;
  const auto& request = sample.request;
  const auto& link = sample.link;
  report.minimum = sample.minimum && !request.format;
  const bool playerLed = output.flags && output.lldv.has_value();
  if (sample.ShowRequest(playerLed))
    report.requested = request.preferred && !request.format
                           ? Text(41760)
                           : SignalFormat(request.format, request.bits);
  report.connection = sample.connection;
  if (!link.format)
  {
    if (output.flags && output.format)
      report.container = CDVPlaybackInfo::Transport(output.format);
    return report;
  }

  report.usefulBits = sample.UsefulBits(playerLed);
  report.active = SignalFormat(link.format, link.bits, sample.Fallback());
  report.colour = sample.ColourSpace();
  const auto append = [&](const std::string& value) {
    if (!report.colour.empty())
      report.colour += " · ";
    report.colour += value;
  };
  if (link.eotf == 2 || link.eotf == 3)
    append(link.eotf == 2 ? "PQ" : "HLG");
  if (link.range)
    append(Text(link.range == 1 ? 41755 : 41754));

  if (link.packed)
    report.container = SignalFormat(OUTPUT_RGB, 8);
  else if (output.flags && output.format)
  {
    const auto plane = CDVPlaybackInfo::Transport(output.format);
    if (plane != StringUtils::Format("RGB 4:4:4 / {}-bit", link.bits) || link.format != OUTPUT_RGB)
      report.container = plane;
  }
  return report;
}
#endif

// RPU primaries indexes of L9 and L10, as dovi_tool and MediaInfo decode them.
std::string RPUPrimaries(unsigned index)
{
  static constexpr const char* names[] = {"P3-D65", "BT.709", "BT.2020", "BT.601 NTSC",
      "BT.601 PAL", "DCI-P3", "ACES", "S-Gamut", "S-Gamut3.Cine"};
  return index < std::size(names) ? names[index] : Text(41037);
}

// Preset target displays named by L8 trims, the table CB1 resolves (cm4_preset).
long PresetTargetNits(unsigned index)
{
  switch (index)
  {
    case 1: return 100;
    case 16: case 18: case 21: return 48;
    case 27: case 28: return 600;
    case 37: case 38: return 2000;
    case 42: return 108;
    case 48: case 49: return 1000;
    default: return 0;
  }
}

std::string DVContentType(unsigned type)
{
  static constexpr unsigned names[] = {41628, 41614, 41643, 41713, 41721};
  return type < std::size(names) ? Text(names[type]) : StringUtils::Format(Text(41718), type);
}

// Use the real panel font and its original 284-pixel value column, not a byte limit.
bool InfoValueFits(const std::string& text)
{
  auto* font = g_fontManager.GetFont("CB1.InfoBody", false);
  if (!font)
    return text.size() <= 28;
  CGUITextLayout label(font, false);
  label.Update(text);
  return label.GetTextWidth() <= 284.0f;
}

std::string LldvTrimText(unsigned levels, unsigned groups)
{
  using Trims = VideoProcessingInfo::PlayerLed;
  if (!groups)
    return {};
  const std::string family = levels & (1u << 8) ? "L8" : "L2";
  std::string text = family;
  if (groups & Trims::SOP) text += " · SOP";
  if (groups & Trims::Colour) text += " · " + Text(41617);
  if (groups & Trims::Mid) text += " · " + Text(41682);
  if (groups & Trims::Clip) text += " · " + Text(41615);
  if (groups & Trims::Detail)
  {
    text += " · Tone Detail";
    if (!InfoValueFits(text))
      return family + " · Tone Detail +" + std::to_string(std::popcount(groups & ~Trims::Detail));
  }
  return text;
}



std::string TargetList(std::vector<long> nits, const std::vector<unsigned>& unknown)
{
  std::sort(nits.begin(), nits.end());
  nits.erase(std::unique(nits.begin(), nits.end()), nits.end());
  std::string text;
  for (const long value : nits)
    text += (text.empty() ? "" : " · ") + std::to_string(value);
  if (!text.empty())
    text += " nits";
  for (const unsigned index : unknown)
    text += (text.empty() ? "#" : " · #") + std::to_string(index);
  if (text.empty() || InfoValueFits(text))
    return text;
  // State a count with the bounds; this does not invent intermediate authored targets.
  if (nits.empty())
    return StringUtils::Format(Text(41729), unknown.size(),
        *std::min_element(unknown.begin(), unknown.end()), *std::max_element(unknown.begin(), unknown.end()));
  text = nits.size() == 1 ? StringUtils::Format(Text(41600), nits.front()) :
      StringUtils::Format(Text(41731), nits.size(), nits.front(), nits.back());
  if (!unknown.empty())
    text = nits.size() == 1 ? StringUtils::Format(Text(41601), nits.front(), unknown.size()) :
        StringUtils::Format(Text(41733), nits.size(), nits.front(), nits.back(), unknown.size());
  return text;
}

double PQNits(unsigned pq)
{
  const double p = std::pow(pq / 4095.0, 32.0 / 2523.0);
  return 10000.0 * std::pow(std::max(p - 3424.0 / 4096.0, 0.0) /
      (2413.0 / 128.0 - 2392.0 / 128.0 * p), 16384.0 / 2610.0);
}

// A 12-bit PQ code is about 0.23 % of its luminance wide, so an authored target comes back
// slightly off (1000 nits is code 3079, 1000.6 nits); three significant digits name it.
long TargetNits(unsigned pq)
{
  const double nits = PQNits(pq);
  if (nits < 100)
    return std::lround(nits);
  const double step = std::pow(10.0, std::floor(std::log10(nits)) - 2);
  return std::lround(std::round(nits / step) * step);
}

std::string L2Targets(const VideoDVLevels& levels)
{
  std::vector<long> nits;
  for (unsigned i = 0; i < levels.l2Count; ++i)
    nits.push_back(TargetNits(levels.l2[i]));
  return TargetList(nits, {});
}

// As CB1 resolves an L8 target: a preset first, else the L10 block of that index.
std::string L8Targets(const VideoDVLevels& levels)
{
  std::vector<long> nits;
  std::vector<unsigned> unknown;
  for (unsigned i = 0; i < levels.l8Count; ++i)
  {
    long target = PresetTargetNits(levels.l8[i]);
    for (unsigned j = 0; !target && j < levels.l10Count; ++j)
      if (levels.l10[j].index == levels.l8[i])
        target = TargetNits(levels.l10[j].maxPQ);
    if (target)
      nits.push_back(target);
    else
      unknown.push_back(levels.l8[i]);
  }
  return TargetList(nits, unknown);
}

std::string L10Displays(const VideoDVLevels& levels)
{
  std::string text;
  long minimum = 0, maximum = 0;
  bool mixed = false;
  for (unsigned i = 0; i < levels.l10Count; ++i)
  {
    const long target = TargetNits(levels.l10[i].maxPQ);
    minimum = i ? std::min(minimum, target) : target;
    maximum = i ? std::max(maximum, target) : target;
    mixed = mixed || levels.l10[i].primaries != levels.l10[0].primaries;
    text += StringUtils::Format("{}{} nits {}", text.empty() ? "" : " · ",
        target, RPUPrimaries(levels.l10[i].primaries));
  }
  if (text.empty() || InfoValueFits(text))
    return text;
  return StringUtils::Format(Text(41730), levels.l10Count, minimum, maximum,
      mixed ? std::string(Text(41726)) : RPUPrimaries(levels.l10[0].primaries));
}

// White points step by 375 K from D65; index 8 is D93.
std::string L11Content(const VideoDVLevels& levels)
{
  const unsigned white = levels.whitepoint;
  return StringUtils::Format("{} · {}{}", DVContentType(levels.contentType),
      white == 0 ? std::string("D65") : white == 8 ? std::string("D93") :
          StringUtils::Format("{} K", 6504 + 375 * white),
      levels.referenceMode ? " · " + Text(41727) : "");
}

} // namespace

void CGUIDialogPlayerProcessInfo::RefreshInfo()
{
    const DVBRIDGE::OverlayTimer timing(DVBRIDGE::OverlayStage::Refresh);
#ifdef CB1_HAS_OMNIPHONY
    const auto audio = KODI::AUDIO::OMNIPHONY::Read();
    const bool module = KODI::AUDIO::OMNIPHONY::Library().Compatible();
    SetProperty("CB1.AnalyzerName", Text(module ? 44823 : 41770));
    SetProperty("CB1.AudioMode", module && audio.serial ? Text(KODI::AUDIO::OMNIPHONY::ModeLabel(audio.active)) : "");
    const auto layout = audio.active == KODI::AUDIO::OMNIPHONY::BINAURAL ? Text(44827) :
        audio.channels == 8 ? std::string{"7.1"} : audio.channels == 6 ? std::string{"5.1"} : "";
    SetProperty("CB1.AudioDetail", !audio.reason.empty() ? Text(44833) : audio.referenceMix ? Text(44862) : layout);
#endif
#ifdef HAVE_GBM
    const auto render = m_nvidiaRenderPci.empty() ? m_renderUsage.Sample() : SampleNvidiaRenderUsage();
#else
    const auto render = m_renderUsage.Sample();
#endif
    const bool gpuAvailable = render.has_value() || m_renderUsage.Available();
    SetProperty("DV.GPUAvailable", gpuAvailable);
    SetProperty("DV.GPURender", render ? StringUtils::Format("{:.0f} %", *render) :
        gpuAvailable ? "--" : "N/A");
    SetProperty("DV.GPURenderPercent", render ? StringUtils::Format("{:.1f}", *render) : "0");
    for (const int gauge : {9400, 9401})
    {
      CGUIMessage usage(GUI_MSG_ITEM_SELECT, GetID(), gauge, render ? std::lround(*render) : 0);
      OnMessage(usage);
    }
    const auto data = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    SetProperty("DV.SourcePixelFormat", DVBRIDGE::SourcePixelFormat(static_cast<AVPixelFormat>(data.sourceFormat), Text(41756)));
    SetProperty("DV.SourceBits", data.sourceBits ? StringUtils::Format("{}-bit", data.sourceBits) : "N/A");
    SetProperty("DV.DecodedHLG", !data.profile && data.tags.transfer == AVCOL_TRC_ARIB_STD_B67);
    // Profiles 5 and 10.0 carry IPT-PQc2, which their colour tags leave unspecified and Kodi
    // would otherwise present as an assumed BT.709.
    SetProperty("DV.SourceColour", data.profile == 5 ||
        ((data.profile == 10 || data.profile == 20) && !data.compatibility) ?
        std::string("IPT-PQc2") : DVBRIDGE::SourceColour(data.tags.primaries, data.tags.transfer,
        data.tags.primariesGuessed, data.tags.fullRange, Text(41753), Text(41754), Text(41755)));
    const auto active = data.output.flags;
    const bool hdr10 = active & CDVPlaybackInfo::HDR10;
    const bool lldv = active && data.output.lldv.has_value();
    const bool metadata = active && data.metadata;
    const auto yesno = [](bool value) { return value ? "Yes" : "No"; };
    const auto resolution = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
    SetProperty("DV.Display", StringUtils::Format("{}x{} / {:.3f} Hz",
        resolution.iScreenWidth, resolution.iScreenHeight, resolution.fRefreshRate));
    if (active && data.output.width && data.output.height && data.output.refresh>0)
      SetProperty("DV.Display", StringUtils::Format("{}x{} / {:.3f} Hz",
          data.output.width,data.output.height,data.output.refresh));
#ifdef HAVE_GBM
    const auto report = ReadOutputReport(data);
#else
    const OutputReport report;
#endif
    if (!report.display.empty())
      SetProperty("DV.Display", report.display);
    SetProperty("DV.LinkType", report.connection);
    SetProperty("DV.LinkRequest", report.requested);
    SetProperty("DV.LinkMinimum", report.minimum);
    SetProperty("DV.LinkFormat", report.active.empty() ? Text(40851) : report.active);
    SetProperty("DV.UsefulBits", report.usefulBits ? StringUtils::Format("{}-bit", report.usefulBits) : "");
    SetProperty("DV.LinkColour", report.colour.empty() ? Text(40851) : report.colour);
    SetProperty("DV.LinkScanout", report.container);
    SetProperty("DV.Tunnel", (active & CDVPlaybackInfo::HDMI) && !lldv);
    const auto cpu = CServiceBroker::GetCPUInfo();
    SetProperty("DV.CPU", cpu ? StringUtils::Format("{} %", cpu->GetUsedPercentage()) : "N/A");
    // Sampled here: System.Memory parses /proc/meminfo on every frame it is displayed.
    KODI::MEMORY::MemoryStatus memory{};
    KODI::MEMORY::GetMemoryStatus(&memory);
    const int memoryUsed = memory.totalPhys ? static_cast<int>(
        100.0 * (memory.totalPhys - memory.availPhys) / memory.totalPhys + 0.5) : 0;
    SetProperty("DV.Memory", memory.totalPhys ? StringUtils::Format("{} %", memoryUsed) : "N/A");
    for (const int bar : {9402, 9403})
    {
      CGUIMessage usage(GUI_MSG_ITEM_SELECT, GetID(), bar, memoryUsed);
      OnMessage(usage);
    }
    SetProperty("DV.DroppedSkipped", data.counters ?
        StringUtils::Format("{} / {}", data.dropped, data.skipped) : "N/A");
    SetProperty("DV.SourceMastering", data.sourceMastering ?
        StringUtils::Format("{:.0f} / {:.4f} nits", data.sourceMax, data.sourceMin) : "N/A");
    SetProperty("DV.SourceLight", data.sourceLight ?
        StringUtils::Format("{} / {} nits", data.sourceCLL, data.sourceFALL) : "N/A");
    SetProperty("DV.Profile", data.profile ? StringUtils::Format("{}", data.profile) : "N/A");
    // Profile 8 is named with its base-layer compatibility: 8.1 HDR10, 8.2 SDR, 8.4 HLG.
    SetProperty("DV.ProfileDetail", data.profile ? data.DolbyProfile() : "N/A");
    // Kodi's decoder tells FEL from MEL by the RPU's NLQ parameters (strDVELType).
    const std::string base = data.compatibility == 1 || data.compatibility == 6 ? "HDR10 BL" :
        data.compatibility == 2 ? "SDR BL" : data.compatibility == 4 ? "HLG BL" : "BL";
    SetProperty("DV.Layers", data.profile == 20 && data.bl && !data.rpu ? base :
        data.profile && data.bl && data.rpu ? base + (data.el ? " + " +
        (data.tags.enhancement.empty() ? std::string("EL") : data.tags.enhancement) : std::string()) +
        " + RPU" : "");
    SetProperty("DV.ViewCodec", data.profile == 20 ? (data.multiview ? "MV-HEVC" : "HEVC") : "");
    SetProperty("DV.View", data.profile != 20 ? "" : !data.multiview ? "2D" :
        data.packedViews ? "3D" : "3D → 2D · " + Text(data.rightEye ? 41763 : 41762));
    SetProperty("DV.Level", data.profile ? StringUtils::Format("{}", data.level) : "N/A");
    SetProperty("DV.Version", data.profile ? StringUtils::Format("{}.{}", data.major, data.minor) : "N/A");
    SetProperty("DV.CM", metadata ? VideoProcessingInfoGUI::CMVersion(data) : "");
    const auto applied=data.AppliedBlocks();
    SetProperty("DV.ParsedBlocks", metadata ? CDVPlaybackInfo::Blocks(data.blocks) : "");
    SetProperty("DV.AppliedBlocks", metadata ? CDVPlaybackInfo::Blocks(applied | (active & CDVPlaybackInfo::HDR10PLUS ? data.blocks & std::bitset<256>(data.output.creativeEdited) : std::bitset<256>{})) : "");
    SetProperty("DV.TransmittedBlocks",
                active & CDVPlaybackInfo::HDMI ? CDVPlaybackInfo::Blocks(data.TransmittedBlocks()) : "");
    SetProperty("DV.UnappliedBlocks", metadata ? CDVPlaybackInfo::Blocks(data.blocks & ~(applied | data.TransmittedBlocks())) : "");
    SetProperty("DV.RPU", data.profile ? yesno(data.rpu) : "N/A");
    SetProperty("DV.BL", data.profile ? yesno(data.bl) : "N/A");
    SetProperty("DV.EL", data.profile ? yesno(data.el) : "N/A");
    SetProperty("DV.FEL", active ? (active & CDVPlaybackInfo::FEL ? Text(41642) : Text(41688)) : "");
    SetProperty("DV.FELUpscaling", active & CDVPlaybackInfo::FEL ?
        (data.output.felUpscaling == 2 ? Text(41700) : data.output.felUpscaling == 0 ? "VAAPI" : data.output.felUpscaling == 1 ? Text(41610) : "") : "");
    const auto actualMode = VideoProcessingInfoGUI::LocalizeMode(VideoProcessingInfoGUI::Mode(data,
        CServiceBroker::GetDataCacheCore().HasVideoHDR10PlusSource()));
    SetProperty("DV.Mode", data.output.renderingCircuit ? Text(data.output.renderingCircuit) :
        actualMode.empty() ? Text(40866) : actualMode);
    m_processingProfileName = data.output.toneCurve;
    SetProperty("DV.ToneCurve", m_processingProfileName);
    const int upscaler = CServiceBroker::GetDataCacheCore().GetVideoUpscaler();
    SetProperty("DV.VideoUpscaler", upscaler < 0 ? "" : KODI::VIDEO::UPSCALER::Name(upscaler));
    SetProperty("DV.Engine", data.output.engine);
    SetProperty("DV.Circuit", data.output.circuit);
    SetProperty("DV.Reconstruction", "");
    SetProperty("DV.AIModel", "");
    SetProperty("DV.BeforeAI", "");
    SetProperty("DV.AIL1", "");
    SetProperty("DV.AIL3", "");
    // The encoder can use the legacy wire format even for newly generated L1.
    // Only the committed TV-led payload describes the levels sent to the display.
    const bool showL1 = (active & CDVPlaybackInfo::HDMI) && !data.output.lldv &&
                        data.output.emittedL1Known;
    const auto& l1 = data.output.emittedL1;
    SetProperty("DV.OutputL1",
                showL1 ? StringUtils::Format("{} | {} | {}", l1[0], l1[1], l1[2]) : "");
    SetProperty("DV.OutputL1Nits",
                showL1 ? StringUtils::Format("{:.1f} | {:.1f} | {:.1f}", PQNits(l1[0]),
                                             PQNits(l1[1]), PQNits(l1[2]))
                       : "");
    if (data.output.authoredLegacy && data.output.toneCurveRevision)
      SetProperty("DV.Reconstruction", Text(data.output.ignoreL5 ? 44841 : 44842));
    SetProperty("DV.PartialBlocks", hdr10 && data.output.effective==3 && metadata ?
        std::string(data.blocks[1] ? "L1 max/avg" : "")+
        (data.blocks[3] ? (data.blocks[1] ? "; L3 max/avg" : "L3 max/avg") : "") : "");
    SetProperty("DV.ActivePolicy", actualMode.empty() ? Text(40866) : actualMode);
    if (active && data.output.sdrExpanded && (data.output.flags & CDVPlaybackInfo::HDMI))
    {
      SetProperty("DV.Reconstruction", Text(41679));
      const auto& raw=data.output.aiL1L3;
      SetProperty("DV.AIL1", StringUtils::Format("{} | {} | {}",raw[0],raw[1],raw[2]));
      SetProperty("DV.AIL3", StringUtils::Format("{} | {} | {}",raw[3],raw[4],raw[5]));
    }
    if (active && data.output.hdr10AI)
    {
      const auto& localizer=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      const int label=data.output.hdr10PlusDV ? 40970 : data.output.effective==1 ? 40867 : 42868;
      SetProperty("DV.Mode", localizer.Get(label));
      SetProperty("DV.ActivePolicy", localizer.Get(label));
      const bool ai=!data.output.aiModel.empty();
      SetProperty("DV.Reconstruction", Text(41603));
      if (ai)
      {
        SetProperty("DV.AIModel", data.output.aiModel);
        const auto& base=data.output.aiBaseline;
        SetProperty("DV.BeforeAI", StringUtils::Format("{} | {} | {}",base[0],base[1],base[2]));
      }
      if (data.output.hdr10PlusDV)
        SetProperty("DV.Reconstruction", std::string(data.output.guidedSourceFields & 4u ?
            Text(41649) : data.output.guidedSourceFields & 2u ?
            (ai ? Text(41647) : Text(41648)) :
            (ai ? Text(41683) : Text(41684))));
      SetProperty("DV.Profile", "");
      SetProperty("DV.ProfileDetail", "");
      SetProperty("DV.Layers", "");
      SetProperty("DV.Level", "");
      SetProperty("DV.Version", "");
      const auto& raw=data.output.aiL1L3;
      SetProperty("DV.AIL1", StringUtils::Format("{} | {} | {}",raw[0],raw[1],raw[2]));
      SetProperty("DV.AIL3", StringUtils::Format("{} | {} | {}",raw[3],raw[4],raw[5]));
    }
    const auto& localizer=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    const auto reasonText=[&](VideoProcessingReason reason) {
      const int id=CDVPlaybackInfo::ReasonLabel(static_cast<DVBRIDGE::OutputReason>(reason));
      return id ? localizer.Get(id) : std::string{};
    };
    SetProperty("DV.Fallback", active && data.output.fallback ? reasonText(data.output.reason) :
        data.p20FallbackLabel ? localizer.Get(data.p20FallbackLabel) :
        data.nativeHDR10PlusFallbackLabel ? localizer.Get(data.nativeHDR10PlusFallbackLabel) : "");
    const auto minimumBits = active && data.output.minimumLinkBits ? data.output.minimumLinkBits :
                             report.minimum ? 10 : 0;
    SetProperty("DV.MinimumLinkBits", minimumBits ? StringUtils::Format("{}-bit", minimumBits) : "");
    SetProperty("DV.Transport", active ? CDVPlaybackInfo::Transport(data.output.format) : "");
    using LldvEncoding = VideoProcessingInfo::PlayerLed::Encoding;
    SetProperty("DV.HdmiFormat", lldv && !report.requested.empty() ?
        (data.output.lldv->encoding == LldvEncoding::RGB ? "RGB" :
         data.output.lldv->encoding == LldvEncoding::YCbCr444 ? "YCbCr 4:4:4" :
         data.output.lldv->forcedTransport ? localizer.Get(41339) : "YCbCr 4:2:2") : "");
    SetProperty("DV.SignalIntent", lldv ? "LLDV" : active & CDVPlaybackInfo::HDMI ?
        (data.output.iptTransport ? "TV-Led / IPT-PQc2 tunnel" : "TV-Led / YCbCr tunnel") :
        active & CDVPlaybackInfo::HDR10PLUS ? "PQ / BT.2020 / HDR10+" :
        hdr10 ? "PQ / BT.2020" : "");
    SetProperty("DV.SignalDisplay", active & CDVPlaybackInfo::HDMI && !lldv ?
        Text(data.output.iptTransport ? 41751 : 41752) :
        GetProperty("DV.SignalIntent").asString());
    const char* sdrGamut = "";
    if (data.outputType == VideoOutputType::SDR)
    {
      if (data.output.gamut == DVBRIDGE_GAMUT_BT709)
        sdrGamut = "BT.709";
      else if (data.output.gamut == DVBRIDGE_GAMUT_BT2020)
        sdrGamut = "BT.2020";
    }
    SetProperty("DV.SDROutputGamut", sdrGamut);
    // Next-picture preparation is not an output-mode transition.
    const bool transaction=data.transaction.identity.Valid() &&
        std::string_view(data.transaction.stage)!="Committed" &&
        (data.transaction.atomicError ||
         data.transaction.reason==VideoProcessingReason::ActivationFailed ||
         data.transaction.reason==VideoProcessingReason::RestoreFailed ||
         std::string_view(data.transaction.stage)=="Failed commit" ||
         (active ? (
          data.transaction.identity.stream!=data.output.stream ||
          data.transaction.requested!=data.output.requested ||
          data.transaction.effective!=data.output.effective ||
          data.transaction.reason!=data.output.reason) :
          (data.transaction.requested || data.transaction.reason!=VideoProcessingReason::None)));
    SetProperty("DV.ProcessingVisible", bool(active) || transaction || data.p20FallbackLabel || data.nativeHDR10PlusFallbackLabel);
    SetProperty("DV.RequestedPolicy", transaction ? VideoProcessingInfoGUI::LocalizeMode(CDVPlaybackInfo::RequestedPolicy(data.transaction.requested,
        data.transaction.hdr10AI || data.transaction.sdrExpanded)) :
        active ? VideoProcessingInfoGUI::LocalizeMode(data.output.sdrExpanded ? CDVPlaybackInfo::Policy(data.output) :
            CDVPlaybackInfo::RequestedPolicy(data.output.requested,data.output.hdr10AI)) : "");
    SetProperty("DV.AdmissionReason", transaction ? reasonText(data.transaction.reason) : "");
    SetProperty("DV.AtomicResult", transaction && data.transaction.atomicError ?
        StringUtils::Format("{} / {} / {}",data.transaction.atomicError,
            data.transaction.retryCount,Text(data.transaction.restored ? 41724 : 41687)) : "");
    SetProperty("DV.OutputStage", transaction ?
        std::string(data.transaction.stage) : "");
    SetProperty("DV.ReferenceWarning", data.referenceWarning ? Text(41619) : "");
    SetProperty("DV.TVProfile", lldv ?
        (data.output.lldv->manualTarget ? StringUtils::Format("{} / {:.0f} nits", Text(43877), data.output.target) :
         StringUtils::Format("EDID v{} / {:.0f} nits", data.output.lldv->edidVersion, data.output.target)) :
        active && data.output.effective==8 ?
        StringUtils::Format("{} / {:g} nits / {:g}",
            data.output.gamut == 3 ? "BT.2020" : "BT.709", data.output.target, data.output.sdrGamma) :
        active && (data.output.effective==3 || data.output.effective==4 || data.output.effective==6) ?
        StringUtils::Format("{}{} / {:g} nits",
            data.output.panel==1 || data.output.panel==2 ? localizer.Get(40833+data.output.panel)+" · " : "",
            data.output.gamut==1 ? "BT.709" : data.output.gamut==2 ? "P3-D65" : "BT.2020",
            data.output.effective==3 ? static_cast<double>(data.output.target) : data.output.manualPeak) : "");
    SetProperty("DV.DisplayBlack", (active && (data.output.lldv || (hdr10 && data.output.effective==3) ||
        data.output.effective==8)) ?
        StringUtils::Format("{:g} nits", data.output.displayBlack) : "");
    for (unsigned i = 0; i < 3; ++i)
    {
      constexpr const char* keys[] = {"DV.LldvRed", "DV.LldvGreen", "DV.LldvBlue"};
      std::string value;
      if (lldv)
      {
        const auto& display = *data.output.lldv;
        const auto j = i * 2;
        value = StringUtils::Format("{:.4f}, {:.4f}", display.primaries[j], display.primaries[j + 1]);
      }
      SetProperty(keys[i], value);
    }
    SetProperty("DV.HDR10Policy", hdr10 ? VideoProcessingInfoGUI::LocalizeMode(CDVPlaybackInfo::Policy(data.output)) : "");
    SetProperty("DV.HDR10Target", hdr10 && data.output.effective!=3 ? StringUtils::Format("{:g} nits", data.output.target) : "");
    SetProperty("DV.HDR10TargetLabel", hdr10 && data.output.effective!=3 ? (data.output.sdrExpanded ? Text(41635) : data.output.effective==2 ? Text(41712) :
        data.output.effective==7 ? Text(41621) : Text(41675)) : "");
    // Basic takes its reference from L6 max_luminance, else the RPU's source_max_pq (dvbridge_hdr10_target).
    SetProperty("DV.HDR10TargetOrigin", hdr10 && data.output.effective==2 && !data.output.sdrExpanded ?
        (data.output.level6 ? Text(41668) : Text(41749)) : "");
    SetProperty("DV.CreativeTrims", active && data.output.effective != 8 ? (data.output.creativeKnown ?
        (data.output.creativeStatus==static_cast<int>(VideoCreativeStatus::Invalid) ||
         data.output.creativeStatus==static_cast<int>(VideoCreativeStatus::Unsupported) ?
            Text(41734) :
         data.output.creativeStatus==static_cast<int>(VideoCreativeStatus::Neutral) ?
            Text(41735) :
         hdr10 ? (data.output.creativeApplied & ((1u<<2)|(1u<<8)) ?
            Text(41736) : data.output.creativeL2BypassedByProfile ? Text(43849) : Text(41737)) :
          data.output.creativeApplied ? Text(41738) :
          data.output.creativeEdited ? Text(41739) : Text(41740)) :
        data.output.authoredLegacy || hdr10 ? Text(41741) : Text(41742)) : "");
    if (active && data.output.effective==7)
      SetProperty("DV.CreativeTrims", !(active & CDVPlaybackInfo::HDR10PLUS) ? Text(41743) :
          data.output.creativeEdited & (1u<<8) ? Text(41744) :
          data.output.creativeEdited & (1u<<2) ? Text(41745) :
          data.output.creativeEdited & (1u<<1) ? Text(41746) : Text(41747));
    if (lldv)
      SetProperty("DV.CreativeTrims", LldvTrimText(data.output.creativeApplied, data.output.lldv->trimGroups));
    SetProperty("DV.LocalCM4", lldv && data.output.lldv->cm4Appended ? Text(41748) : "");
    SetProperty("DV.Precision", active ? StringUtils::Format("{}-bit", data.output.bits) : "N/A");
    SetProperty("DV.L1PQ", metadata && data.l1 ? StringUtils::Format("{} | {} | {}", data.pq[0], data.pq[1], data.pq[2]) : "N/A");
    SetProperty("DV.L1Nits", metadata && data.l1 ? StringUtils::Format("{:.1f} | {:.1f} | {:.1f} nits",
        PQNits(data.pq[0]), PQNits(data.pq[1]), PQNits(data.pq[2])) : "N/A");
    // Use the accepted route's partial components, without changing the original source values.
    const bool partialL1 = metadata && data.l1 && applied[1] &&
        (data.output.lldv || data.output.effective == 8 ||
         (hdr10 && (data.output.effective == 2 || data.output.effective == 3)));
    const auto [sceneMax, sceneAvg] = data.AppliedScenePQ();
    SetProperty("DV.UsedL1PQ", partialL1 ? StringUtils::Format("{} | {}", sceneMax, sceneAvg) : "");
    std::string usedL1Nits = metadata && data.l1 && applied[1] ?
        (partialL1 ? StringUtils::Format("{:.1f} | {:.1f} nits", PQNits(sceneMax), PQNits(sceneAvg)) :
            StringUtils::Format("{:.1f} | {:.1f} | {:.1f} nits",
                PQNits(data.pq[0]), PQNits(data.pq[1]), PQNits(data.pq[2]))) : "";
    if (!InfoValueFits(usedL1Nits) && usedL1Nits.ends_with(" nits"))
      usedL1Nits.resize(usedL1Nits.size() - 5); // The row caption already states nits.
    SetProperty("DV.UsedL1Nits", usedL1Nits);
    SetProperty("DV.L5", metadata && data.l5 && data.output.ignoreL5 ? Text(13106) :
        metadata && data.l5 ? StringUtils::Format("{} | {} | {} | {}",
        data.area[0], data.area[1], data.area[2], data.area[3]) : "N/A");
    SetProperty("DV.Mastering", metadata && data.l6 ? StringUtils::Format("{} | {:.4f} nits",
        data.maxMaster, data.minMaster / 10000.0) : "N/A");
    SetProperty("DV.UsedL6Max", metadata && hdr10 && applied[6] &&
        (data.output.effective == 2 || data.output.effective == 3) ?
        StringUtils::Format("{} nits", data.maxMaster) : "");
    SetProperty("DV.CLL", metadata && data.l6 ? StringUtils::Format("{} | {} nits", data.maxCLL, data.maxFALL) : "N/A");
    // The other levels' values; the parsed chips say which levels the file carries.
    const auto& levels = data.levels;
    const auto carried = [&](unsigned level) { return metadata && data.blocks[level]; };
    SetProperty("DV.L2Targets", carried(2) ? L2Targets(levels) : "");
    // L2/L8 are forwarded unchanged when present in the accepted transmitted mask.
    // Synthesized/legacy output masks exclude these authored trims.
    const auto forwarded = data.TransmittedBlocks();
    SetProperty("DV.OutputL2Targets", active && forwarded[2] ? L2Targets(levels) : "");
    SetProperty("DV.OutputL8Targets", active && forwarded[8] ? L8Targets(levels) : "");
    SetProperty("DV.L3", carried(3) ? StringUtils::Format("{} | {} | {}",
        levels.l3[0], levels.l3[1], levels.l3[2]) : "");
    SetProperty("DV.UsedL3", carried(3) && applied[3] &&
        (data.output.lldv || (hdr10 && data.output.effective == 3)) ?
        StringUtils::Format("{} | {}", levels.l3[1], levels.l3[2]) : "");
    SetProperty("DV.L4", carried(4) ? StringUtils::Format("{} | {}", levels.l4[0], levels.l4[1]) : "");
    SetProperty("DV.L8Targets", carried(8) ? L8Targets(levels) : "");
    SetProperty("DV.L9", carried(9) ? RPUPrimaries(levels.l9) : "");
    SetProperty("DV.L10", carried(10) ? L10Displays(levels) : "");
    SetProperty("DV.L11", carried(11) ? L11Content(levels) : "");
    SetProperty("DV.L254", carried(254) ? StringUtils::Format("{} / {}", levels.dmMode, levels.dmVersion) : "");
    SetProperty("DV.L255", carried(255) ? StringUtils::Format("{} / {}", levels.runMode, levels.runVersion) : "");
    // Input always describes the original accepted picture, including unused HDR10+.
    const auto side = CServiceBroker::GetDataCacheCore().GetVideoSourceSideDataSnapshot();
    const AVDynamicHDRPlus* plus = side ? side->HDR10Plus() : nullptr;
    const auto scaled = [](AVRational value) { return 10000.0 * av_q2d(value); };
    const bool plainHDRSDR = active && data.output.effective == 8 && !data.profile;
    // These bits and values belong to the accepted import; pointer presence is not proof of use.
    const unsigned imported = plainHDRSDR ? data.output.sdrHDRInputUsed : 0u;
    const unsigned plusUsed = plainHDRSDR ? ((imported & 8u ? 2u : 0u) | (imported & 16u ? 4u : 0u)) :
        active && data.output.hdr10PlusDV ? data.output.guidedSourceFields : 0u;
    SetProperty("DV.UsedHDRStatic", bool(imported & 7u));
    SetProperty("DV.UsedHDRMin", imported & 1u ? StringUtils::Format("{:.4f} nits", data.sourceMin) : "");
    SetProperty("DV.UsedHDRMax", imported & 2u ? StringUtils::Format("{:.0f} nits", data.sourceMax) : "");
    SetProperty("DV.UsedHDRCLL", imported & 4u ? StringUtils::Format("{} nits", data.sourceCLL) : "");
    SetProperty("DV.UsedHDR10PlusMax", bool(plusUsed & 2u));
    SetProperty("DV.UsedHDR10PlusAvg", bool(plusUsed & 4u));
    const auto& importedValues = data.output.sdrHDRInputValues;
    SetProperty("DV.UsedHDR10PlusMaxRGB", imported & 8u ? StringUtils::Format("{:.0f} | {:.0f} | {:.0f} nits",
        importedValues[0], importedValues[1], importedValues[2]) : "");
    SetProperty("DV.UsedHDR10PlusAverage", imported & 16u ? StringUtils::Format("{:.1f} nits", importedValues[3]) : "");
    const double display = plus ? av_q2d(plus->targeted_system_display_maximum_luminance) : 0.0;
    SetProperty("DV.HDR10PlusCarried", plus ? StringUtils::Format(Text(41651),
        plus->application_version, plus->num_windows) :
        side && (side->RejectedSections() & 4u) ? std::string(Text(41652)) : "");
    SetProperty("DV.HDR10PlusSection", plus ? (plus->num_windows > 1 ?
        StringUtils::Format(Text(41653), plus->num_windows) : std::string(Text(41650))) : "");
    SetProperty("DV.HDR10PlusTarget", plus ? StringUtils::Format(Text(41732),
        display > 0 ? StringUtils::Format("{:.0f} nits", display) : std::string(Text(40833)),
        plus->application_version) : "");
    SetProperty("DV.HDR10PlusMaxSCL", plus ? StringUtils::Format("{:.0f} | {:.0f} | {:.0f} nits",
        scaled(plus->params[0].maxscl[0]), scaled(plus->params[0].maxscl[1]),
        scaled(plus->params[0].maxscl[2])) : "");
    SetProperty("DV.HDR10PlusAverage", plus ?
        StringUtils::Format("{:.1f} nits", scaled(plus->params[0].average_maxrgb)) : "");
    SetProperty("DV.HDR10PlusCurve", !plus ? "" : plus->params[0].tone_mapping_flag ?
        StringUtils::Format(Text(41728), plus->params[0].num_bezier_curve_anchors,
            av_q2d(plus->params[0].knee_point_x), av_q2d(plus->params[0].knee_point_y)) :
        std::string(Text(41691)));
    SetProperty("DV.HDR10PlusSaturation", !plus ? "" : plus->params[0].color_saturation_mapping_flag ?
        StringUtils::Format("{:.3f}×", av_q2d(plus->params[0].color_saturation_weight)) : std::string(Text(41691)));
}
#endif

void CGUIDialogPlayerProcessInfo::Process(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
#ifdef HAVE_DVBRIDGE
  const bool enhanced = DVBRIDGE::EnhancedInfoEnabled();
  if (m_analyzer && m_analyzer->Update(currentTime))
    MarkDirtyRegion();
  const bool refresh = !m_analyzer && enhanced && currentTime >= m_nextRefresh;
  if (refresh)
  {
    m_nextRefresh = currentTime + 500;
    RefreshInfo();
  }
  else if (!m_analyzer && enhanced &&
           CServiceBroker::GetDataCacheCore().UpdateVideoProcessingProfileName(m_processingProfileName))
  {
    // A profile can change on a paused picture between the full info refreshes.
    SetProperty("DV.ToneCurve", m_processingProfileName);
  }
  m_motion.Process(*this, currentTime);
  m_motion.Begin(false);
#endif
  CGUIDialog::Process(currentTime, dirtyregions);
#ifdef HAVE_DVBRIDGE
  m_motion.End(&m_renderRegion);
  if (refresh)
    UpdatePanelHeight();
#endif
}

#ifdef HAVE_DVBRIDGE
bool CGUIDialogPlayerProcessInfo::AudioScope() const
{
  return m_analyzer && m_analyzer->IsAudio();
}

bool CGUIDialogPlayerProcessInfo::ExpandedScope() const
{
  return AudioScope() && GetProperty("CB1.ExpandedAudio").asBoolean();
}

bool CGUIDialogPlayerProcessInfo::ShowScope(bool analyzer, bool audio, bool expanded)
{
  if (analyzer && (!GetProperty("DV.Enhanced").asBoolean() ||
                   (audio && KODI::AUDIO::OMNIPHONY::Version().empty())))
    return false;
  const bool resize = analyzer != static_cast<bool>(m_analyzer) || expanded != ExpandedScope();
  if (resize && IsActive())
    m_motion.From(*this);
  if (!analyzer)
    m_analyzer.reset();
  else
  {
    if (!m_analyzer)
      m_analyzer = std::make_unique<CVideoAnalyzerPanel>();
    m_analyzer->Select(audio, expanded);
  }
  SetProperty("DV.Analyzer", analyzer);
  SetProperty("CB1.ExpandedAudio", expanded);
  if (auto* panel = GetControl(9602))
  {
    panel->SetPosition(32, expanded ? 422 : 780);
    panel->SetHeight(expanded ? 634 : 276);
  }
  m_nextRefresh = 0;
  MarkDirtyRegion();
  return true;
}

void CGUIDialogPlayerProcessInfo::TransitionToQuickSwitch()
{
  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  if (auto* quick = windows.GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT))
    quick->TransitionFrom(*this);
}

void CGUIDialogPlayerProcessInfo::Render()
{
  const CScopedGUICoverage coverage(GetProperty("DV.Enhanced").asBoolean());
  m_motion.Begin(true);
  CGUIDialog::Render();
  if (m_analyzer)
    m_analyzer->Render();
  m_motion.End();
}

void CGUIDialogPlayerProcessInfo::UpdatePanelHeight()
{
  // Initial visibility is already resolved on open, before the first frame.
  for (int layout = 0; layout < 2; ++layout)
  {
    auto* panel = GetControl(9600 + layout);
    auto* surface = GetControl(9610 + layout);
    if (!panel || !surface)
      continue;
    float content = 0.0f;
    for (int column = 0; column < 3; ++column)
      if (const auto* list = dynamic_cast<const CGUIControlGroupList*>(
              GetControl(9620 + layout * 10 + column)))
        content = std::max(content, list->GetTotalSize());
    if (content <= 0.0f)
      continue;
    const float height = 108.0f + content + 16.0f;
    panel->SetHeight(height);
    panel->SetPosition(panel->GetXPosition(), GetCoordsRes().iHeight - 24.0f - height);
    surface->SetHeight(height);
    for (int divider = 0; divider < 2; ++divider)
      if (auto* rule = GetControl(9640 + layout * 2 + divider))
        rule->SetHeight(std::max(0.0f, height - 148.0f));
  }
}
#endif

bool CGUIDialogPlayerProcessInfo::OnAction(const CAction &action)
{
#ifdef HAVE_DVBRIDGE
  const auto id = action.GetID();
  if (m_analyzer && (id == ACTION_MOVE_LEFT || id == ACTION_MOVE_RIGHT))
  {
    m_analyzer->Move(id == ACTION_MOVE_RIGHT ? 1 : -1);
    return true;
  }
  if (id == ACTION_PLAYBACK_MODE_MENU && CDVPlaybackModes::MenuEnabled())
  {
    TransitionToQuickSwitch();
    Close(true);
    return CDVPlaybackModes::ShowMenu();
  }
  const bool back = id == ACTION_NAV_BACK || id == ACTION_PREVIOUS_MENU;
  if (ExpandedScope() && (back || id == ACTION_SELECT_ITEM || id == ACTION_MOVE_DOWN))
    return ShowScope(true, true);
  if (AudioScope() && (id == ACTION_SELECT_ITEM || (!ExpandedScope() && id == ACTION_MOVE_UP)))
    return ShowScope(true, true, true);
  if ((id == ACTION_SELECT_ITEM && GetProperty("DV.Enhanced").asBoolean()) || (m_analyzer && back))
    return ShowScope(!m_analyzer);
#endif
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
#ifdef HAVE_DVBRIDGE
    const bool showMenu = CDVPlaybackModes::MenuEnabled();
    if (showMenu)
      TransitionToQuickSwitch();
    Close(showMenu);
    if (showMenu)
      CDVPlaybackModes::ShowMenu();
#else
    Close();
#endif
    return true;
  }
  return CGUIDialog::OnAction(action);
}
