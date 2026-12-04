#include "../src/host/dashboard_motion_editor.h"
#include "../src/host/dashboard_motion_flow.h"
#include <cassert>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <iostream>
using namespace longan::motion;
int main() {
  auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  auto temp =
      std::filesystem::temp_directory_path() / ("dashboard-motion-" + std::to_string(stamp));
  std::filesystem::create_directory(temp);
  store_root = temp.string();
  Config source;
  editor.open();
  for (int id = 1; id < background_count; id++) {
    editor.move(1);
    assert(session.draft.effect == id);
  }
  session.cancel();
  assert(session.current() == source && !std::filesystem::exists(slot_path(0)));
  editor.open();
  editor.select_tab(1);
  for (int id = 0; id < interaction_count; id++) {
    editor.cursor = id;
    editor.activate(1, true);
  }
  assert(session.draft.flags == (1 << interaction_count) - 1);
  editor.select_tab(4);
  editor.cursor = 4;
  editor.activate(1, true);
  Config slot;
  assert(read_config(1, slot) && slot == session.draft);
  editor.cursor = int(editor.rows().size()) - 2;
  editor.activate(1, true);
  assert(!session.editing && read_config(0, slot) && session.applied == slot);
  auto previous = session.applied;
  std::ofstream(slot_path(0)) << "TiramisuMotion 1\n999\n";
  assert(!read_config(0, slot) && slot == previous);
  editor.open();
  editor.select_tab(3);
  for (int effect : {pixels, dither, particles, vortex}) {
    session.draft.effect = effect;
    const auto rows = editor.rows();
    const auto has_field = [&](auto member) {
      return std::any_of(rows.begin(), rows.end(), [&](const Row& row) {
        return row.action == Action::field && fields[row.index].member == member;
      });
    };
    const bool pixel_grid = effect == pixels || effect == dither;
    assert(has_field(&Config::frequency) == pixel_grid);
    assert(has_field(&Config::pixel) == pixel_grid);
    assert(has_field(&Config::density) == !pixel_grid);
  }
  system_reduced = true;
  assert(reduced());
  for (int id = 0; id < interaction_count; id++) assert(!enabled(Interaction(id)));
  system_reduced = false;
  session.draft.reduced = 1;
  for (int id = 0; id < interaction_count; id++) assert(!enabled(Interaction(id)));
  Spring a, b;
  for (int i = 0; i < 30; i++) a.step(1, 1.f / 30, source);
  for (int i = 0; i < 120; i++) b.step(1, 1.f / 120, source);
  assert(std::abs(a.pos - b.pos) < .002f && std::abs(1 - b.pos) < .002f);
  Flow fluid;
  for (int i = 0; i < 600; i++) fluid.tick(1.f / 30, i / 30.f, .5f + .4f * std::sin(i * .1f), .5f);
  assert(std::abs(fluid.cells[40].x) + std::abs(fluid.cells[40].y) > .002f);
  for (auto cell : fluid.cells)
    assert(std::isfinite(cell.x) && std::abs(cell.x) < 4 && std::isfinite(cell.y) &&
           std::abs(cell.y) < 4);
  std::filesystem::remove_all(temp);
  std::cout << "20 backgrounds, 20 flags, draft/cancel/apply, preset persistence, invalid file, "
               "reduced motion, spring, fluid passed\n";
}
