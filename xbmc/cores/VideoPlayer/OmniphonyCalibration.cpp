/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "OmniphonyCalibration.h"
#ifdef CB1_HAS_COMPANION
#include "DVDCodecs/Audio/OmniphonyMeasure.h"
#include "OmniphonyControl.h"
#include "OmniphonyTuning.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEAudioSourceInfo.h"
#include "cores/AudioEngine/Utils/AEMeasurement.h"
#include "cores/AudioEngine/Utils/AEStreamData.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/log.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace KODI::AUDIO::OMNIPHONY::Calibration
{
namespace
{
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
constexpr char PROGRAM[] = "/usr/bin/omniphony-companion";
constexpr unsigned FRAMES = 480;

// Companion is a supervised, short-lived process. It never has a second
// playback device, arbitrary arguments, a shell, or an exposed OSC port.
class Companion
{
public:
  Companion() = default;
  Companion(const Companion&) = delete;
  ~Companion()
  {
    if (m_pipe >= 0)
      close(m_pipe);
    if (m_pid > 0)
    {
      kill(m_pid, SIGKILL);
      while (waitpid(m_pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
  }

  bool Launch(std::vector<std::string> arguments)
  {
    arguments.insert(arguments.begin(), PROGRAM);
    std::vector<char*> argv;
    for (auto& s : arguments)
      argv.emplace_back(s.data());
    argv.push_back(nullptr);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
      return false;
    m_pipe = pair[0];
    posix_spawn_file_actions_t actions;
    bool ok = false;
    if (pair[0] > 2 && pair[1] > 2 && posix_spawn_file_actions_init(&actions) == 0)
    {
      pid_t pid{};
      ok = !posix_spawn_file_actions_adddup2(&actions,pair[1],STDIN_FILENO) &&
           !posix_spawn_file_actions_adddup2(&actions,pair[1],STDOUT_FILENO) &&
           !posix_spawn_file_actions_addopen(&actions,STDERR_FILENO,"/dev/null",O_WRONLY,0) &&
           !posix_spawn_file_actions_addclosefrom_np(&actions,3) &&
           !posix_spawn(&pid,PROGRAM,&actions,nullptr,argv.data(),environ);
      if (ok)
        m_pid = pid;
      posix_spawn_file_actions_destroy(&actions);
    }
    close(pair[1]);
    return ok;
  }

  enum class Result {Failed, Pending, Line, Finished};
  Result Read(std::string& line, int timeout)
  {
    auto end=m_queue.find('\n');
    if (end == std::string::npos)
    {
      pollfd fds{m_pipe,POLLIN,0};
      int rc=poll(&fds,1,timeout);
      if (rc < 0 && errno != EINTR)
        return Result::Failed;
      if (rc <= 0)
        return Result::Pending;
      char bytes[4096];
      const auto n=recv(m_pipe,bytes,sizeof(bytes),MSG_DONTWAIT);
      if (n < 0)
        return errno==EINTR || errno==EAGAIN ? Result::Pending : Result::Failed;
      if (!n)
      {
        int status{};
        const auto pid=waitpid(m_pid,&status,WNOHANG);
        if (!pid || (pid<0 && errno==EINTR))
          return Result::Pending;
        m_pid=-1;
        return pid>0 && m_queue.empty() && WIFEXITED(status) && WEXITSTATUS(status)==0 ?
            Result::Finished : Result::Failed;
      }
      m_queue.append(bytes,n);
      if (m_queue.size()>65536)
        return Result::Failed;
      end=m_queue.find('\n');
      if (end==std::string::npos)
        return Result::Pending;
    }
    line=m_queue.substr(0,end);
    m_queue.erase(0,end+1);
    return Result::Line;
  }

  bool Reply(std::string text)
  {
    text.push_back('\n');
    return send(m_pipe,text.data(),text.size(),MSG_NOSIGNAL|MSG_DONTWAIT) ==
           static_cast<ssize_t>(text.size());
  }

private:
  pid_t m_pid{-1};
  int m_pipe{-1};
  std::string m_queue;
};

struct Plan
{
  std::string base, device, mic;
  unsigned count{}, input{};
  uint64_t epoch{}, existing{}, tuning{};
  float volume{};
  bool calibrated{};
  fs::path CalibrationFile() const { return fs::path(base)/"omniphony"/"microphone.txt"; }
};

std::mutex g_lock;
struct Task
{
  std::thread worker;
  std::atomic<bool> stop{},busy{};
  std::atomic<int64_t> heartbeat{};
  uint64_t serial{};
  Clock::time_point expires;
  std::atomic<bool> shutdown{};
  std::string owner;
  Plan plan;
  Json info, bank, previous;
  ~Task()
  {
    stop=true;
    if (worker.joinable())
      worker.join();
  }
} task;

int64_t Now()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

bool Route(const Plan& plan)
{
  AE::SinkInfo current;
  auto* engine=CServiceBroker::GetActiveAE();
  return engine && engine->GetCurrentSinkInfo(current) &&
         current.format.m_sampleRate==48000 && SpeakerDevice(plan.count)==plan.device &&
         plan.epoch==AE::Measurement::epoch;
}

// ActiveAE may run the idle GUI in stereo. Bind consent to the actual
// opened device, then check the full channel map on the dedicated stream.
std::string IdleDevice(unsigned channels)
{
  const auto layout=CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  if (!((layout==AE_CH_LAYOUT_2_0 && channels==2) || (layout==AE_CH_LAYOUT_2_1 && channels==3) ||
        (layout==AE_CH_LAYOUT_5_1 && channels==6) || (layout==AE_CH_LAYOUT_7_1 && channels==8)))
    return {};
  AE::SinkInfo current;
  auto* engine=CServiceBroker::GetActiveAE();
  if (!engine || !engine->GetCurrentSinkInfo(current) || current.mode!=AE::SinkMode::PCM ||
      current.device.empty() || current.device=="Default")
    return {};
  return current.device;
}

bool SameSetup(const Plan& plan)
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && !player->IsPlaying() && !plan.device.empty() && !plan.base.empty() &&
         plan.base==CSpecialProtocol::TranslatePath("special://profile/") &&
         IdleDevice(plan.count)==plan.device;
}

bool Ready(const Plan& plan)
{
  auto* engine=CServiceBroker::GetActiveAE();
  return SameSetup(plan) && engine && !engine->IsMuted() && plan.volume>0 &&
         engine->GetVolume()==plan.volume && plan.epoch==AE::Measurement::epoch;
}

bool Revisions(const Plan& plan)
{
  const auto tuning=plan.count <= 3 ? Json::object() : TUNING::Load(plan.base,plan.count);
  const auto room=ROOM::Load(plan.base,plan.count);
  return (plan.count<=3 || (TUNING::Flat(tuning,plan.count) && tuning.at("revision")==plan.tuning)) &&
         room.is_object() && room.contains("revision") && room.at("revision")==plan.existing;
}

struct Scratch
{
  fs::path root;
  ~Scratch()
  {
    std::error_code ec;
    if (!root.empty())
      fs::remove_all(root,ec);
  }
};

Json ReadJson(const fs::path& path)
{
  std::ifstream in(path,std::ios::binary|std::ios::ate);
  if (!in || in.tellg()<=0 || in.tellg()>1024*1024)
    return {};
  in.seekg(0);
  return Json::parse(in,nullptr,false);
}

// Keep the capture fault bits for diagnostics before removing the scratch
// recording. Never forward a report, device name or microphone samples.
uint32_t CaptureFaults(const fs::path& take, int groups)
{
  uint32_t flags = 0;
  for (int pass = 1; pass <= 2; ++pass)
  {
    const auto folder = take / ("pass-" + std::to_string(pass));
    for (int i = 0; i <= groups; ++i)
    {
      const auto root = i == 0 ? folder : folder / ("sweep-" + std::to_string(i));
      const auto report = ReadJson(root / "batch-report.json");
      if (!report.is_object() || !report.contains("capture"))
        continue;
      const auto& capture = report.at("capture");
      if (capture.contains("fault_flags") && capture.at("fault_flags").is_number_unsigned())
        flags |= capture.at("fault_flags").get<uint32_t>();
    }
  }
  return flags;
}

bool Proposal(const Plan& plan,const fs::path& take,const Json& event,Json& state,Json& bank)
{
  const auto folder=event.at("folder").get<std::string>();
  if (!folder.starts_with("room-correction-") ||
      folder.find_first_not_of("0123456789",16)!=std::string::npos)
    return false;
  const auto manifest=ReadJson(take/folder/"room-correction.json");
  const auto curves=ReadJson(take/folder/"room-correction-curves.json");
  if (manifest.at("schema_version")!=1 || !curves.is_array() ||
      !manifest.at("outputs").is_array() || manifest.at("outputs").size()!=plan.count)
    return false;
  const auto names=ROOM::Names(plan.count);
  Json targets=Json::object(), filters=Json::object(), align=Json::object(), seen=Json::object();
  for (const auto& target : event.at("targets"))
  {
    const auto id=target.at("output_id").get<std::string>();
    if (targets.contains(id) || id=="LFE" || std::find(names.begin(),names.end(),id)==names.end())
      return false;
    targets[id]={{"gain_db",target.at("gain_db")},{"delay_ms",target.at("delay_ms")}};
  }
  for (const auto& row : manifest.at("outputs"))
  {
    const auto id=row.at("output_id").get<std::string>();
    if (seen.contains(id) || std::find(names.begin(),names.end(),id)==names.end())
      return false;
    seen[id]=true;
    if (row.at("file").is_null())
    {
      if (!row.at("refusal").is_string())
        return false;
      continue;
    }
    if (!targets.contains(id) || row.at("sample_rate")!=48000 || !row.at("refusal").is_null() ||
        !row.at("taps").is_number_unsigned() || row.at("taps")>65536)
      return false;
    std::ifstream input(take/(id+".f32"),std::ios::binary|std::ios::ate);
    const auto bytes=row.at("taps").get<unsigned>()*4u;
    if (!input || input.tellg()!=static_cast<std::streamoff>(bytes))
      return false;
    std::string data(bytes,'\0');
    if (!input.seekg(0).read(data.data(),bytes))
      return false;
    filters[id]=Base64::Encode(data);
    align[id]=targets.at(id);
  }
  bank={{"device",plan.device},{"revision",plan.existing},{"rate",48000u},
        {"filters",filters},{"alignment",align}};
  ROOM::Bank checked;
  if (filters.size()!=event.at("filters") || !ROOM::Decode(bank,plan.count,checked))
    return false;
  state={{"phase","review"},{"channels",plan.count},{"outputs",manifest.at("outputs")},
         {"targets",align},{"warnings",event.at("warnings")},{"curves",curves},
         {"device",plan.device}};
  return true;
}

bool SignalAllowed(const Json& request)
{
  const auto& cmd=request.at("command");
  if (cmd.at("type")!="start")
    return true;
  const auto& signal=cmd.at("signal");
  const bool bass=cmd.at("output_id")=="LFE";
  if (cmd.value("bass_managed",false) || signal.at("duration_ms")!=3000 ||
      signal.at("peak_dbfs")!=-36 || signal.at("start_hz")!=(bass ? 25 : 60) ||
      signal.at("end_hz")!=(bass ? 120 : 20000) ||
      cmd.at("reference_output_id")!=(bass ? "LFE" : "FL"))
    return false;
  for (const auto& id : cmd.at("sequence_outputs"))
    if ((id=="LFE")!=bass)
      return false;
  return true;
}

bool Watch(const Plan& plan)
{
  return !task.stop && !task.shutdown && Now()-task.heartbeat < 2500 &&
         plan.epoch==AE::Measurement::epoch;
}

bool Scan(Json& result)
{
  Companion child;
  if (!child.Launch({"host-inputs"}))
    return false;
  const auto deadline=Clock::now()+8s;
  std::string line;
  while (!task.stop && Clock::now()<deadline)
  {
    switch (child.Read(line,50))
    {
      case Companion::Result::Line:
        result=Json::parse(line);
        break;
      case Companion::Result::Pending:
        break;
      case Companion::Result::Finished:
        return result.at("event")=="inputs" && result.at("devices").is_object();
      default:
        return false;
    }
  }
  return false;
}

struct Sink
{
  IAE::StreamPtr stream;
  ~Sink()
  {
    if (stream)
    {
      stream->Flush();
      stream.get_deleter().setFinish(false);
    }
  }
};

bool Run(const Plan& plan,Json& state,Json& bank)
{
  std::error_code ec;
  if (fs::space("/tmp",ec).available<256*1024*1024 || ec)
  {
    state={{"phase","space"}};
    return false;
  }
  char dir[]="/tmp/cb1-acoustic-XXXXXX";
  if (!mkdtemp(dir))
    return false;
  Scratch scratch{fs::path(dir)};
  const auto take=scratch.root/"capture";
  MeasurementSession renderer;
  if (!renderer.Open("/usr/share/omniphony/config","/usr/lib/omniphony/libreference_bridge.so",plan.count))
    return false;

  AE::Measurement::Lease lease;
  if (!lease.held || !Watch(plan) || !Revisions(plan))
    return false;
  auto* engine=CServiceBroker::GetActiveAE();
  AEAudioFormat format;
  format.m_dataFormat=AE_FMT_FLOAT;
  format.m_sampleRate=48000;
  format.m_channelLayout+=AE_CH_FL;
  format.m_channelLayout+=AE_CH_FR;
  if (plan.count==3)
    format.m_channelLayout+=AE_CH_LFE;
  else if (plan.count>=6)
    for (auto c : {AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR})
      format.m_channelLayout+=c;
  if (plan.count==8)
  {
    format.m_channelLayout+=AE_CH_SL;
    format.m_channelLayout+=AE_CH_SR;
  }
  Sink sink{engine->MakeStream(format,AESTREAM_MEASUREMENT)};
  if (!sink.stream || !Watch(plan) || !engine->ConfirmSinkConfiguration() ||
      !Watch(plan) || !Route(plan))
    return false;
  AE::SinkInfo confirmed;
  if (!engine->GetCurrentSinkInfo(confirmed) || confirmed.device!=plan.device ||
      confirmed.format.m_sampleRate!=48000 || confirmed.mode!=AE::SinkMode::PCM)
    return false;
  // ActiveAE can keep the whole hardware ring full of silence. Leave
  // room to prime it with a block even on 200 ms ALSA configurations.
  const double highWater=std::clamp(static_cast<double>(confirmed.bufferSeconds)+0.010,0.18,0.26);
  CLog::Log(LOGDEBUG,"CB1 Omniphony: calibration channels={} sink={:.0f} ms queue={:.0f} ms",
            plan.count,1000*confirmed.bufferSeconds,1000*highWater);
  AE::Measurement::Arm(plan.device,confirmed.format,plan.epoch);
  std::vector<std::string> args{"host-alignment","--device",plan.mic,"--channel",
    std::to_string(plan.input),"--directory",take.string()};
  if (plan.calibrated)
  {
    args.emplace_back("--calibration");
    args.emplace_back(plan.CalibrationFile().string());
  }
  Companion child;
  if (!child.Launch(std::move(args)))
    return false;
  std::array<float,FRAMES*8> pcm{};
  std::string line,reply;
  Json proposal;
  const auto start=Clock::now();
  auto due=start;
  auto acceptedUntil=start;
  auto check=start;
  auto hold=start;
  unsigned pending=0;
  bool emitting=false;
  bool started=false;
  bool finished=false;
  while (Watch(plan) && Clock::now()-start<5min)
  {
    const auto now=Clock::now();
    if (now>=check)
    {
      if (!Route(plan))
        return false;
      check=now+100ms;
    }
    // Never queue an entire sweep in AudioEngine. Follow its real clock and
    // retain unsent samples when a buffer accepts a partial write.
    if (now>=due)
    {
      // The estimated sink delay decays even if the device clock stalls.
      // Compare elapsed time with complete 10 ms blocks actually accepted,
      // allowing one queue of jitter and bounding any early write credit.
      if (now-due>100ms || now-acceptedUntil>250ms)
      {
        CLog::Log(LOGWARNING,"CB1 Omniphony: measurement clock slipped, due={} ms deficit={} ms",
                  std::chrono::duration_cast<std::chrono::milliseconds>(now-due).count(),
                  std::chrono::duration_cast<std::chrono::milliseconds>(now-acceptedUntil).count());
        state={{"phase","refused"},{"reason","timing"}};
        return false;
      }
      const double delay=sink.stream->GetDelay();
      if (!std::isfinite(delay) || delay>0.38 || delay< -0.02)
      {
        CLog::Log(LOGWARNING,"CB1 Omniphony: invalid measurement output delay {:.0f} ms",1000*delay);
        state={{"phase","refused"},{"reason","timing"}};
        return false;
      }
      if (!pending && delay>highWater)
        due=now+4ms;
      else if (pending || sink.stream->GetSpace())
      {
        if (!pending)
        {
          if (!renderer.Render(pcm.data(),FRAMES,pcm.size()))
            return false;
          pending=FRAMES;
        }
        const uint8_t* data=reinterpret_cast<const uint8_t*>(pcm.data());
        if (!Watch(plan))
          return false;
        const auto written=sink.stream->AddData(&data,FRAMES-pending,pending,nullptr);
        if (written>pending)
          return false;
        pending-=written;
        if (!pending)
        {
          acceptedUntil=std::min(now+200ms,acceptedUntil+10ms);
          due=std::max(now-20ms,due)+((delay<0.08 && now-start<2s) ? 5ms : 10ms);
        }
      }
    }
    if (hold>now)
    {
      std::this_thread::sleep_for(2ms);
      continue;
    }
    if (!reply.empty())
    {
      if (!child.Reply(std::move(reply)))
        return false;
      reply.clear();
    }
    const auto status=child.Read(line,2);
    if (status==Companion::Result::Pending)
      continue;
    if (status==Companion::Result::Failed)
      return false;
    if (status==Companion::Result::Finished)
      return !emitting && finished && Watch(plan) && Route(plan) && Revisions(plan) &&
             proposal.is_object() && Proposal(plan,take,proposal,state,bank);

    const auto msg=Json::parse(line);
    if (msg.contains("event"))
    {
      const auto name=msg.at("event").get<std::string>();
      if (name=="complete")
        proposal=msg;
      else if (name=="refused")
      {
        state={{"phase","refused"},{"reason",msg.value("reason","qualification")},
               {"codes",msg.value("codes",Json::array())}};
        if (state.at("reason") == "references")
          CLog::Log(LOGWARNING, "CB1 Omniphony: sweep reference markers missing or ambiguous");
        if (state.at("reason") == "capture")
        {
          const auto flags = CaptureFaults(take, plan.count);
          state["captureFlags"] = flags;
          CLog::Log(LOGWARNING,
                    "CB1 Omniphony: capture refused, flags={} queue={} stream={} invalid={} "
                    "timestamp={} length={}",
                    flags, bool(flags & 1), bool(flags & 2), bool(flags & 4), bool(flags & 8),
                    bool(flags & 16));
        }
        return false;
      }
      else
      {
        std::lock_guard guard(g_lock);
        task.info={{"phase","recording"},{"step",name},{"pass",msg.at("pass")},
                   {"channel",msg.at("channel")}};
      }
      continue;
    }
    if (!SignalAllowed(msg) || !renderer.Exchange(line,reply))
      return false;
    const auto& command=msg.at("command").at("type");
    if (command=="start")
    {
      emitting=true;
      started=true;
      finished=false;
    }
    // The engine reports rendered frames. Companion must not start its
    // capture tail until those samples have reached the output.
    if (emitting && (command=="status" || command=="start"))
    {
      const auto response=Json::parse(reply);
      const auto& body=response.at("reply");
      if (body.contains("signal") && body.at("signal").is_object())
      {
        const auto& sig=body.at("signal");
        if (sig.at("rendered_frames")==sig.at("total_frames") && sig.at("total_frames")>0)
        {
          const double remaining=sink.stream->GetDelay();
          if (!std::isfinite(remaining) || remaining>0.38)
            return false;
          hold=Clock::now()+std::chrono::milliseconds(110+static_cast<int>(1000*std::max(remaining,0.)));
          emitting=false;
          finished=started;
        }
      }
    }
  }
  return false;
}

void Work(bool scan,Plan plan)
{
  Json state, bank;
  bool ok=false;
  try
  {
    if (scan)
    {
      ok=Scan(state);
      state["phase"]="devices";
    }
    else
      ok=Run(plan,state,bank);
  }
  catch (const std::exception&)
  {
    ok=false;
  }
  std::lock_guard guard(g_lock);
  if (task.stop)
    state={{"phase","cancelled"}};
  else if (!ok && (!state.is_object() || (state.value("phase","")!="refused" &&
                                          state.value("phase","")!="space")))
    state={{"phase",scan ? "input-error" : Now()-task.heartbeat>=2500 ? "expired" :
                           plan.epoch!=AE::Measurement::epoch ? "changed" : "failed"}};
  CLog::Log(LOGINFO,"CB1 Omniphony: calibration {} channels={} state={}",
            task.serial,plan.count,state.value("phase","unknown"));
  if (!ok || task.stop)
    task.previous={};
  task.info=std::move(state);
  task.bank=ok && !task.stop ? std::move(bank) : Json{};
  task.busy=false;
  task.expires=Clock::now()+15min;
}

Json Failure(const char* reason)
{
  return {{"ok",false},{"reason",reason}};
}

Json Snapshot()
{
  auto result=task.info;
  result["ok"]=true;
  result["version"]=1;
  result["job"]=std::to_string(task.serial);
  return result;
}

void Start(bool scan)
{
  if (task.worker.joinable())
    task.worker.join();
  task.stop=false;
  task.heartbeat=Now();
  task.busy=true;
  task.info={{"phase",scan ? "scanning" : "starting"}};
  try
  {
    task.worker=std::thread(Work,scan,task.plan);
  }
  catch (const std::system_error&)
  {
    task.busy=false;
    task.info={{"phase","failed"}};
  }
}
bool CancelActive()
{
  if (!task.busy)
    return false;
  task.stop=true;
  if (AE::Measurement::reserved)
    AE::Measurement::Invalidate();
  return true;
}
} // namespace

bool Cancel()
{
  std::lock_guard guard(g_lock);
  if (task.info.is_object() && task.info.value("phase","")=="armed")
  {
    task.info={{"phase","cancelled"}};
    task.previous={};
    return true;
  }
  return CancelActive();
}

void Shutdown()
{
  {
    std::lock_guard guard(g_lock);
    task.shutdown=true;
    task.stop=true;
  }
  if (task.worker.joinable())
    task.worker.join();
}

Json Request(const Json& request, const std::string& owner)
{
  std::lock_guard guard(g_lock);
  const auto action=request.at("action").get<std::string>();
  if (owner.empty() || task.shutdown || !MeasurementSession::Supported())
    return Failure("audio-unavailable");
  if (!task.busy && Clock::now()>task.expires)
  {
    task.bank={};
    task.previous={};
    task.owner.clear();
    task.plan={};
    task.info={};
  }
  if (action=="resume")
  {
    if (owner==task.owner && !task.busy && Clock::now()<task.expires &&
        task.info.value("phase","")=="saved" &&
        task.plan.base==CSpecialProtocol::TranslatePath("special://profile/"))
      return Snapshot();
    return {{"ok",true},{"phase","idle"},{"version",1}};
  }
  if (action=="scan")
  {
    if (task.busy || (!task.owner.empty() && Clock::now()<task.expires &&
        (task.info.value("phase","")=="saved" || (owner!=task.owner &&
        (task.info.value("phase","")=="armed" || task.info.value("phase","")=="review")))))
      return Failure("busy");
    task.owner=owner;
    task.bank={};
    task.previous={};
    task.plan={};
    task.serial++;
    Start(true);
    return Snapshot();
  }
  if (owner!=task.owner || request.at("job")!=std::to_string(task.serial))
    return Failure("stale");
  if (action=="cancel" || action=="done")
  {
    if (task.info.value("phase","")=="saved" && action!="done")
      return Snapshot();
    CancelActive();
    task.bank={};
    task.owner.clear();
    task.previous={};
    task.info={{"phase","cancelled"}};
    return Snapshot();
  }
  if (action=="poll" && task.busy)
  {
    if (!task.plan.base.empty() &&
        task.plan.base!=CSpecialProtocol::TranslatePath("special://profile/"))
    {
      CancelActive();
      return Failure("stale");
    }
    const auto now=Now();
    if (now-task.heartbeat>=2500)
    {
      CancelActive();
      return Failure("expired");
    }
    task.heartbeat=now;
    return Snapshot();
  }
  if (task.busy || Clock::now()>task.expires)
    return Failure("stale");
  if (action=="poll")
    return Snapshot();
  const auto phase=task.info.value("phase","");
  if (action=="prepare" && phase=="devices")
  {
    Plan p;
    p.base=CSpecialProtocol::TranslatePath("special://profile/");
    p.mic=request.at("input").get<std::string>();
    p.input=request.at("channel").get<unsigned>();
    p.count=request.at("channels").get<unsigned>();
    p.epoch=AE::Measurement::epoch;
    p.device=IdleDevice(p.count);
    auto* engine=CServiceBroker::GetActiveAE();
    if (!engine || !task.info.at("devices").contains(p.mic) ||
        task.info.at("devices").at(p.mic)<p.input)
      return Failure("invalid-input");
    p.volume=engine->GetVolume();
    if (!Ready(p))
      return Failure("check-output");
    const auto tuning=p.count<=3 ? Json::object() : TUNING::Load(p.base,p.count);
    if (p.count>3 && !TUNING::Flat(tuning,p.count))
      return Failure("manual-controls");
    const auto room=ROOM::Load(p.base,p.count);
    ROOM::Bank previous;
    if (!ROOM::Decode(room,p.count,previous))
      return Failure("invalid-or-stale-room");
    p.existing=previous.revision;
    p.tuning=p.count<=3 ? 0 : tuning.at("revision").get<uint64_t>();
    std::error_code ec;
    p.calibrated=fs::is_regular_file(p.CalibrationFile(),ec);
    task.info={{"phase","armed"},{"channels",p.count},{"device",p.device},
               {"input",p.mic},{"channel",p.input},{"volume",std::lround(100*p.volume)},
               {"calibrated",p.calibrated},{"replace",!previous.fir.empty()}};
    task.plan=p;
    task.previous=room;
    task.expires=Clock::now()+60s;
    return Snapshot();
  }
  if (!request.value("confirmed",false))
    return Failure("confirmation");
  if (action=="start" && phase=="armed" && Ready(task.plan) && Revisions(task.plan))
  {
    Start(false);
    return Snapshot();
  }
  if ((action=="apply" && phase=="review") || (action=="restore" && phase=="saved"))
  {
    auto& p=task.plan;
    if (!SameSetup(p) || (action=="apply" && p.epoch!=AE::Measurement::epoch))
      return Failure("check-output");
    std::lock_guard fileLock(ROOM::writeLock);
    if (!Revisions(p))
      return Failure("stale");
    auto next=action=="restore" ? task.previous : task.bank;
    next["revision"]=p.existing;
    if (!ROOM::StoreLocked(p.base,p.count,next))
      return Failure("invalid-or-stale-room");
    ++p.existing;
    task.expires=Clock::now()+15min;
    task.info={{"phase",action=="apply" ? "saved" : "restored"},{"channels",p.count}};
    task.bank={};
    return Snapshot();
  }
  return Failure("check-output");
}
}
#endif
