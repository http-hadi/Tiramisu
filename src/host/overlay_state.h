// tiramisu/src/host/overlay_state.h
// Pure state machine for the in-game overlay menu (F9 / View+Menu /
// POST /api/overlay). No rendering, no OS calls: ui.cpp owns the pixels,
// main.cpp owns the side effects (stop the guest, the launch funnel, the
// input starve). Header-only and dependency-free so tests/test_overlay.cpp
// can drive it without the Xbox or the D2D stack.
#ifndef TIRAMISU_OVERLAY_STATE_H
#define TIRAMISU_OVERLAY_STATE_H

namespace longan {

enum class overlay_page : int { root = 0, switch_game = 1, steam = 2 };

enum class overlay_action : int {
  none = 0,
  resume = 1,       // close the overlay, back to the game
  go_home = 2,      // stop the guest, return to the launcher
  launch_game = 3,  // stop the guest, launch the selected game (funnel)
  page_changed = 4  // internal transition only; no host side effect
};

struct overlay_state {
  static constexpr int k_root_items = 4;  // Resume, Switch Game, Steam, Home

  bool open = false;
  overlay_page page = overlay_page::root;
  int root_sel = 0;
  int game_sel = 0;
  int game_count = 0;
  bool guest_running = false;

  // The overlay may only exist over a running guest. Losing the guest
  // closes it immediately (the host lifts the input starve on the same edge).
  void set_guest_running(bool running) {
    guest_running = running;
    if (!running) close();
  }

  bool open_menu() {
    if (!guest_running || open) return false;
    open = true;
    page = overlay_page::root;
    root_sel = 0;
    return true;
  }

  void close() {
    open = false;
    page = overlay_page::root;
  }

  bool toggle() {
    if (open) {
      close();
      return false;
    }
    return open_menu();
  }

  void set_game_count(int n) {
    game_count = n < 0 ? 0 : n;
    if (game_sel >= game_count) game_sel = game_count > 0 ? game_count - 1 : 0;
    if (game_sel < 0) game_sel = 0;
  }

  int item_count() const {
    switch (page) {
      case overlay_page::root: return k_root_items;
      case overlay_page::switch_game: return game_count;
      case overlay_page::steam: return 0;
    }
    return 0;
  }

  int selected() const {
    return page == overlay_page::switch_game ? game_sel : root_sel;
  }

  void nav(int delta) {
    if (!open) return;
    const int n = item_count();
    if (n <= 0 || delta == 0) return;
    int& sel = (page == overlay_page::switch_game) ? game_sel : root_sel;
    sel = ((sel + delta) % n + n) % n;
  }

  overlay_action activate() {
    if (!open) return overlay_action::none;
    switch (page) {
      case overlay_page::root:
        switch (root_sel) {
          case 0: return overlay_action::resume;
          case 1:
            page = overlay_page::switch_game;
            if (game_sel >= game_count)
              game_sel = game_count > 0 ? game_count - 1 : 0;
            return overlay_action::page_changed;
          case 2:
            page = overlay_page::steam;
            return overlay_action::page_changed;
          case 3: return overlay_action::go_home;
        }
        return overlay_action::none;
      case overlay_page::switch_game:
        if (game_count <= 0) return overlay_action::none;
        return overlay_action::launch_game;
      case overlay_page::steam:
        return overlay_action::none;
    }
    return overlay_action::none;
  }

  // Returns true when the overlay wants to close (back pressed at the root
  // page); false when the press was consumed returning to the root page.
  bool back() {
    if (!open) return false;
    if (page != overlay_page::root) {
      page = overlay_page::root;
      return false;
    }
    return true;
  }
};

}  // namespace longan

#endif
