// tiramisu/tests/test_tfx_hotkey.cpp
// Offline gate for the TFX hotkeys: F6 (toggle), Shift+F6 (cycle the upscale
// mode), F7 (cycle frame generation).
//
// The CoreWindow / GameInput delivery itself cannot run on Linux and is not
// faked here — it is covered by the press-edge state machine (the exact
// decision handle_host_cursor_key makes, in tfx_hotkey.h), the settings
// writes those actions perform, and the live console check. What this file
// proves:
//   * F6 press toggles on -> off -> on, and every accepted press lands in
//     settings.ini
//   * an auto-repeat, and a second press inside 120 ms, is one press; the
//     press 120 ms after the accepted edge fires
//   * Shift+F6 cycles auto -> fsr1 -> integer -> rcas -> auto, and an unknown
//     mode is rejected back to auto
//   * F7 cycles off -> auto -> on -> off
//   * F6 answers the same with a guest running and without one
//   * a failed persist is reported and never costs the live value
#include "../src/host/settings.h"
#include "../src/host/tfx_hotkey.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static int g_pass = 0, g_fail = 0;

#define CHECK(cond, msg)                                            \
  do {                                                              \
    if (cond) {                                                     \
      ++g_pass;                                                     \
      printf("  ok: %s\n", (msg));                                  \
    } else {                                                        \
      ++g_fail;                                                     \
      printf("  FAIL: %s (line %d)\n", (msg), __LINE__);            \
    }                                                               \
  } while (0)

static std::string read_file(const std::string& p) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return {};
  char buf[8192];
  size_t n = fread(buf, 1, sizeof(buf), f);
  fclose(f);
  return std::string(buf, n);
}

// One key's press latch + edge timestamp: the pair handle_host_cursor_key
// keeps as g_f6_down / g_f6_edge_ms (the F8/F9 shape), driven here through
// the real decision code rather than a copy of it.
struct hotkey_key {
  std::atomic<bool> down{false};
  std::atomic<unsigned long long> edge_ms{0};
};

static longan::tfx_hotkey_action key_event(hotkey_key& k, unsigned vk, bool down,
                                           unsigned long long now_ms,
                                           bool shift_held = false,
                                           bool guest_running = false) {
  return longan::tfx_hotkey_decide(
      k.down, k.edge_ms, {vk, down, now_ms, shift_held, guest_running});
}

// A press/release table, driven twice: once with no guest up, once with one
// up. F5 and F9 are gated on g_guest_running inside handle_host_cursor_key;
// the TFX pair must answer identically either way.
struct key_step {
  unsigned vk;
  bool down;
  unsigned long long now_ms;
  bool shift_held;
};

static std::vector<longan::tfx_hotkey_action> run_table(
    const std::vector<key_step>& table, bool guest_running) {
  hotkey_key f6, f7;
  std::vector<longan::tfx_hotkey_action> out;
  out.reserve(table.size());
  for (const auto& s : table) {
    hotkey_key& k = (s.vk == longan::k_tfx_hotkey_f6_vk) ? f6 : f7;
    out.push_back(
        key_event(k, s.vk, s.down, s.now_ms, s.shift_held, guest_running));
  }
  return out;
}

static std::string g_sink_message;
static void sink_capture(const char* message) { g_sink_message = message; }

int main() {
  printf("=== TFX hotkeys: F6 / Shift+F6 / F7 ===\n");

  // ---- 1. the press edge and the 120 ms debounce ----
  printf("-- press edge / debounce --\n");
  {
    hotkey_key f6;
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 1000) ==
              longan::tfx_hotkey_action::toggle,
          "the first F6 press fires");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 1005) ==
              longan::tfx_hotkey_action::none,
          "an auto-repeat while the key is still down is the same press");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 1006) ==
              longan::tfx_hotkey_action::none,
          "the release never fires");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 1010) ==
              longan::tfx_hotkey_action::none,
          "a re-press 10 ms after the edge is ignored (debounce)");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 1011) ==
              longan::tfx_hotkey_action::none,
          "the release of a debounced press clears the latch");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 1119) ==
              longan::tfx_hotkey_action::none,
          "119 ms after the accepted edge is still inside the window");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 1120) ==
              longan::tfx_hotkey_action::none,
          "the release after a rejected press clears the latch");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 1120) ==
              longan::tfx_hotkey_action::toggle,
          "120 ms after the accepted edge the press fires again");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 1121) ==
              longan::tfx_hotkey_action::none,
          "release after the second accepted edge");
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 1219) ==
              longan::tfx_hotkey_action::none,
          "the accepted edge restarts the window (99 ms later)");
  }

  // ---- 2. which action a press means ----
  printf("-- action mapping / guest independence --\n");
  {
    hotkey_key f6;
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 2000, true) ==
              longan::tfx_hotkey_action::cycle_mode,
          "Shift+F6 cycles the mode");
    key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 2001, true);

    hotkey_key plain;
    CHECK(key_event(plain, longan::k_tfx_hotkey_f6_vk, true, 2000) ==
              longan::tfx_hotkey_action::toggle,
          "plain F6 toggles, it never walks the mode cycle");
    key_event(plain, longan::k_tfx_hotkey_f6_vk, false, 2001);

    hotkey_key f7;
    CHECK(key_event(f7, longan::k_tfx_hotkey_f7_vk, true, 2000) ==
              longan::tfx_hotkey_action::cycle_frame_gen,
          "F7 cycles frame generation");
    key_event(f7, longan::k_tfx_hotkey_f7_vk, false, 2001);

    hotkey_key other;
    CHECK(key_event(other, 0x74 /*VK_F5*/, true, 2000) ==
              longan::tfx_hotkey_action::none,
          "keys outside F6/F7 are not this state machine's business");

    const std::vector<key_step> table = {
        {longan::k_tfx_hotkey_f6_vk, true, 3000, false},
        {longan::k_tfx_hotkey_f6_vk, false, 3001, false},
        {longan::k_tfx_hotkey_f6_vk, true, 3010, false},   // inside the window
        {longan::k_tfx_hotkey_f6_vk, false, 3011, false},
        {longan::k_tfx_hotkey_f6_vk, true, 3130, false},   // 130 ms later
        {longan::k_tfx_hotkey_f6_vk, false, 3131, false},
        {longan::k_tfx_hotkey_f7_vk, true, 4000, false},
        {longan::k_tfx_hotkey_f7_vk, false, 4001, false},
        {longan::k_tfx_hotkey_f6_vk, true, 5000, true},    // Shift held
        {longan::k_tfx_hotkey_f6_vk, false, 5001, true},
        {longan::k_tfx_hotkey_f7_vk, true, 6000, false},
        {longan::k_tfx_hotkey_f7_vk, false, 6001, false},
    };
    const std::vector<longan::tfx_hotkey_action> expected = {
        longan::tfx_hotkey_action::toggle,            // F6 @3000
        longan::tfx_hotkey_action::none,              // release
        longan::tfx_hotkey_action::none,              // F6 @3010, debounced
        longan::tfx_hotkey_action::none,              // release
        longan::tfx_hotkey_action::toggle,            // F6 @3130
        longan::tfx_hotkey_action::none,              // release
        longan::tfx_hotkey_action::cycle_frame_gen,   // F7 @4000
        longan::tfx_hotkey_action::none,              // release
        longan::tfx_hotkey_action::cycle_mode,        // Shift+F6 @5000
        longan::tfx_hotkey_action::none,              // release
        longan::tfx_hotkey_action::cycle_frame_gen,   // F7 @6000
        longan::tfx_hotkey_action::none,              // release
    };
    const auto idle = run_table(table, false);
    const auto guest = run_table(table, true);
    CHECK(idle == expected, "the press table does what F6 / Shift+F6 / F7 promise");
    CHECK(guest == expected, "the same presses do the same with a guest running");
    CHECK(idle == guest,
          "F6/F7 do not require a guest running (no g_guest_running gate)");
  }

  // ---- 3. the settings those actions call ----
  printf("-- settings cycles / persist --\n");
#ifdef _WIN32
  char tmpdir[MAX_PATH];
  GetTempPathA(MAX_PATH, tmpdir);
  const std::string root = std::string(tmpdir) + "trt_tfx_hotkey_test";
  _mkdir(root.c_str());
#else
  const std::string root = "/tmp/opencode/trt_tfx_hotkey_test";
  mkdir(root.c_str(), 0755);
#endif
  longan::settings_load(root);  // points the persist at this LocalState
  const longan::host_settings fresh{};
  longan::settings_store(fresh, root);  // every knob at its shipped default

  CHECK(longan::trt_settings_cycle_tfx_mode() == "fsr1", "auto -> fsr1");
  CHECK(longan::trt_settings_cycle_tfx_mode() == "integer", "fsr1 -> integer");
  CHECK(longan::trt_settings_cycle_tfx_mode() == "rcas", "integer -> rcas");
  CHECK(longan::trt_settings_cycle_tfx_mode() == "auto", "rcas -> auto");
  CHECK(longan::trt_settings_cycle_tfx_mode() == "fsr1", "the mode cycle repeats");
  CHECK(longan::trt_settings_tfx_mode() == "fsr1", "the live mode follows the cycle");
  CHECK(read_file(root + "/settings.ini").find("tfx_mode=fsr1") !=
            std::string::npos,
        "the cycled mode is written to settings.ini");

  CHECK(longan::tfx_next_mode("auto") == "fsr1", "the pure order starts auto -> fsr1");
  CHECK(longan::tfx_next_mode("rcas") == "auto", "the pure order wraps rcas -> auto");
  CHECK(longan::tfx_next_mode("dlss") == "auto",
        "an unknown mode is rejected back to auto, never walked forward");
  CHECK(longan::tfx_next_mode("") == "auto", "an empty mode falls back to auto");

  CHECK(longan::trt_settings_cycle_tfx_frame_gen() == "auto", "off -> auto");
  CHECK(longan::trt_settings_cycle_tfx_frame_gen() == "on", "auto -> on");
  CHECK(longan::trt_settings_cycle_tfx_frame_gen() == "off", "on -> off");
  CHECK(longan::trt_settings_cycle_tfx_frame_gen() == "auto", "the frame-gen cycle repeats");
  CHECK(longan::trt_settings_tfx_frame_gen() == "auto",
        "the live frame-gen setting follows the cycle");
  CHECK(read_file(root + "/settings.ini").find("tfx_frame_gen=auto") !=
            std::string::npos,
        "the cycled frame-gen value is written to settings.ini");
  CHECK(longan::tfx_next_frame_gen("bogus") == "off",
        "an unknown frame-gen value falls back to off");

  // F6 presses through the real settings toggle: on -> off -> on, with every
  // accepted press persisted and every debounced press not.
  longan::settings_store(fresh, root);
  {
    hotkey_key f6;
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 10000) ==
              longan::tfx_hotkey_action::toggle,
          "F6 press #1 is accepted");
    CHECK(longan::trt_settings_toggle_tfx_upscale() &&
              longan::trt_settings_tfx_upscale_int() == 1,
          "F6 press #1 turns TFX on (live)");
    CHECK(read_file(root + "/settings.ini").find("tfx_upscale=1") !=
              std::string::npos,
          "F6 press #1 turns TFX on (settings.ini)");
    key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 10001);
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 10010) ==
              longan::tfx_hotkey_action::none,
          "F6 press #2 lands inside the window and is ignored");
    CHECK(longan::trt_settings_tfx_upscale_int() == 1,
          "the debounced press does not flip the setting");
    key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 10011);
    CHECK(key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 10120) ==
              longan::tfx_hotkey_action::toggle,
          "F6 press #3, exactly 120 ms later, is accepted");
    CHECK(!longan::trt_settings_toggle_tfx_upscale() &&
              longan::trt_settings_tfx_upscale_int() == 0,
          "F6 press #3 turns TFX off");
    CHECK(read_file(root + "/settings.ini").find("tfx_upscale=0") !=
              std::string::npos,
          "the off state is written to settings.ini");
    key_event(f6, longan::k_tfx_hotkey_f6_vk, false, 10121);
    key_event(f6, longan::k_tfx_hotkey_f6_vk, true, 10240);
    CHECK(longan::trt_settings_toggle_tfx_upscale() &&
              longan::trt_settings_tfx_upscale_int() == 1,
          "F6 press #4 turns TFX on again (on -> off -> on)");
    CHECK(read_file(root + "/settings.ini").find("tfx_upscale=1") !=
              std::string::npos,
          "the third flip is written to settings.ini");
  }

  // ---- 4. a write that fails costs the re-press, never the change ----
  printf("-- persist failure --\n");
  longan::settings_store(fresh, root);  // back to the default: TFX off
  {
    const std::string away = root + ".moved";
    // Take LocalState away so the write inside settings_store() cannot land.
    if (rename(root.c_str(), away.c_str()) != 0) {
      printf("  FAIL: could not move LocalState aside (line %d)\n", __LINE__);
      ++g_fail;
      return 1;
    }

    longan::settings_set_log_sink(nullptr);  // the offline link has no logger
    const bool silent = longan::trt_settings_toggle_tfx_upscale();
    CHECK(silent && longan::trt_settings_tfx_upscale_int() == 1,
          "with no sink registered the failure is silent and the value still flips");

    longan::settings_set_log_sink(&sink_capture);
    g_sink_message.clear();
    const bool off_again = longan::trt_settings_toggle_tfx_upscale();
    CHECK(!g_sink_message.empty(), "a failed persist is reported through the sink");
    CHECK(g_sink_message.find("tfx_upscale") != std::string::npos,
          "the report names the setting that could not be saved");
    CHECK(!off_again && longan::trt_settings_tfx_upscale_int() == 0,
          "the live value still flips when the write fails");

    rename(away.c_str(), root.c_str());  // put LocalState back
    longan::settings_set_log_sink(nullptr);
    CHECK(longan::trt_settings_toggle_tfx_upscale() &&
              read_file(root + "/settings.ini").find("tfx_upscale=1") !=
                  std::string::npos,
          "once LocalState is back the next press persists again");
  }

  printf("\n%d checks, %d failure(s)\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
