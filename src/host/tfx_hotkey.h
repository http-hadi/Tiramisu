// tiramisu/src/host/tfx_hotkey.h
// The TFX hotkeys — F6 (toggle), Shift+F6 (cycle the upscale mode), F7
// (cycle frame generation) — as pure decision code.
//
// handle_host_cursor_key in main.cpp owns the atomics, the toast and the
// settings write; everything that decides *what a key press means* lives
// here so the offline gate can run the real decision code instead of a copy
// of it, with no CoreWindow, GameInput or guest in the way.
//
// The bookkeeping is the F8/F9 pattern: a `down` latch, an edge timestamp
// and a 120 ms debounce, both kept as atomics by the caller because the
// handler runs on the CoreWindow thread, the foreground keyboard
// interceptor and the native GameInput host-key path.
#ifndef TIRAMISU_TFX_HOTKEY_H
#define TIRAMISU_TFX_HOTKEY_H

#include <atomic>
#include <string>

namespace longan {

constexpr unsigned k_tfx_hotkey_f6_vk = 0x75u;  // VK_F6
constexpr unsigned k_tfx_hotkey_f7_vk = 0x76u;  // VK_F7
constexpr unsigned long long k_tfx_hotkey_debounce_ms = 120;

enum class tfx_hotkey_action {
  none,            // a release, an auto-repeat, or a press inside the window
  toggle,          // F6           -> trt_settings_toggle_tfx_upscale()
  cycle_mode,      // Shift+F6     -> trt_settings_cycle_tfx_mode()
  cycle_frame_gen, // F7           -> trt_settings_cycle_tfx_frame_gen()
};

// One key event as handle_host_cursor_key sees it.
//   shift_held  sampled at the moment of the press: the host loop acts on
//               the latched flag later, when Shift may already be up.
//   guest_running rides along on purpose. Unlike F5 (stop) and F9 (overlay),
//               the TFX hotkeys must answer the same with a guest up and on
//               the bare dashboard, so the decision code takes it and
//               deliberately does not consult it — the "works either way"
//               contract is an input here, not an assumption left to the
//               caller.
struct tfx_hotkey_event {
  unsigned vk = 0;
  bool down = false;
  unsigned long long now_ms = 0;
  bool shift_held = false;
  bool guest_running = false;
};

// The fresh-press decision for one F6/F7 key, against the two fields the
// caller keeps per key (g_f6_down / g_f6_edge_ms, the F8/F9 pair):
//   * a release clears the latch and never fires;
//   * a press while the latch is still set is an auto-repeat and never fires;
//   * a press whose previous accepted edge is younger than
//     k_tfx_hotkey_debounce_ms never fires (key bounce / double tap);
//   * otherwise the press fires, the edge timestamp is stamped, and the
//     action follows from the key and the Shift held at that instant.
inline tfx_hotkey_action tfx_hotkey_decide(std::atomic<bool>& down,
                                           std::atomic<unsigned long long>& edge_ms,
                                           const tfx_hotkey_event& ev) {
  if (ev.vk != k_tfx_hotkey_f6_vk && ev.vk != k_tfx_hotkey_f7_vk)
    return tfx_hotkey_action::none;
  (void)ev.guest_running;  // host-wide by contract: see tfx_hotkey_event
  if (!ev.down) {
    down.store(false);
    return tfx_hotkey_action::none;
  }
  if (down.exchange(true)) return tfx_hotkey_action::none;  // still held: repeat
  unsigned long long edge = edge_ms.load();
  if (ev.now_ms - edge < k_tfx_hotkey_debounce_ms)
    return tfx_hotkey_action::none;  // bounce: one press, one action
  edge_ms.store(ev.now_ms);
  if (ev.vk == k_tfx_hotkey_f7_vk) return tfx_hotkey_action::cycle_frame_gen;
  return ev.shift_held ? tfx_hotkey_action::cycle_mode
                       : tfx_hotkey_action::toggle;
}

// The cycle orders the hotkeys walk, in exactly one place: settings.cpp
// persists whatever these return, so a change here is a change to both the
// toast and the file. A value outside the list is rejected back to the
// default instead of being walked forward — a stale or hand-edited ini must
// not push the pipeline into a mode nothing validated.
inline std::string tfx_next_mode(const std::string& mode) {
  if (mode == "auto") return "fsr1";
  if (mode == "fsr1") return "integer";
  if (mode == "integer") return "rcas";
  if (mode == "rcas") return "auto";
  return "auto";  // unknown: reject to the default mode
}

inline std::string tfx_next_frame_gen(const std::string& mode) {
  if (mode == "off") return "auto";
  if (mode == "auto") return "on";
  if (mode == "on") return "off";
  return "off";  // unknown: reject to the default (off)
}

}  // namespace longan

#endif
