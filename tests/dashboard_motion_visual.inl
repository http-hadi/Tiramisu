// Offscreen render check for the standalone Xbox motion test package.
// Exercise scrolling with six rows, even when the installed library is small.
static void compare_dashboard_interactions() {
  static int index = 0;
  if (index >= motion::interaction_count || g_games.empty() ||
      motion::store_root.empty() || boot_anim_is_active())
    return;
  auto id = static_cast<motion::Interaction>(index++);
  const UINT w = unsigned(g_w), h = unsigned(g_h);
  auto props =
      D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                              D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                D2D1_ALPHA_MODE_PREMULTIPLIED));
  winrt::com_ptr<ID2D1Bitmap1> target, readback;
  if (FAILED(g_ctx->CreateBitmap({w, h}, nullptr, 0, props, target.put())))
    return;
  props.bitmapOptions =
      D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
  if (FAILED(g_ctx->CreateBitmap({w, h}, nullptr, 0, props, readback.put())))
    return;
  winrt::com_ptr<ID2D1Image> original;
  g_ctx->GetTarget(original.put());
  const auto session = motion::session;
  const auto oldScreen = g_screen;
  int selected = g_selected;
  const bool controller = g_controller_active;
  float oldTab = g_tab_t, oldIntro = g_intro_t, oldClock = g_anim_time,
        oldPos = g_nav_pill_pos, oldRipple = ripple_time;
  auto oldNav = nav_spring, oldScroll = library_scroll, oldCount = stat_count;
  auto oldArt = last_art;
  const auto oldFilter = g_lib_filter;
  const auto oldDelta = motion::delta;
  std::vector<ui_game> originalGames;
  if (id == motion::scrolling) {
    originalGames = g_games;
    while (g_games.size() < 24) {
      auto game = originalGames.front();
      game.name = L"Scroll fixture " + std::to_wstring(g_games.size() + 1);
      g_games.push_back(std::move(game));
    }
  }
  g_lib_filter = 0;
  motion::delta = 1.0f / 60.0f;
  std::vector<uint32_t> first(size_t(w) * h);
  size_t different = 0;
  HRESULT result = S_OK;
  double duration[2]{};
  float immediateScroll = 0;
  for (int pass = 0; pass < 2; pass++) {
    motion::session.editing = false;
    motion::session.applied = {};
    if (pass) motion::session.applied.flags = 1 << id;
    g_screen =
        (id == motion::scrolling || id == motion::blur || id == motion::morph)
            ? UI_LIBRARY
            : UI_SHELF;
    g_tab_t = id == motion::glitch_text                      ? .38f
              : id == motion::stagger                        ? .53f
              : id == motion::dissolve || id == motion::blur ? .12f
                                                             : 3.f;
    g_anim_time = 1.7f;
    g_intro_t = 4;
    g_nav_pill_pos = 2;
    nav_spring = {2, 0};
    library_scroll = {0, 0};
    stat_count = {0, 0};
    ripple_time = .12f;
    g_controller_active = true;
    g_selected = id == motion::scrolling ? int(g_games.size()) - 1 : 0;
    LARGE_INTEGER begin, end, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    g_ctx->SetTarget(target.get());
    g_ctx->BeginDraw();
    g_ctx->Clear(D2D1::ColorF(.05f, .08f, .12f));
    draw_top_navigation();
    {
      page_blur reveal;
      float scale = motion::enabled(motion::morph) ? .96f : 1.f;
      motion_transform transform(
          D2D1::Matrix3x2F::Scale(scale, scale, {g_w * .5f, g_h * .5f}));
      if (g_screen == UI_LIBRARY)
        draw_library_screen();
      else
        draw_home_screen();
    }
    draw_motion_overlay();
    const float scroll = library_scroll.pos;
    result = g_ctx->EndDraw();
    if (SUCCEEDED(result) && id == motion::scrolling &&
        (scroll <= 0.0f || (pass && scroll == immediateScroll)))
      result = E_FAIL;
    if (!pass) immediateScroll = scroll;
    g_ctx->SetTarget(original.get());
    if (FAILED(result)) break;
    result = readback->CopyFromBitmap(nullptr, target.get(), nullptr);
    if (FAILED(result)) break;
    D2D1_MAPPED_RECT mapped{};
    result = readback->Map(D2D1_MAP_OPTIONS_READ, &mapped);
    if (FAILED(result)) break;
    QueryPerformanceCounter(&end);
    duration[pass] =
        double(end.QuadPart - begin.QuadPart) * 1000 / frequency.QuadPart;
    for (UINT y = 0; y < h; y++) {
      auto row =
          reinterpret_cast<const uint32_t*>(mapped.bits + y * mapped.pitch);
      auto base = first.data() + size_t(y) * w;
      if (!pass)
        std::copy(row, row + w, base);
      else
        for (UINT x = 0; x < w; x++) different += row[x] != base[x];
    }
    readback->Unmap();
  }
  g_ctx->SetTarget(original.get());
  motion::session = session;
  g_screen = oldScreen;
  g_controller_active = controller;
  g_lib_filter = oldFilter;
  motion::delta = oldDelta;
  if (id == motion::scrolling) g_games.swap(originalGames);
  g_tab_t = oldTab;
  g_intro_t = oldIntro;
  g_anim_time = oldClock;
  g_selected = selected;
  g_nav_pill_pos = oldPos;
  ripple_time = oldRipple;
  library_scroll = oldScroll;
  nav_spring = oldNav;
  stat_count = oldCount;
  last_art = oldArt;
  if (FILE* report =
          fopen((motion::store_root + "/motion-interactions.csv").c_str(),
                index == 1 ? "wb" : "ab")) {
    fprintf(report, "%d,%ld,%zu,%.3f,%.3f\n", int(id), long(result), different,
            duration[0], duration[1]);
    fclose(report);
  }
}
