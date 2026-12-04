// tiramisu/tests/test_overlay.cpp
// Offline checks for the in-game overlay state machine (overlay_state.h):
// open gating on a running guest, toggle, wrap navigation, page flow,
// launch/home actions, back behavior, and the guest-exit auto-close.
#include <cstdio>

#include "../src/host/overlay_state.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg)                          \
  do {                                            \
    if (cond) {                                   \
      ++g_pass;                                   \
      printf("PASS %s\n", msg);                   \
    } else {                                      \
      ++g_fail;                                   \
      printf("FAIL %s\n", msg);                   \
    }                                             \
  } while (0)

using longan::overlay_action;
using longan::overlay_page;
using longan::overlay_state;

int main() {
  // Closed by default; cannot open without a guest.
  {
    overlay_state s;
    CHECK(!s.open, "overlay starts closed");
    CHECK(!s.open_menu(), "open without a guest is a no-op");
    CHECK(!s.open, "still closed after guest-less open attempt");
    CHECK(!s.toggle(), "toggle without a guest stays closed");
    s.nav(1);
    CHECK(s.root_sel == 0, "nav while closed is a no-op");
    CHECK(s.activate() == overlay_action::none,
          "activate while closed is none");
    CHECK(!s.back(), "back while closed does not request close");
  }

  // Open over a guest; root navigation wraps across the 4 rows.
  {
    overlay_state s;
    s.set_guest_running(true);
    s.set_game_count(12);
    CHECK(s.open_menu(), "open over a running guest works");
    CHECK(s.open && s.page == overlay_page::root && s.root_sel == 0,
          "opens on root with Resume selected");
    CHECK(!s.open_menu(), "double open is a no-op");
    s.nav(-1);
    CHECK(s.root_sel == 3, "nav up wraps to Tiramisu Home");
    s.nav(1);
    CHECK(s.root_sel == 0, "nav down wraps back to Resume");
    s.nav(2);
    CHECK(s.root_sel == 2, "nav +2 lands on Steam");
    CHECK(s.activate() == overlay_action::page_changed &&
              s.page == overlay_page::steam,
          "Steam row enters the Steam page");
    s.nav(1);
    CHECK(s.page == overlay_page::steam, "nav on Steam page is a no-op");
    CHECK(s.activate() == overlay_action::none,
          "activate on Steam page is none (read-only)");
    CHECK(!s.back() && s.page == overlay_page::root,
          "back from Steam returns to root without closing");
  }

  // Switch Game page: selection, clamping, launch action.
  {
    overlay_state s;
    s.set_guest_running(true);
    s.set_game_count(3);
    s.open_menu();
    s.nav(1);
    CHECK(s.activate() == overlay_action::page_changed &&
              s.page == overlay_page::switch_game,
          "Switch Game row enters the shelf page");
    s.nav(-1);
    CHECK(s.game_sel == 2, "shelf nav wraps to the last game");
    s.nav(1);
    CHECK(s.game_sel == 0, "shelf nav wraps back to the first game");
    CHECK(s.activate() == overlay_action::launch_game,
          "activating a game yields launch_game");
    s.set_game_count(0);
    CHECK(s.game_sel == 0, "empty shelf clamps the selection");
    CHECK(s.activate() == overlay_action::none,
          "activating an empty shelf is none");
    CHECK(!s.back() && s.page == overlay_page::root,
          "back from shelf returns to root");
    CHECK(s.back(), "back at root requests close");
  }

  // Resume / Home actions and the toggle.
  {
    overlay_state s;
    s.set_guest_running(true);
    CHECK(s.toggle() && s.open, "toggle opens over a guest");
    CHECK(s.activate() == overlay_action::resume,
          "Resume row yields resume");
    s.nav(3);
    CHECK(s.activate() == overlay_action::go_home,
          "Home row yields go_home");
    CHECK(!s.toggle() && !s.open, "toggle closes");
  }

  // Guest exit closes the overlay from any page.
  {
    overlay_state s;
    s.set_guest_running(true);
    s.set_game_count(5);
    s.open_menu();
    s.nav(1);
    s.activate();
    CHECK(s.page == overlay_page::switch_game, "on shelf page before exit");
    s.set_guest_running(false);
    CHECK(!s.open && s.page == overlay_page::root,
          "guest exit closes the overlay");
    CHECK(!s.open_menu(), "cannot reopen after the guest is gone");
  }

  printf("RESULT: %s (%d passed, %d failed)\n", g_fail ? "FAIL" : "ALL PASS",
         g_pass, g_fail);
  return g_fail ? 1 : 0;
}
