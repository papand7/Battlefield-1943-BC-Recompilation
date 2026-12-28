// Kernel-side declarations shared between runtime files: loaded module info,
// guest threads, dispatcher objects and the handle table.
#pragma once
#include "guest.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <vector>

namespace rt {

// ---- loaded executable -------------------------------------------------------
struct ModuleInfo {
  uint32_t entry = 0;
  uint32_t stack_size = 0x40000;
  uint32_t tls_slot_count = 64;
  uint32_t tls_raw_address = 0;   // template for static (__declspec(thread)) data
  uint32_t tls_data_size = 0;
  uint32_t tls_raw_size = 0;
  uint32_t xex_header = 0;        // guest copy of the XEX header
  uint32_t ldr_entry = 0;         // fake LDR_DATA_TABLE_ENTRY (module handle)
};
extern ModuleInfo g_module;
extern std::filesystem::path g_game_root;   // game:\ and d:\ map here
extern std::filesystem::path g_user_root;   // cache:\, writable devices
// XamContentCreateEx: "<root>:\..." maps onto host until unmounted.
void MountContentRoot(const std::string& root, const std::filesystem::path& host);
bool UnmountContentRoot(const std::string& root);

bool LoadExecutable(const std::filesystem::path& xex);
// Called by the loader for every data import; returns the guest address the
// import slot should point at.
uint32_t ResolveVariableImport(const char* module, const char* name, uint32_t ordinal);

// ---- dispatcher objects (live in guest memory) ---------------------------------
// X_DISPATCHER_HEADER: u8 type, u8 absolute, u8 size, u8 inserted,
// be32 signal_state, be32 wait_list[2]. Waits read and update signal_state.
enum : uint8_t {
  kNotificationEvent = 0, kSynchronizationEvent = 1, kMutant = 2, kProcess = 3,
  kQueue = 4, kSemaphore = 5, kThread = 6, kNotificationTimer = 8,
  kSynchronizationTimer = 9,
};
void SignalObject(uint32_t object);   // wake waiters after changing signal_state
uint32_t SetEvent(uint32_t event);    // returns previous state
uint32_t ResetEvent(uint32_t event);
uint32_t PulseEvent(uint32_t event);
// timeout_ptr: guest LARGE_INTEGER* (100 ns units, negative = relative), 0 = infinite.
uint32_t WaitMultiple(const uint32_t* objects, uint32_t count, bool wait_all, uint32_t timeout_ptr,
                      bool alertable);
uint32_t ReleaseSemaphore(uint32_t sem, int32_t increment, int32_t adjustment);
uint32_t ReleaseMutant(uint32_t mutant, bool abandon, bool wait);
void InitDispatcherHeader(uint32_t object, uint8_t type, int32_t signal_state);

// ---- handle table ---------------------------------------------------------------
struct HostObject {
  virtual ~HostObject() = default;
};
// A handle refers to a guest object (dispatcher header or other block) and
// optionally carries a host-side object (files, threads).
uint32_t CreateHandle(uint32_t guest_object, std::shared_ptr<HostObject> host = nullptr);
bool CloseHandle(uint32_t handle);
uint32_t DuplicateHandle(uint32_t handle);
uint32_t HandleToObject(uint32_t handle);  // 0 if invalid
std::shared_ptr<HostObject> HandleToHost(uint32_t handle);
constexpr uint32_t kCurrentProcess = 0xFFFFFFFF;
constexpr uint32_t kCurrentThread = 0xFFFFFFFE;

// ---- guest threads ----------------------------------------------------------------
struct GuestThread;
GuestThread* CurrentThread();
PPCContext* CurrentContext();  // null on non-guest threads
uint32_t CurrentKThread();      // guest address of the current X_KTHREAD
uint32_t CurrentThreadId();
// Creates a guest thread. start/param as in ExCreateThread (xapi_startup may be 0).
// Returns the thread handle; *thread_id gets the id.
uint32_t CreateGuestThread(uint32_t stack_size, uint32_t xapi_startup, uint32_t start,
                           uint32_t param, bool suspended, uint32_t* thread_id,
                           const char* name = nullptr);
// Runs the module entry on the calling host thread (never returns normally).
[[noreturn]] void RunMainThread();
// Gives the calling host thread a guest identity (PCR, stack, KTHREAD) so it can
// call guest code, e.g. the vsync interrupt thread.
PPCContext& AdoptHostThread(const char* name, uint32_t stack_size);

void StartKernelServices();  // timestamp bundle, timers

// GPU: Xenia's Vulkan command processor (default) or the counting-only one.
extern bool g_use_xenia_gpu;
extern bool g_present;  // open a window and show frames
extern uint32_t g_capture_seconds;
extern uint32_t g_look_showcase;  // seconds: then one capture per look (look_<name>.png)
extern uint32_t g_capture_burst;  // seconds: then 8 frames back to back (burst_N.png)
extern bool g_blood;
// Host/server weather (0 clear, 1 rain) and time of day (hours, 12 noon), synced to joiners.
extern int g_weather;
// admin.cpp: this game hosts (its chat commands change weather, time, name).
extern std::atomic<bool> g_admin_host;
extern float g_time_of_day;              // --blood: blood on soldiers hit, gibs on big kills
void DumpGuestThreads();  // --dump-threads <seconds>
void GovernorFrame();  // pc_settings.cpp: ADAPTIVE QUALITY, once per frame
extern uint32_t g_max_fps;   // --max-fps: replaces Game.MaxFps (0 = no limit)
extern uint32_t g_tick_rate; // --tickrate: the server's simulation rate (30 or 60)
extern uint32_t g_video_width, g_video_height;  // --video-mode: the display mode the game is told about
extern bool g_vsync;         // --vsync: keep the game's vblank-paced presents
extern uint32_t g_vblank_hz;  // --vblank-hz: guest vsync rate (the game presents every 2nd vblank)
extern std::string g_gamertag;       // --gamertag: profile name (default "Player")
extern float g_mouse_sensitivity;  // --mouse-sens (1 = default)
extern bool g_mouse_invert;        // --invert-mouse
extern float g_aim_mouse_sensitivity;    // PC settings: times the mouse sensitivity while aiming
extern std::atomic<bool> g_aiming;        // game_patches.cpp: the infantry camera zoomed in (sights)
extern std::atomic<float> g_fov_now_deg, g_fov_own_deg;  // the view now and unzoomed (aim sensitivity)
extern float g_plane_mouse_sensitivity;  // PC settings: mouse in planes (1 = default)
extern bool g_keyboard_with_pad;         // PC settings: KEYBOARD WITH A CONTROLLER (off: keyboard and mouse ignored while a pad is connected)
extern int g_prompt_style;               // PC settings: button prompts (0 auto, 1 keys, 2 Xbox 360, 3 Xbox Series, 4 PS3, 5 PS5, 6 Steam Deck)
extern bool g_present_vsync;              // --present-vsync (or the VSYNC setting)
extern int g_fps_overlay;                // PC settings / F2: 0 off, 1 FPS, 2 FULL (fps_overlay.cpp)
void FrameSwapped();                      // fps_overlay.cpp: a frame shown (VdSwap)
extern std::atomic<uint64_t> g_frame_count;  // frames shown so far (fps_overlay.cpp)
extern bool g_skip_intro;                 // PC settings: the startup logos and cards fast-forwarded
extern std::atomic<int> g_disconnect_reason;  // the last closed connection's reason (-1 none; 4 kicked)
extern std::atomic<int64_t> g_disconnect_ms;  // when (steady clock, ms; game_patches.cpp)
extern std::atomic<int64_t> g_press_a_until;  // A held until then (steady clock, ms): a game dialog dismissed
extern bool g_smooth_players;            // PC settings: other players drawn between their updates
extern float g_camera_shake;              // PC settings: the camera's shake from hits and blasts (1 = the game's, 0 none)
extern bool g_motion_blur;                // PC settings: the game's screen blur (explosions, low health)
extern bool g_aim_toggle;                 // PC settings: aim (zoom) switches on and off with a press
extern bool g_sprint_toggle;              // PC settings: sprint likewise
extern uint32_t g_background_fps;         // PC settings: frame cap while the window is not in front (0: none)
extern bool g_background_mute;            // PC settings: no sound while the window is not in front
extern std::atomic<bool> g_window_focused;  // the game window is in front (pc_settings.cpp)
extern float g_master_volume, g_music_volume, g_voice_volume;  // PC settings, 0...1
// Run on the audio thread before each mixer pass, with its guest context
// (bf1943's game_patches.cpp: the game's own music and voice volumes).
extern void (*g_audio_tick)(PPCContext& ctx);
// Vehicle guns and turrets aimed by the mouse (game_patches.cpp): the mouse's
// counts since the last take (raw: x right, y down) and seconds since it last
// moved; false when the mouse doesn't look (menus, Alt, another window).
bool TakeVehicleMouse(double& dx, double& dy, double& idle);
// The right stick the turret aiming wants (-1...1 as the game reads it), or
// false (game_patches.cpp sets it; null in Bad Company).
extern bool (*g_vehicle_mouse_stick)(float* x, float* y);
// PC settings rows this game has no use for (pc_settings.cpp hides them;
// null: every row). Bad Company sets it (bfbc1_game.cpp).
extern bool (*g_setting_hidden)(const char* key);
// A key binding row's name in this game (pc_settings.h Action), or null for
// the shared one. Bad Company sets it (bfbc1_game.cpp).
extern const wchar_t* (*g_action_name)(int action);
extern bool g_plane_mouse_invert;        // PC settings: mouse forward pulls up in planes
// The local player's vehicle (bots.cpp; none in games without the probe).
enum LocalVehicleKind { kOnFoot = 0, kDriving = 1, kFlying = 2, kGunner = 3 };
int LocalVehicle();
// The pad button that switches a vehicle's camera between first and third
// person in this game's vehicle input layouts (bots.cpp, bfbc1_game.cpp): the
// crouch keys give it in a vehicle (xam.cpp).
uint16_t VehicleCameraButton();
// Mouse aim (xam.cpp, turned into the aim by game_patches.cpp): the mouse's
// counts, given to the local soldier's aim update; dropped when the look stops
// (menus, Alt, a vehicle).
void AimMouseAdd(long dx, long dy);
void AimMouseReset();
bool AimMouseTake(double& dx, double& dy, bool& stale);
void AimMouseSeen();
bool AimMouseOwnsLook();
// Set by a game whose mouse pitch on foot goes through the right stick's up/down
// read (xam.cpp MouseLookAxis) instead of its aim record (Bad Company's setter
// hook, bc_bots.cpp): the aim keeps the mouse's turn only.
extern bool g_mouse_pitch_by_stick;
extern bool g_mouse_direct_aim;
// Set by a game whose scene effects cannot supply the world's sun shadows (Bad
// Company: the ray tracer uses BF1943's shader patterns): the effects keep the
// game's own shadow map (pc_settings.cpp: own_shadows=0, no ray tracer).
extern bool g_scene_fx_own_shadows;
// The thread the client's timers were made on (game_patches.cpp): the local
// player's simulation runs there; the server's runs on its own thread.
uint32_t ClientThreadId();
bool SimulatedKeyDown(int vk);  // xam.cpp: a key held by BF_TEST_KEY (tests)
// The PC main and pause menus replace the game's (game_patches.cpp; false in
// games without them), and the game's dialogs up now (-1 before it said).
bool CustomMenus();
// This game's own PC wording (pc_ui.cpp's PatchPcText): console text, PC text,
// ..., ending with null (game_patches.cpp, bfbc1_game.cpp).
extern const char* const g_game_pc_text[];
// --blood (gpu.cpp): a game's soldier objects. The health float is at +0x3C,
// after its health part's vtable at +0x34 (00011100 at +0x2C, the part's
// vtable - 0xC at +0x40). feet: their position (x, y up, z); the last hit's
// and the killing blow's impulse (0: not known).
struct SoldierLayout {
  uint32_t vtable, part, feet, hit_impulse, death_impulse;
};
extern const SoldierLayout g_blood_server, g_blood_client;  // game_patches.cpp, bfbc1_game.cpp
// --dedicated: a console server (no window, GPU or menus) that hosts
// g_host_map, then each map of --maps in turn when a round ends.
extern bool g_dedicated;
// --train: a server only its own bots play on (nobody joins, 16 bots), asking
// the bots' advisor (bot_llm.h) about medium situations too.
extern bool g_training;
// The guest's time runs this many times as fast (1: real time). --speed sets
// g_time_speed_target: reached once a level has loaded, 1x again while the
// next one loads (bots' connections, with no traffic, would time out during
// a load, which the game doesn't get over). SetTimeSpeed (guest.h) changes it.
extern double g_time_speed, g_time_speed_target;
extern std::atomic<int64_t> g_level_open_ms, g_file_open_ms;  // files.cpp: when (steady clock ms)
uint64_t GuestFileTime();     // the guest's system time (FILETIME), at --speed
uint64_t GuestTickCount64();  // milliseconds at --speed (the bots' clock)
extern bool g_auto_start;  // main.cpp: dedicated server: Start, dialogs and loading screen pressed by xam.cpp
extern std::vector<std::string> g_map_rotation;
int GameDialogs();
extern double g_test_mouse_at;     // --test-mouse <s>
// Mouse look for this poll, in right-stick units (1 = full deflection, may exceed 1).
float MouseLookAxis(int axis);
void InstallPcUi();                // pc_ui.cpp: PC key icons in the UI atlases
void PollPcUi();                   // pc_ui.cpp: the icons drawn again when the prompts or bindings change (input polls)
void PatchPcText(uint8_t* data, size_t size);  // pc_ui.cpp: PC wording in the string tables
extern int g_bot_count;              // --bots N: extra clients that join the --host game
void StartBotDirector();               // bots.cpp: the bot players' AI (bot_players.cpp starts it)
extern bool g_lan_host;            // --host: local game over real UDP (LAN server)
extern std::string g_host_map;     // --host-map: level hosted from the main menu
extern uint32_t g_join_address;    // lan.cpp: the joined host (network order, 0 none)
extern uint16_t g_join_port;       // lan.cpp: the joined host's server port (network order)
// Hardcore mode (lan.cpp; --hardcore, HOST GAME, the server window). A server
// setting: g_hardcore on the host or dedicated server, its soldier damage times
// g_hardcore_damage (bot_players.cpp's damage hook). Its players play without
// the HUD and crosshair: g_hardcore_hud, the host's own and, on a joining PC,
// learned from the host's beacon answer (lan.cpp) before its level loads.
// g_hardcore_supported: this game applies it (bf1943's game_patches.cpp).
extern bool g_hardcore;
extern float g_hardcore_damage;
extern std::atomic<bool> g_hardcore_hud;
extern bool g_hardcore_supported;
// xam.cpp: the scoreboard key (Back / Tab) is held: the scoreboard is up.
extern std::atomic<bool> g_scoreboard_open;
extern std::string g_server_password;  // --password: a hosted game only lets in those who know it
extern std::string g_join_password;    // --join-password: the password of the game joined
extern std::string g_server_name;      // --servername: the name browsers show (empty: the player name)
void RequestHost();                // game_patches.cpp: host g_host_map from the main loop
extern bool g_log_ui;              // --log-ui: log menu callbacks (name and argument)
extern std::string g_log_settings; // --log-settings A.B,C.D: log these engine settings
extern std::string g_ui_call;      // --ui-call name:args: menu callback fired after the title (testing)
extern uint32_t g_shadow_size;           // --shadowmap (0 = the game's 1024)
extern float g_shadow_distance;          // --shadow-distance (default 300; 0 = the game's 100 m)
extern float g_shadow_distance_override; // SHADOW DISTANCE setting (pc_settings.cpp): metres, 0 = ORIGINAL (the preset/game distance)
extern float g_lod;                      // --lod N: N times the vegetation detail (default 4, 1 = the game's)
extern std::string g_overgrowth;         // --overgrowth "Field=value,..." (all OvergrowthSettings copies)
extern float g_wind_cli;                 // --wind: plant gust metres (-1: the PLANT WIND setting)
// --aspect bars|stretch|ultrawide, --wide-hud edges|centre: ASPECT RATIO and
// ULTRAWIDE HUD as "0"/"1"/"2" and "1"/"0" (empty: the PC settings').
extern std::string g_aspect_override, g_wide_hud_override;
extern float g_fov;                      // --fov: horizontal degrees at 16:9 (0: the game's 85.6)
extern std::string g_emitter;            // --emitter "Field=value,..." (EmitterSystemSettings)
void ApplyEmitterNow();                   // g_emitter to the EmitterSystemSettings now (a setting changed)
// FILM GRAIN (pc_settings.cpp; true: the game's own grain). Bad Company sets
// g_apply_film_grain (bfbc1_game.cpp: GlobalPostProcessSettings.FilmGrainEnable
// now); the row is shown only in a game that sets it.
extern bool g_film_grain;
extern void (*g_apply_film_grain)();
extern std::string g_worldrender;         // --worldrender "Field=value,..." (all WorldRender copies)
void ApplyShadowSettings();               // game_patches.cpp: to every WorldRender copy
extern std::atomic<bool> g_in_menus;     // files.cpp: front-end menus (not in a level)
extern std::atomic<bool> g_level_menu;   // game_patches.cpp: a menu over a level (Esc, spawn screen)
extern std::atomic<bool> g_online_ready;  // net.cpp: the Theater login has answered
extern std::string g_guest_args;     // --args: the game's own command line (ExLoadedCommandLine)
extern std::string g_online_server;  // --online-server: EA host names (*.ea.com) resolve here
extern bool g_report_live;          // xam.cpp: report the profile signed in to LIVE without --online-server
extern uint32_t g_lan_ip;            // --lan-ip: address in our XNADDR (network order)
void RegisterHostedGame(uint16_t port, const std::string& map);  // net.cpp: list on Arcadia
extern uint16_t g_port_offset;       // --port-offset: added to bound ports
extern uint16_t g_base_port_offset;  // the game's own offset (Bad Company 500), where --port-offset 0 starts
extern std::atomic<uint64_t> g_last_accept_ms;  // xam.cpp: when A (Enter, a click) was last held, steady_clock ms
extern bool g_no_audio;         // --no-audio (and the Linux server): no XMA, no output
extern std::string g_audio_wav;  // --audio-wav: also write the mixed output (front L/R) here

// Virtual pad button presses at fixed times since start (--press), for tests.
struct ScriptedPress {
  double at_seconds;
  uint16_t buttons;  // XINPUT_GAMEPAD_* bits
  double hold_seconds = 0.15;
  int axis = -1;     // or a stick/trigger: 0 lx, 1 ly, 2 rx, 3 ry, 4 lt, 5 rt
  int direction = 0; // +1 / -1 (full deflection)
};
extern std::vector<ScriptedPress> g_scripted_presses;  // save frames/frame_NNN.png this often (0 = off)
extern std::atomic<bool> g_title_passed;      // xam.cpp: Start taken at the title screen (profile read)
extern std::atomic<int64_t> g_pad_t0_ns;  // xam.cpp: time of the first pad read (ns, steady clock)
extern std::atomic<bool> g_level_files;     // files.cpp: a level's file opened (since StartingGame)
extern std::atomic<bool> g_mainmenu_open;    // files.cpp: the main menu file has been opened
extern std::atomic<uint16_t> g_auto_buttons;  // xam.cpp: buttons held by automation, added to pad 0

}  // namespace rt
