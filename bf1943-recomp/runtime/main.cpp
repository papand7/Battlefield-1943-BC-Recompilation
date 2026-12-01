// bf1943: native host for the recompiled Battlefield 1943 code.
// Usage: bf1943 [--game <dir with default.xex>] [--user <writable dir>] [--trace]
#include <fstream>
#include "kernel.h"
#include "admin.h"
#include "admin_server.h"
#include "lan.h"
#include "pc_settings.h"
#include "texture_replacement.h"  // xenia_shims
#include "pbr_shaders.h"          // xenia_shims
#include "xenia_bridge.h"
#include "bot_knowledge.h"
#include "bot_llm.h"
#include "replay.h"
#include "spectate.h"
namespace xe::gpu::scenefx { void Configure(const char* settings); bool Enabled(); }  // xenia gpu/vulkan/scene_fx.h

#include "../tools/msvc_compat/crash_diag.h"  // symbolised stack on crash

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <csignal>
#include <fcntl.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <vector>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

using namespace rt;

// A fault in guest memory: what and where, with the guest registers.
static void ReportGuestFault(uint8_t* addr, bool write) {
    if (addr >= g_base && addr < g_base + PPC_MEMORY_SIZE + 0x10000) {
      RT_ERROR("guest memory fault: %s of guest address %08llX (thread %u)",
               write ? "write" : "read", (unsigned long long)(addr - g_base),
               CurrentThreadId());
      RT_ERROR("  page %scommitted; physical heap %X in use, virtual heap %X in use",
               IsCommitted(uint32_t(addr - g_base)) ? "" : "not ", g_physical_heap->used_bytes(),
               g_virtual_heap->used_bytes());
      if (PPCContext* c = CurrentContext()) {
        const PPCRegister* r[] = {&c->r0, &c->r1, &c->r2, &c->r3, &c->r4, &c->r5, &c->r6, &c->r7,
                                  &c->r8, &c->r9, &c->r10, &c->r11, &c->r12, &c->r13, &c->r14, &c->r15,
                                  &c->r16, &c->r17, &c->r18, &c->r19, &c->r20, &c->r21, &c->r22, &c->r23,
                                  &c->r24, &c->r25, &c->r26, &c->r27, &c->r28, &c->r29, &c->r30, &c->r31};
        for (int i = 0; i < 32; i += 4)
          RT_ERROR("  r%-2d %08X  r%-2d %08X  r%-2d %08X  r%-2d %08X", i, r[i]->u32, i + 1, r[i + 1]->u32,
                   i + 2, r[i + 2]->u32, i + 3, r[i + 3]->u32);
        for (const PPCRegister* reg : {&c->r3, &c->r30, &c->r31}) {
          uint32_t a = reg->u32 & ~3u;
          if (a < 0x10000 || !IsCommitted(a) || !IsCommitted(a + 63)) continue;
          RT_ERROR("  [%08X] %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X", a,
                   Ld32(a), Ld32(a + 4), Ld32(a + 8), Ld32(a + 12), Ld32(a + 16), Ld32(a + 20),
                   Ld32(a + 24), Ld32(a + 28), Ld32(a + 32), Ld32(a + 36), Ld32(a + 40), Ld32(a + 44));
        }
      }
    }
}
// The console's physical memory (0xA0000000 up, both its views) is all
// there: a stale pointer into memory freed and reused reads junk on it, and
// the game goes on. Here a page no allocation ever reached faulted and ended
// the game (Bad Company's collision jobs, a destroyed building's mesh). Such
// a page is mapped (zero) on its first touch instead.
static bool MapPhysicalOnDemand(uint8_t* addr) {
  if (addr < g_base + 0xA0000000ull || addr >= g_base + 0x100000000ull) return false;
  uint32_t guest = uint32_t(addr - g_base);
  if (IsCommitted(guest)) return false;  // (a protected page: the write watches' own)
  Commit(guest & ~0xFFFu, 0x1000);
  static std::atomic<int> said{0};
  if (said++ < 20)
    RT_WARN("guest touched physical memory nothing had allocated (%08X, thread %u): mapped, zero, as the console's",
            guest, CurrentThreadId());
  return true;
}

#ifdef _WIN32
static LONG WINAPI GuestFaultReporter(EXCEPTION_POINTERS* ep) {
  auto* rec = ep->ExceptionRecord;
  if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
    auto* addr = reinterpret_cast<uint8_t*>(rec->ExceptionInformation[1]);
    if (MapPhysicalOnDemand(addr)) return EXCEPTION_CONTINUE_EXECUTION;
    ReportGuestFault(addr, rec->ExceptionInformation[0] != 0);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
#else
// Linux: back to a guarded call (rt::g_fault_guard) if one is running; else
// report, then let the default action end the process (core dump).
thread_local sigjmp_buf* rt::g_fault_guard = nullptr;
static void GuestFaultSignal(int sig, siginfo_t* info, void*) {
  if (rt::g_fault_guard) siglongjmp(*rt::g_fault_guard, 1);
  if (MapPhysicalOnDemand(static_cast<uint8_t*>(info->si_addr))) return;
  ReportGuestFault(static_cast<uint8_t*>(info->si_addr), false);
  bf_crash_diag::PrintStack(nullptr);
  signal(sig, SIG_DFL);
  raise(sig);
}
#endif

// "12:start,15.5:a,20:down,30:back*3,40:ly+*2" -> scripted virtual pad presses
// (held 150 ms, or the seconds after '*'). Sticks: lx+ lx- ly+ ly- rx+ rx- ry+
// ry- (full deflection; ly+ = forward), triggers: lt rt.
static void ParsePresses(const std::string& spec) {
  static const std::pair<const char*, uint16_t> kNames[] = {
      {"up", 0x0001}, {"down", 0x0002}, {"left", 0x0004}, {"right", 0x0008},
      {"start", 0x0010}, {"back", 0x0020}, {"lb", 0x0100}, {"rb", 0x0200},
      {"a", 0x1000}, {"b", 0x2000}, {"x", 0x4000}, {"y", 0x8000}};
  size_t pos = 0;
  while (pos < spec.size()) {
    size_t end = spec.find(',', pos);
    std::string item = spec.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    size_t colon = item.find(':');
    if (colon != std::string::npos) {
      double t = atof(item.substr(0, colon).c_str());
      std::string name = item.substr(colon + 1);
      double hold = 0.15;
      if (size_t star = name.find('*'); star != std::string::npos) {
        hold = atof(name.c_str() + star + 1);
        name.resize(star);
      }
      for (auto& [n, bits] : kNames)
        if (name == n) g_scripted_presses.push_back({t, bits, hold});
      static const char* kAxes[] = {"lx", "ly", "rx", "ry"};
      for (int a = 0; a < 4; ++a)
        if (name.size() == 3 && name.compare(0, 2, kAxes[a]) == 0 && (name[2] == '+' || name[2] == '-'))
          g_scripted_presses.push_back({t, 0, hold, a, name[2] == '+' ? 1 : -1});
      if (name == "lt" || name == "rt") g_scripted_presses.push_back({t, 0, hold, name == "lt" ? 4 : 5, 1});
    }
    if (end == std::string::npos) break;
    pos = end + 1;
  }
}

// --bots N: N bot players on the host's own server (bot_players.cpp).
int rt::g_bot_count = 0;
bool rt::g_training = false;
double rt::g_time_speed = 1.0, rt::g_time_speed_target = 1.0;
std::atomic<int64_t> rt::g_level_open_ms{0}, rt::g_file_open_ms{0};
extern "C" double g_bf_timebase_scale;  // memory.cpp: the mftb rate (ppc_overrides.h)
bool rt::g_no_audio = false;  // --no-audio (the Linux server decodes XMA too; it has no sound device)

int main(int argc, char** argv) {
  std::filesystem::path exe_dir = std::filesystem::path(argv[0]).parent_path();
  g_game_root = "original/v106";
  g_user_root = "userdata";
  int aniso = 5;            // 16x anisotropic filtering (--aniso 0: the game's own)
  // Sun shadowmap size (game: 1024). Each slice is drawn in one pass, so it
  // must fit the 10 MB EDRAM as 32-bit depth: 1600x1600 (20 tiles of 80 x 1600
  // rows) is the largest square that does. At 2048 the game draws and resolves
  // only a 1040-wide strip of each 2048x2048 slice; the rest stays 0, and
  // shadows falling there vanish (which half a receiver lands in moves with
  // the shadow distance).
  int shadowmap = 1600;
  uint32_t texture_mb = 0;
  std::string shader_dump;  // --dump-shaders <dir>
  int res_scale = 2, present_effect = 5, window_w = 0, window_h = 0;  // --res-scale, --sharpen, --window
  bool fullscreen = false;                                            // --display
  bool frame_gen = false;                                             // --frame-gen
  std::string upscale_quality = "off";                              // --upscale-quality
  std::string bot_llm;                                                // --bot-llm
  int train_minutes = 0;                                              // --train-minutes
  bool hdr = false;                                                   // --hdr, --hdr-white, --hdr-peak
  float hdr_white = 200.0f, hdr_peak = 1000.0f;
  // --preset stock|enhanced|vivid|toon|noir|ww2: the graphics options it stands for go
  // first, so the other options can still change them. stock: the game's own
  // rendering; enhanced: PBR materials, scene effects (sun shafts, haze,
  // screen-space and ray-traced shadows), the 1600 shadowmap at 300 m and 4x
  // vegetation detail; vivid, toon, noir and ww2: enhanced with that look.
  std::vector<std::string> preset_args;
  std::vector<char*> expanded_argv;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--preset")) continue;
    std::string preset = argv[i + 1];
    if (preset == "stock") {
      preset_args = {"--shadowmap", "0", "--shadow-distance", "0", "--lod", "1"};
    } else {
      // Particles at full resolution with the game's "Nice" shading (the
      // 360 drew them at half resolution, simply shaded).
      // Objects down to 0.2 % of the screen are drawn (the game's: 1 %: buildings
      // and trees popped in on approach) and vegetation has 8x the detail range.
      preset_args = {"--pbr", "--scene-fx", "--grade", "1", "--emitter", "QuadHalfResEnable=0,QuadSimpleRenderingEnable=0",
                     "--lod", "8", "--worldrender", "MinScreenArea=0.002"};
      if (preset == "vivid" || preset == "toon" || preset == "noir" || preset == "ww2") {
        preset_args.push_back("--look");
        preset_args.push_back(preset);
      }
    }
    expanded_argv.push_back(argv[0]);
    for (auto& p : preset_args) expanded_argv.push_back(p.data());
    for (int k = 1; k < argc; ++k) {
      if (k == i || k == i + 1) continue;
      expanded_argv.push_back(argv[k]);
    }
    argc = int(expanded_argv.size());
    argv = expanded_argv.data();
    break;
  }
  std::string join_address;  // --join
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--game" && i + 1 < argc) g_game_root = argv[++i];
    else if (a == "--user" && i + 1 < argc) g_user_root = argv[++i];
    else if (a == "--trace") g_trace_imports = true;
    else if (a == "--toy-gpu") g_use_xenia_gpu = false;   // count PM4 only, no Vulkan
    else if (a == "--headless") g_present = false;
    else if (a == "--dedicated") {
      g_dedicated = true;
      g_present = false;
      g_use_xenia_gpu = false;
      g_lan_host = true;
    }
    else if (a == "--join" && i + 1 < argc) join_address = argv[++i];
    else if (a == "--password" && i + 1 < argc) rt::g_server_password = argv[++i];
    else if (a == "--join-password" && i + 1 < argc) rt::g_join_password = argv[++i];
    else if (a == "--admin-password" && i + 1 < argc) rt::g_admin_password = argv[++i];  // remote admins' (/login)
    else if (a == "--console") rt::g_admin_console = true;  // admin commands on stdin (a windowed host too)
    else if ((a == "--servername" || a == "--server-name") && i + 1 < argc) rt::g_server_name = argv[++i];
    else if (a == "--name" && i + 1 < argc) g_gamertag = std::string(argv[++i]).substr(0, 15);
    else if (a == "--maps" && i + 1 < argc) {
      std::string list = argv[++i];
      for (size_t p = 0; p <= list.size();) {
        size_t c = list.find(',', p);
        if (c == std::string::npos) c = list.size();
        if (c > p) g_map_rotation.push_back(list.substr(p, c - p));
        p = c + 1;
      }
    }
    else if (a == "--press" && i + 1 < argc) ParsePresses(argv[++i]);
    else if (a == "--capture" && i + 1 < argc) g_capture_seconds = uint32_t(atoi(argv[++i]));
    else if (a == "--capture-burst" && i + 1 < argc) g_capture_burst = uint32_t(atoi(argv[++i]));
    else if (a == "--look-showcase" && i + 1 < argc) g_look_showcase = uint32_t(atoi(argv[++i]));
    else if (a == "--look" && i + 1 < argc) {
      std::string l = argv[++i];
      xgpu::SetLook(l == "toon" ? 1 : l == "noir" ? 2 : l == "ww2" ? 3 : l == "vivid" ? 4 : 0);
    }
    else if (a == "--wind" && i + 1 < argc) g_wind_cli = float(atof(argv[++i])), xgpu::SetWind(g_wind_cli);  // gust metres (0 off)
    else if (a == "--grade" && i + 1 < argc) xgpu::SetGrade(float(atof(argv[++i])));  // 0 off, 1 default
    else if (a == "--blood") g_blood = true;
    else if (a == "--weather" && i + 1 < argc) g_weather = !strcmp(argv[++i], "rain");
    else if (a == "--time" && i + 1 < argc) {
      const char* t = argv[++i];
      if (!strcmp(t, "day") || !strcmp(t, "noon")) g_time_of_day = 12.0f;
      else if (!strcmp(t, "dawn") || !strcmp(t, "sunrise")) g_time_of_day = 6.5f;
      else if (!strcmp(t, "dusk") || !strcmp(t, "sunset")) g_time_of_day = 18.0f;
      else if (!strcmp(t, "night")) g_time_of_day = 23.0f;
      else if (const float h = float(atof(t)); std::isfinite(h)) g_time_of_day = std::clamp(h, 0.0f, 24.0f);
    }
    else if (a == "--vblank-hz" && i + 1 < argc) g_vblank_hz = std::max(1, atoi(argv[++i]));
    else if (a == "--max-fps" && i + 1 < argc) g_max_fps = uint32_t(std::max(0, atoi(argv[++i])));
    else if (a == "--tickrate" && i + 1 < argc) g_tick_rate = uint32_t(std::clamp(atoi(argv[++i]), 30, 120));
    else if (a == "--video-mode" && i + 1 < argc) {
      unsigned w = 0, h = 0;
      if (sscanf(argv[++i], "%ux%u", &w, &h) == 2 && w >= 320 && h >= 240) g_video_width = w, g_video_height = h;
    }
    else if (a == "--vsync") g_vsync = true;
    else if (a == "--gamertag" && i + 1 < argc) g_gamertag = std::string(argv[++i]).substr(0, 15);
    else if (a == "--dump-threads" && i + 1 < argc) {
      int sec = std::max(1, atoi(argv[++i]));
      std::thread([sec] {
        for (;;) {
          std::this_thread::sleep_for(std::chrono::seconds(sec));
          DumpGuestThreads();
        }
      }).detach();
    }
    else if (a == "--args" && i + 1 < argc) g_guest_args = argv[++i];
    else if (a == "--online-server" && i + 1 < argc) g_online_server = argv[++i];
    else if (a == "--lan-ip" && i + 1 < argc) inet_pton(AF_INET, argv[++i], &g_lan_ip);
    else if (a == "--host") g_lan_host = true;
    else if (a == "--bots" && i + 1 < argc) g_bot_count = std::clamp(atoi(argv[++i]), 0, 16);  // (botapi::kMaxBots)
    else if (a == "--host-map" && i + 1 < argc) g_host_map = argv[++i];
    // Hardcore (a host's or dedicated server's): no HUD or crosshair for its
    // players, soldier damage times --hardcore-damage (default 2; it implies --hardcore).
    else if (a == "--hardcore") g_hardcore = true;
    else if (a == "--hardcore-damage" && i + 1 < argc) {
      g_hardcore = true;
      const float d = float(atof(argv[++i]));
      if (std::isfinite(d)) g_hardcore_damage = std::clamp(d, 0.1f, 20.0f);  // (nan: the default)
    }
    else if (a == "--log-ui") g_log_ui = true;
    else if (a == "--log-settings" && i + 1 < argc) g_log_settings = argv[++i];
    else if (a == "--ui-call" && i + 1 < argc) g_ui_call = argv[++i];
    else if (a == "--mouse-sens" && i + 1 < argc) g_mouse_sensitivity = float(atof(argv[++i]));
    else if (a == "--invert-mouse") g_mouse_invert = true;
    else if (a == "--test-mouse" && i + 1 < argc) g_test_mouse_at = atof(argv[++i]);
    else if (a == "--worldrender" && i + 1 < argc) g_worldrender = argv[++i];
    else if (a == "--overgrowth" && i + 1 < argc) g_overgrowth = argv[++i];
    else if (a == "--emitter" && i + 1 < argc) g_emitter = argv[++i];
    else if (a == "--fov" && i + 1 < argc) g_fov = float(atof(argv[++i]));
    else if (a == "--aspect" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v == "bars" || v == "16:9") g_aspect_override = "0";
      else if (v == "stretch") g_aspect_override = "1";
      else if (v == "ultrawide" || v == "wide") g_aspect_override = "2";
      else RT_WARN("--aspect %s: unknown (16:9/bars, stretch, ultrawide/wide); ignored", v.c_str());
    } else if (a == "--wide-hud" && i + 1 < argc) {
      g_wide_hud_override = std::string(argv[++i]) == "centre" ? "0" : "1";
    }
    else if (a == "--lod" && i + 1 < argc) g_lod = float(atof(argv[++i]));
    else if (a == "--watch-write" && i + 1 < argc) {  // DEBUG: addr,size,seconds
      uint32_t addr = 0, size = 4;
      double at = 0;
      sscanf(argv[++i], "%x,%u,%lf", &addr, &size, &at);
      StartWriteWatch(addr, size, at);
    } else if (a == "--snap-mem" && i + 1 < argc) {  // DEBUG: "t1,t2,..." seconds
      std::string times = argv[++i];
      std::thread([times] {
        auto t0 = std::chrono::steady_clock::now();
        size_t p = 0;
        for (int n = 0; p < times.size(); ++n) {
          double t = atof(times.c_str() + p);
          p = times.find(',', p);
          p = p == std::string::npos ? times.size() : p + 1;
          std::this_thread::sleep_until(t0 + std::chrono::milliseconds(int64_t(t * 1000)));
          char name[64];
          snprintf(name, sizeof(name), "snap_%d.bin", n);
          SnapshotMemory(name);
          RT_INFO("snap-mem: %s at %.1f s", name, t);
        }
      }).detach();
    }
    else if (a == "--port-offset" && i + 1 < argc) g_port_offset = uint16_t(g_base_port_offset + atoi(argv[++i]));
    else if (a == "--audio-wav" && i + 1 < argc) g_audio_wav = argv[++i];
    else if (a == "--no-audio") g_no_audio = true;
    else if (a == "--textures" && i + 1 < argc) {
      size_t n = xe::gpu::texrep::SetDirectory(std::filesystem::absolute(argv[++i]));
      RT_INFO("textures: %zu replacements", n);
      if (n) texture_mb = 2048;  // 2x RGBA8 textures need far more than Xenia's 384 MB
    }
    else if (a == "--pbr") {  // [table], default: pbr_shaders.txt next to the exe
      std::filesystem::path table;
      if (i + 1 < argc && std::strncmp(argv[i + 1], "--", 2)) table = argv[++i];
      else {
#ifdef _WIN32
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        table = std::filesystem::path(exe).parent_path() / "pbr_shaders.txt";
#else
        table = std::filesystem::canonical("/proc/self/exe").parent_path() / "pbr_shaders.txt";
#endif
      }
      RT_INFO("pbr: %zu shaders", xe::gpu::pbr::Load(std::filesystem::absolute(table)));
    }
    else if (a == "--scene-fx") {  // [key=value,...]: volumetric sun light and haze
      const char* opts = i + 1 < argc && std::strncmp(argv[i + 1], "--", 2) ? argv[++i] : "";
      xe::gpu::scenefx::Configure(opts);
      RT_INFO("scene effects: on %s", opts);
    }
    else if (a == "--aniso" && i + 1 < argc) {  // 1, 2, 4, 8 or 16
      int x = atoi(argv[++i]), level = 1;  // Xenos AnisoFilter: 1 = 1:1 ... 5 = 16:1
      while (level < 5 && (1 << level) <= x) ++level;
      aniso = x <= 0 ? -1 : level;
    }
    else if (a == "--shadowmap" && i + 1 < argc) shadowmap = std::clamp(atoi(argv[++i]), 0, 1600);
    else if (a == "--shadow-distance" && i + 1 < argc) g_shadow_distance = float(atof(argv[++i]));
    else if (a == "--dump-shaders" && i + 1 < argc) shader_dump = argv[++i];
    else if (a == "--res-scale" && i + 1 < argc) res_scale = atoi(argv[++i]);
    else if (a == "--sharpen" && i + 1 < argc) {
      std::string e = argv[++i];
      present_effect = e == "auto" ? 5 : e == "dlss" ? 4 : e == "fsr3" ? 3 : e == "fsr" ? 2 : e == "cas" ? 1 : 0;
    }
    else if (a == "--window" && i + 1 < argc) sscanf(argv[++i], "%dx%d", &window_w, &window_h);
    else if (a == "--display" && i + 1 < argc) {
      fullscreen = std::string(argv[++i]) == "fullscreen";
      xgpu::SetFullscreen(fullscreen);
    }
    else if (a == "--fullscreen") xgpu::SetFullscreen(fullscreen = true);
    else if (a == "--upscale-quality" && i + 1 < argc) upscale_quality = argv[++i];
    else if (a == "--master" && i + 1 < argc) rt::lan::SetMaster(argv[++i]);  // "" for none
    else if (a == "--publish") rt::lan::SetPublish(true);  // a host: on the master server's list
    else if (a == "--frame-gen") xgpu::SetFrameGeneration(true), frame_gen = true;  // AMD FSR 3.1 frame generation (with FSR 3 / DLSS)
    else if (a == "--present-vsync") g_present_vsync = true;  // the swapchain waits for the refresh
    else if (a == "--trace-texture" && i + 1 < argc) xe::gpu::texrep::SetTrace(argv[++i]);
    else if (a == "--log-textures") xe::gpu::texrep::SetLogMisses(true);
    else if (a == "--hdr") hdr = true;
    else if (a == "--hdr-white" && i + 1 < argc) hdr_white = float(atof(argv[++i]));
    else if (a == "--hdr-peak" && i + 1 < argc) hdr_peak = float(atof(argv[++i]));
    // The bots' advisor (bot_llm.h): [the folder with bot_llm.ini | http://host:port], default llm.
    else if (a == "--bot-llm") bot_llm = i + 1 < argc && argv[i + 1][0] != '-' ? argv[++i] : "llm";
    // Training: a dedicated server nobody joins, 16 bots; --speed N: N times as fast.
    else if (a == "--train") g_training = true;
    else if (a == "--spectate") rt::spectate::g_flag = true;  // spectate.h: watch the match, no soldier of your own
    else if (a == "--replay" && i + 1 < argc) {  // replay.h (the path as UTF-8: argv is in the ANSI code page)
      std::string path = argv[++i];
#ifdef _WIN32
      int wn = MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, nullptr, 0);
      if (wn > 1) {
        std::wstring w(size_t(wn), L'\0');
        MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, w.data(), wn);
        int un = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (un > 1) {
          std::string u(size_t(un), '\0');
          WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, u.data(), un, nullptr, nullptr);
          u.resize(size_t(un) - 1);
          path = u;
        }
      }
#endif
      rt::replay::g_replay_file = path;
    }
    else if (a == "--train-minutes" && i + 1 < argc) train_minutes = std::max(0, atoi(argv[++i]));
    else if (a == "--speed" && i + 1 < argc) g_time_speed_target = std::clamp(atof(argv[++i]), 0.25, 10.0);
  }
  // Frame generation takes the scene's depth and motion vectors from the scene
  // effects: without them no frame is ever interpolated (the title then shows
  // as many frames shown as the game makes), so they are turned on with it.
  // The PC settings page's FRAME GENERATION row (pc_settings.ini; the launcher passes --frame-gen
  // itself) works at the next start too; the launcher's own choice wins over
  // the file, as in pcset::Load.
  if (!frame_gen && rt::pcset::SavedFrameGen()) {
    frame_gen = true;
    xgpu::SetFrameGeneration(true);
  }
  if (frame_gen && !xe::gpu::scenefx::Enabled()) {
    xe::gpu::scenefx::Configure("");
    RT_INFO("frame generation: scene effects turned on (it needs their depth and motion vectors)");
  }
  if (g_training) {
    g_dedicated = true, g_present = false, g_use_xenia_gpu = false, g_lan_host = true;
    if (!g_bot_count) g_bot_count = 16;
  }
  // --train-minutes N: the training ends after N minutes (real time): its
  // record written (botllm::FinishRun: the viewer), then the server exits.
  if (g_training && train_minutes)
    std::thread([train_minutes] {
      std::this_thread::sleep_for(std::chrono::minutes(train_minutes));
      botllm::FinishRun();
      botllm::StopServer();
      rt::knowledge::Save();  // (ExitProcess runs no atexit: the last minute's learning)
      RT_INFO("training: %d minutes are up", train_minutes);
      fflush(nullptr);
      ExitProcess(0);
    }).detach();
  if (!bot_llm.empty()) botllm::Configure(bot_llm);  // (after --port-offset)
  // --upscale-quality (with FSR 3, DLSS or AUTO): the resolution scale picked
  // for the output height, the one whose upscale is nearest the mode's
  // (QUALITY 1.5x, BALANCED 1.7x, PERFORMANCE 2x; never below 1x).
  if (present_effect >= 3 && present_effect <= 5 &&
      (upscale_quality == "quality" || upscale_quality == "balanced" || upscale_quality == "performance")) {
#ifdef _WIN32
    int out_h = fullscreen ? GetSystemMetrics(SM_CYSCREEN) : (window_h > 0 ? window_h : 1080);
#else
    int out_h = window_h > 0 ? window_h : 1080;  // (Linux: the desktop's height isn't known yet)
#endif
    double target = upscale_quality == "quality" ? 1.5 : upscale_quality == "balanced" ? 1.7 : 2.0;
    int best = 1;
    double best_error = 1e9;
    for (int r = 1; r <= 3; ++r) {
      double ratio = double(out_h) / (720.0 * r);
      if (ratio < 0.999) break;
      double error = std::abs(ratio - target);
      if (error <= best_error + 1e-6) best = r, best_error = error;  // a tie: the sharper (higher) scale
    }
    RT_INFO("upscaling: %s for %d lines: resolution scale %dx (upscale %.2fx)", upscale_quality.c_str(), out_h,
            best, double(out_h) / (720.0 * best));
    res_scale = best;
  }
  xgpu::SetHdr(hdr, hdr_white, hdr_peak);
  xgpu::SetOptions(aniso, texture_mb, shader_dump.c_str());
  if (shadowmap) shadowmap = std::max(80, shadowmap / 80 * 80);  // whole EDRAM tiles
  xgpu::SetDisplayOptions(res_scale, present_effect, window_w, window_h, shadowmap ? shadowmap : 1024);
  g_shadow_size = uint32_t(shadowmap);
  g_auto_start = g_dedicated;
#ifndef _WIN32
  // Linux / macOS: ports under 1024 (the game's server on UDP 1003, the
  // guest's 1000-1018) need root or CAP_NET_BIND_SERVICE, and the game crashes
  // when every bind fails. Without them (and no --port-offset given), move all
  // the ports up by 2000 as --port-offset does: hosting is on UDP 3003
  // (Bad Company 3503), which the server browsers and the master server show.
  if (g_port_offset == g_base_port_offset) {
    const uint16_t want = uint16_t(1003 + g_port_offset);
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
      sockaddr_in a{};
      a.sin_family = AF_INET, a.sin_port = htons(want), a.sin_addr.s_addr = htonl(INADDR_ANY);
      if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 && errno == EACCES) {
        g_port_offset = uint16_t(g_port_offset + 2000);
        RT_WARN("net: UDP %u needs root here (ports under 1024 are privileged); using port offset %u, so the "
                "game's server is on UDP %u. To keep the usual ports: sudo setcap cap_net_bind_service=+ep <exe>, "
                "or sysctl net.ipv4.ip_unprivileged_port_start=1000",
                want, g_port_offset, 1003 + g_port_offset);
      }
      close(s);
    }
  }
#endif
  if (!join_address.empty() &&
      !rt::lan::PrepareJoin(join_address, g_host_map.empty() ? "Wake_island_s" : g_host_map, rt::g_join_password))
    RT_WARN("--join: %s", join_address.c_str());
  // A run of tools/make_navs.py (reading the level's collision): in nobody's server browser either.
  const bool nav_run = getenv("BF_MAKE_NAVS_CHILD") != nullptr;
  if (g_dedicated) {
    if (g_host_map.empty()) g_host_map = g_map_rotation.empty() ? "Wake_island_s" : g_map_rotation[0];
    if (g_gamertag.empty() || g_gamertag == "Player") g_gamertag = "Dedicated";
    if (!g_training && !nav_run) rt::lan::StartBeacon();  // (training: in nobody's server browser)
    RT_INFO("dedicated server '%s': hosting %s on UDP %d (browsers: UDP 19430)%s", g_gamertag.c_str(),
            g_host_map.c_str(), 1003 + g_port_offset, g_bot_count ? ", with bots" : "");
  }
  if (g_lan_host && join_address.empty() && !g_training && !nav_run) rt::lan::StartBeacon();  // --host: shown in server browsers
  if (!join_address.empty()) g_hardcore = false;  // (a joiner plays by the host's: lan.cpp asks it)
  else if (g_hardcore && !g_hardcore_supported) {
    g_hardcore = false;
    RT_WARN("hardcore: not in this game yet, ignored");
  } else if (g_hardcore) {
    g_hardcore_hud = true;
    RT_INFO("hardcore: no HUD or crosshair, soldier damage x%.2f", g_hardcore_damage);
  }
  // --publish: on the master server's list once the level runs.
  rt::admin::Start();  // chat on T (fps_overlay.cpp); a dedicated server's console too
  if ((g_dedicated || g_lan_host) && join_address.empty() && !g_training && !nav_run) rt::lan::StartPublishing();
  // A dedicated server plays no sound: the game's sound system off (its mixer
  // still runs, silent). At --speed the sound kept real time and crashed.
  if (g_dedicated && g_guest_args.find("IsSoundEnabled") == std::string::npos)
    g_guest_args += std::string(g_guest_args.empty() ? "" : " ") + "-Client.IsSoundEnabled false";
  if (shadowmap && g_guest_args.find("Shadowmap") == std::string::npos)
    g_guest_args = "-WorldRender.ShadowmapWidth " + std::to_string(shadowmap) + " -WorldRender.ShadowmapHeight " +
                   std::to_string(shadowmap) + (g_guest_args.empty() ? "" : " ") + g_guest_args;
  g_game_root = std::filesystem::absolute(g_game_root);
  g_user_root = std::filesystem::absolute(g_user_root);
  std::filesystem::create_directories(g_user_root);
  // Match replays (replay.h): a game that hosts records its matches (a server's
  // soldiers are only there when hosting); --replay plays one back instead.
  if (!rt::replay::g_replay_file.empty()) rt::replay::StartViewer();
  else if (!g_training) rt::replay::StartRecorder();
  rt::spectate::Start();  // F4, --spectate, the death follow (spectate.h)
  rt::pcset::Load();  // pc_settings.cpp: the PC settings page's saved choices
#ifdef _WIN32
  AddVectoredExceptionHandler(1, GuestFaultReporter);
#else
  struct sigaction sa{};
  sa.sa_sigaction = GuestFaultSignal;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);  // a closed socket must not end the server
#endif

  if (!MemoryInit()) Fatal("could not reserve the 4 GB guest address space");
  RT_INFO("guest memory at %p, game root %s", g_base, g_game_root.string().c_str());
  RT_INFO("host timebase %.1f MHz", HostTicksPerSecond() / 1e6);
  if (g_time_speed_target != 1.0) RT_INFO("game speed %.2fx once a level has loaded", g_time_speed_target);
  if (g_training) RT_INFO("training: %d bots, nobody joins", g_bot_count);
  if (!LoadExecutable(g_game_root / "default.xex")) Fatal("could not load default.xex");
  timeBeginPeriod(1);  // 1 ms sleeps and timers, as on the console
  InstallPcUi();
  StartKernelServices();
  RunMainThread();
}
