// Included by the dashboard renderer after the Steam layout helpers.
enum class steam_panel { none, search, friends, notifications };
constexpr int steam_search_row = 3, steam_friends_row = 4, steam_notifications_row = 5;
constexpr int steam_relink_row = 6, steam_signout_row = 7;
steam_panel g_steam_panel = steam_panel::none;
int g_panel_row = 0;
bool g_search_editing = false;
std::wstring g_search_text, g_submitted_query;
std::wstring g_social_status;
bool g_social_friends_loaded = false;
bool g_social_needs_relink = false;
std::vector<std::wstring> g_social_notifications;

struct steam_search_result {
  std::mutex mutex;
  bool busy = false;
  std::vector<steam_store_item> items;
  std::string error;
};
steam_search_result g_search;

constexpr wchar_t steam_keys[] = L"1234567890QWERTYUIOPASDFGHJKL'ZXCVBNM-./";
constexpr int search_key_columns = 10;
constexpr int search_key_space = 40, search_key_erase = 41, search_key_go = 42;
constexpr int steam_panel_visible_rows = 8;
static_assert(std::size(steam_keys) - 1 == search_key_space);

void submit_steam_search() {
  const auto begin = g_search_text.find_first_not_of(L" \t");
  if (begin == std::wstring::npos) return;
  const auto end = g_search_text.find_last_not_of(L" \t");
  std::wstring query = g_search_text.substr(begin, end - begin + 1);
  std::lock_guard<std::mutex> lk(g_search.mutex);
  if (g_search.busy) return;
  g_submitted_query = query;
  g_search_editing = false;
  g_panel_row = 0;
  g_search.items.clear();
  g_search.error.clear();
  g_search.busy = true;
  try {
    std::thread([query = wstring_to_utf8(query)] {
      std::vector<steam_store_item> items;
      std::string error;
      try {
        if (!steam_client_search_store(query, &items, &error) && error.empty())
          error = "Steam Store could not complete the search";
      } catch (...) {
        error = "Steam Store could not complete the search";
      }
      std::lock_guard<std::mutex> lk(g_search.mutex);
      g_search.items = std::move(items);
      g_search.error = std::move(error);
      g_search.busy = false;
    }).detach();
  } catch (...) {
    g_search.error = "Could not start Steam search";
    g_search.busy = false;
  }
}

std::vector<steam_store_item> steam_search_items() {
  if (g_submitted_query.empty()) return {};
  std::vector<steam_store_item> items;
  {
    std::lock_guard<std::mutex> lk(g_search.mutex);
    items = g_search.items;
  }
  auto equal_folded = [](wchar_t a, wchar_t b) { return towlower(a) == towlower(b); };
  std::vector<steam_store_item> library_matches;
  for (const auto& game : g_steam_library) {
    if (!game.app_id || std::search(game.title.begin(), game.title.end(),
                                   g_submitted_query.begin(), g_submitted_query.end(),
                                   equal_folded) == game.title.end())
      continue;
    const auto it = std::find_if(items.begin(), items.end(), [&](const auto& item) {
      return item.app_id == game.app_id;
    });
    if (it != items.end()) {
      library_matches.push_back(std::move(*it));
      items.erase(it);
    } else {
      steam_store_item item;
      item.app_id = game.app_id;
      item.title = wstring_to_utf8(game.title);
      library_matches.push_back(std::move(item));
    }
  }
  for (auto& item : items) library_matches.push_back(std::move(item));
  return library_matches;
}

void open_steam_panel(int index) {
  g_steam_sidebar_idx = index;
  g_steam_focus = steam_focus_zone::content;
  g_steam_panel = static_cast<steam_panel>(index - steam_search_row + 1);
  g_steam_relink_modal = false;
  g_panel_row = 0;
  g_search_editing = g_steam_panel == steam_panel::search && g_submitted_query.empty();
  ui_sfx_confirm();
}

float steam_panel_sidebar_y(const steam_screen_layout& l, int i) {
  return l.nav_y0 + 3 * (l.nav_h + l.nav_gap) + sy(9 + (i - steam_search_row) * 50);
}

void draw_steam_panel_icon(int i, float x, float y, ID2D1Brush* ink) {
  const float r = sc(6);
  if (i == steam_search_row) {
    g_ctx->DrawEllipse({{x-r*.25f,y-r*.25f},r,r},ink,sc(1.8f));
    g_ctx->DrawLine({x+r*.48f,y+r*.48f},{x+r*1.25f,y+r*1.25f},ink,sc(1.8f));
  } else if (i == steam_friends_row) {
    g_ctx->DrawEllipse({{x-sc(3),y-sc(5)},sc(3.5f),sc(3.5f)},ink,sc(1.5f));
    g_ctx->DrawEllipse({{x+sc(5),y-sc(3)},sc(2.5f),sc(2.5f)},ink,sc(1.5f));
    stroke_rrect(x-sc(10),y+sc(1),sc(15),sc(7),sc(3),ink,sc(1.5f));
  } else {
    stroke_rrect(x-r,y-r,2*r,2*r,sc(4),ink,sc(1.6f));
    g_ctx->DrawLine({x-r*1.4f,y+r},{x+r*1.4f,y+r},ink,sc(1.6f));
    g_ctx->FillEllipse({{x,y+r+sc(3)},sc(1.8f),sc(1.8f)},ink);
  }
}

float steam_panel_row_y(const steam_screen_layout& l, int i) {
  return l.cnt_y + sy(128 + i * 55);
}

int steam_panel_first(int count) {
  return std::clamp(g_panel_row - steam_panel_visible_rows + 1, 0,
                    std::max(0, count - steam_panel_visible_rows));
}

struct search_key_rect { float x,y,w,h; };
search_key_rect steam_search_key_rect(const steam_screen_layout& l, int i) {
  const float x = l.cnt_x + sx(20);
  const float w = (l.cnt_w - sx(94)) / 10;
  if (i >= search_key_space) {
    const int col[] = {0, 5, 7};
    const int width[] = {5, 2, 3};
    return {x + col[i - search_key_space] * (w+sx(6)), l.cnt_y+sy(346),
            width[i - search_key_space]*(w+sx(6))-sx(6), sy(44)};
  }
  return {x + (i % 10)*(w+sx(6)), l.cnt_y+sy(130 + (i / 10)*54), w, sy(44)};
}

void steam_search_press_key(int i) {
  if (i < search_key_space) ui_steam_search_append(steam_keys[i]);
  else if (i == search_key_space) ui_steam_search_append(L' ');
  else if (i == search_key_erase) ui_steam_search_erase();
  else submit_steam_search();
}

bool steam_social_can_link() {
  return g_steam_panel != steam_panel::none && g_steam_panel != steam_panel::search &&
         (!g_steam_signed_in || g_social_needs_relink);
}

ui_click steam_social_open_link() {
  g_steam_panel = steam_panel::none;
  g_steam_relink_modal = true;
  return {ui_click_type::steam_qr, 0};
}

void draw_steam_panel(const steam_screen_layout& l) {
  const bool search = g_steam_panel == steam_panel::search;
  const bool friends = g_steam_panel == steam_panel::friends;
  const float x = l.cnt_x, y = l.cnt_y, w = l.cnt_w;
  fill_rrect(x,y,w,l.cnt_h,sc(12),g_br_stm_panel);
  text_out_line(g_f_h2,x+sx(20),y+sy(10),w-sx(150),sy(40),
                search ? L"Search Steam" : friends ? L"Steam Friends" : L"Notifications",
                g_br_stm_white);
  const float close_x = x+w-sx(122);
  fill_rrect(close_x,y+sy(12),sx(102),sy(34),sc(8),g_br_stm_panel_hi);
  text_out_line(g_f_small,close_x,y+sy(12),sx(102),sy(34),L"Close",g_br_stm_white,
                DWRITE_TEXT_ALIGNMENT_CENTER,DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  if (search) {
    const float qy = y+sy(62);
    fill_rrect(x+sx(20),qy,w-sx(40),sy(44),sc(8),g_br_stm_panel_hi);
    stroke_rrect(x+sx(20),qy,w-sx(40),sy(44),sc(8),
                 g_search_editing || g_panel_row < 0 ? g_br_stm_blue_hi : g_br_stm_border,sc(1.5f));
    const auto& query = g_search_editing ? g_search_text : g_submitted_query;
    text_out_line(g_f_body,x+sx(38),qy,w-sx(78),sy(44),
                  query.empty() ? L"Enter a title or Steam App ID" : query.c_str(),g_br_stm_white,
                  DWRITE_TEXT_ALIGNMENT_LEADING,DWRITE_PARAGRAPH_ALIGNMENT_CENTER,true);
    if (g_search_editing) {
      for (int i=0; i<=search_key_go; ++i) {
        const auto key = steam_search_key_rect(l,i);
        const bool selected = i == g_panel_row || ptr_in(key.x,key.y,key.w,key.h);
        fill_rrect(key.x,key.y,key.w,key.h,sc(7),selected ? g_br_stm_blue : g_br_stm_panel_hi);
        const wchar_t letter[]{i < search_key_space ? steam_keys[i] : L' ', 0};
        const wchar_t* label = i < search_key_space ? letter :
            i == search_key_space ? L"Space" : i == search_key_erase ? L"Backspace" : L"Search";
        text_out_line(g_f_body,key.x,key.y,key.w,key.h,label,g_br_stm_white,
                      DWRITE_TEXT_ALIGNMENT_CENTER,DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      }
      text_out(g_f_small,x+sx(20),y+sy(416),w-sx(40),sy(32),
               L"Type with a keyboard or choose keys with the controller.",g_br_stm_gray);
      return;
    }
  }
  const auto matches = search ? steam_search_items() : std::vector<steam_store_item>{};
  const int count = search ? int(matches.size()) :
      friends ? int(g_steam_friends.size()) : int(g_social_notifications.size());
  std::wstring status = g_social_status;
  if (search) {
    std::lock_guard<std::mutex> lk(g_search.mutex);
    if (g_search.busy) status = L"Searching Steam…";
    else if (!g_search.error.empty()) status = L"Steam Store unavailable. Select the search field to retry.";
    else if (count == 0) status = L"No games matched your search.";
    else status = std::to_wstring(count) + L" results";
  } else if (!g_steam_signed_in) {
    status = L"Link your Steam account to use this panel.";
  } else if (count == 0) {
    if (friends && g_social_friends_loaded) status = L"Your Steam friends list is empty.";
    if (!friends && status == L"Connected to Steam") status = L"No new Steam notifications this session.";
  }
  text_out_line(g_f_small,x+sx(20),y+sy(search ? 107 : 68),w-sx(40),sy(22),
                status.c_str(),g_br_stm_gray,DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_CENTER,true);
  if (steam_social_can_link()) {
    const float link_y = y+sy(116);
    const float link_x = x+sx(20);
    fill_rrect(link_x,link_y,sx(212),sy(42),sc(8),g_br_stm_blue);
    text_out_line(g_f_body,link_x,link_y,sx(212),sy(42),L"Link Steam account",
                  g_br_stm_white,DWRITE_TEXT_ALIGNMENT_CENTER,DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    return;
  }
  const int first = steam_panel_first(count);
  for (int i=first; i<count && i-first<steam_panel_visible_rows; ++i) {
    const float ry=steam_panel_row_y(l,i-first);
    const bool selected = i==g_panel_row || ptr_in(x+sx(20),ry,w-sx(40),sy(49));
    fill_rrect(x+sx(20),ry,w-sx(40),sy(49),sc(8),
               selected ? g_br_stm_blue_dim : g_br_stm_panel_hi);
    std::wstring title, info;
    if (search) {
      auto item=matches[i];
      sync_store_item_with_library(item);
      title=utf8_to_wstring(item.title);
      info=item.installed ? L"Installed" : item.owned ? L"In library" : utf8_to_wstring(item.price_str);
    } else if (friends) {
      const auto& f=g_steam_friends[i];
      title=f.persona;
      info=!f.game_name.empty() ? L"Playing " + f.game_name :
          f.state == 0 ? L"Offline" : f.state == 3 || f.state == 4 ? L"Away" :
          f.state == 2 ? L"Busy" : L"Online";
    } else {
      title=g_social_notifications[i];
    }
    text_out_line(g_f_body,x+sx(34),ry,w*(info.empty() ? .93f : .66f),sy(49),
                  title.c_str(),g_br_stm_white,DWRITE_TEXT_ALIGNMENT_LEADING,
                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER,true);
    text_out_line(g_f_small,x+w*.69f,ry,w*.27f,sy(49),info.c_str(),
                  g_br_stm_gray,DWRITE_TEXT_ALIGNMENT_TRAILING,
                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER,true);
  }
}

void steam_panel_move(int dx, int dy) {
  if (g_search_editing) {
    if (!dy) {
      const int first = g_panel_row < 40 ? (g_panel_row / 10)*10 : 40;
      const int last = g_panel_row < 40 ? first+9 : search_key_go;
      g_panel_row = std::clamp(g_panel_row + dx, first, last);
    } else if (g_panel_row >= 40) {
      constexpr int col[] = {2,6,8};
      if (dy < 0) g_panel_row = 30 + col[g_panel_row-40];
    } else if (g_panel_row >= 30 && dy > 0) {
      const int c = g_panel_row-30;
      g_panel_row = c < 5 ? 40 : c < 7 ? 41 : 42;
    } else {
      g_panel_row = std::clamp(g_panel_row + dy*10,0,39);
    }
    return;
  }
  if (dx < 0) {
    ui_steam_back();
    return;
  }
  const bool search = g_steam_panel == steam_panel::search;
  const int count = search ? int(steam_search_items().size()) :
      g_steam_panel == steam_panel::friends ? int(g_steam_friends.size()) : int(g_social_notifications.size());
  const int first = search ? -1 : 0;
  g_panel_row = std::clamp(g_panel_row + dy, first, std::max(first,count-1));
}

void activate_steam_panel() {
  if (g_steam_panel != steam_panel::search) return;
  if (g_search_editing) {
    steam_search_press_key(g_panel_row);
  } else if (g_panel_row < 0) {
    g_search_editing = true;
    g_panel_row = 0;
  } else {
    auto items = steam_search_items();
    if (g_panel_row < int(items.size())) {
      auto& item = items[g_panel_row];
      sync_store_item_with_library(item);
      open_steam_detail_from_store(item);
    }
  }
}
