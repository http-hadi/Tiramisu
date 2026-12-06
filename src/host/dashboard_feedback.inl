// Native feedback composer. All state here belongs to the launcher UI thread.
enum class feedback_page { closed, failure, category, compose, review, games };

struct dashboard_feedback {
  feedback_page page = feedback_page::closed;
  feedback_kind kind = feedback_kind::feature;
  std::wstring text;
  std::string game, result, launch_id, submission_id;
  std::wstring metadata;
  std::wstring notice;
  bool attach = false;
  bool sending = false;
  int focus = 0;
};
dashboard_feedback g_feedback;
constexpr int k_feedback_columns = 10;
constexpr int k_feedback_keys = 40;
constexpr int k_feedback_visible_games = 5;
constexpr wchar_t k_feedback_keyboard[] = L"1234567890qwertyuiopasdfghjkl'zxcvbnm,.?";
static_assert(std::size(k_feedback_keyboard) == k_feedback_keys + 1);

bool feedback_can_review() {
  return g_feedback.text.find_first_not_of(L" \t\n") != std::wstring::npos;
}

int feedback_button_count() {
  if (g_feedback.page == feedback_page::compose) return k_feedback_keys + 4;
  if (g_feedback.page == feedback_page::category) return 3;
  if (g_feedback.page == feedback_page::review)
    return g_feedback.kind == feedback_kind::bug ? 3 : 2;
  if (g_feedback.page == feedback_page::games)
    return static_cast<int>(g_games.size()) + 1;
  return 2;
}

struct feedback_rect { float x, y, w, h; };

feedback_rect feedback_panel() {
  const float w = sx(1160), h = sy(710);
  return {(g_w - w) * 0.5f, (g_h - h) * 0.5f, w, h};
}

feedback_rect feedback_button(const feedback_rect& panel, int i) {
  const float left = panel.x + sx(42), width = panel.w - sx(84);
  const float gap = sx(10);
  if (g_feedback.page == feedback_page::games) {
    const int offset = std::max(0, g_feedback.focus - k_feedback_visible_games);
    return {left, panel.y + sy(174 + (i - offset) * 65), width, sy(54)};
  }
  if (g_feedback.page == feedback_page::compose && i < k_feedback_keys) {
    const float pitch = (width + gap) / k_feedback_columns;
    return {left + pitch * (i % k_feedback_columns),
            panel.y + sy(305 + (i / k_feedback_columns) * 53), pitch - gap, sy(43)};
  }
  const int count = g_feedback.page == feedback_page::compose ? 4 : feedback_button_count();
  const int button = g_feedback.page == feedback_page::compose ? i - k_feedback_keys : i;
  const float pitch = (width + gap) / count;
  return {left + pitch * button, panel.y + panel.h - sy(108), pitch - gap, sy(48)};
}

const wchar_t* feedback_button_label(int i) {
  switch (g_feedback.page) {
    case feedback_page::failure: return i == 0 ? L"Report this issue" : L"Dismiss";
    case feedback_page::category: {
      constexpr const wchar_t* labels[] = {L"Request a feature", L"Report a bug", L"Cancel"};
      return labels[i];
    }
    case feedback_page::compose: {
      constexpr const wchar_t* labels[] = {L"Space", L"Backspace", L"Review", L"Cancel"};
      return labels[i - k_feedback_keys];
    }
    case feedback_page::review:
      if (i == 0) return g_feedback.sending ? L"Sending…" : L"Send feedback";
      if (i == 1) return L"Edit message";
      if (g_feedback.result.empty()) return L"Choose game";
      return g_feedback.attach ? L"Remove launch details" : L"Include launch details";
    case feedback_page::games:
      return i == 0 ? L"No game" : g_games[i - 1].name.c_str();
    default: return L"";
  }
}

void draw_feedback() {
  const auto panel = feedback_panel();
  const float x = panel.x + sx(42), w = panel.w - sx(84), y = panel.y;
  g_ctx->FillRectangle(D2D1::RectF(0, 0, g_w, g_h), g_br_scrim_deep);
  draw_surface(panel.x, panel.y, panel.w, panel.h, 26.0f, false);
  stroke_rrect(panel.x, panel.y, panel.w, panel.h, sc(26.0f), g_br_border_hi, sc(1.0f));

  const bool compose = g_feedback.page == feedback_page::compose;
  const bool review = g_feedback.page == feedback_page::review;
  const bool failure = g_feedback.page == feedback_page::failure;
  const wchar_t* title = failure ? L"Game closed with an error" :
      review ? (g_feedback.kind == feedback_kind::bug ? L"Review bug report" :
                                                       L"Review feature request") :
      g_feedback.page == feedback_page::games ? L"Choose a game" :
      compose ? (g_feedback.kind == feedback_kind::bug ? L"Report a bug" : L"Request a feature") :
      L"Send feedback";
  text_out(g_f_h2, x, y + sy(34), w, sy(50), title, g_br_white);
  g_ctx->DrawLine({x, y + sy(93)}, {x + w, y + sy(93)}, g_br_border, sc(1));
  const wchar_t* description = failure ? L"Send the Tiramisu team a report about this run." :
      review ? L"Check what will be sent to the Tiramisu team." :
      g_feedback.page == feedback_page::games ? L"Select the affected game from your library." :
      compose ? (g_feedback.kind == feedback_kind::bug ?
          L"What happened, and what did you expect?" : L"What would you like Tiramisu to do?") :
      L"Choose what you would like to share with the Tiramisu team.";
  text_out(g_f_body, x, y + sy(111), w, sy(40), description, g_br_sub);

  if (compose || review) {
    const float box_y = y + sy(164), box_h = sy(review ? 242 : 105);
    fill_rrect(x, box_y, w, box_h, sc(14), g_br_glass2);
    stroke_rrect(x, box_y, w, box_h, sc(14), g_br_border_hi, sc(1));
    size_t tail = compose && g_feedback.text.size() > 202 ? g_feedback.text.size() - 202 : 0;
    if (tail && g_feedback.text[tail] >= 0xdc00 && g_feedback.text[tail] <= 0xdfff) ++tail;
    std::wstring shown = tail ? L"…" : L"";
    shown += g_feedback.text.substr(tail);
    if (shown.empty()) shown = L"Type or use the on-screen keyboard";
    text_out(review ? g_f_small : g_f_body, x + sx(16), box_y + sy(12), w - sx(32), box_h - sy(24),
             shown.c_str(), g_feedback.text.empty() ? g_br_dim : g_br_white);
  }
  if (compose) {
    const auto count = std::to_wstring(g_feedback.text.size()) + L" / " +
                       std::to_wstring(k_feedback_max_characters);
    text_out_line(g_f_small, x, y + sy(274), w, sy(24), count.c_str(), g_br_dim,
                  DWRITE_TEXT_ALIGNMENT_TRAILING);
  }
  if (failure || review) {
    const float details_y = y + sy(review ? 424 : 178);
    if (review) {
      text_out(g_f_small, x, details_y, w, sy(27), g_feedback.metadata.c_str(), g_br_accent);
    }
    if (failure || g_feedback.attach) {
      const float offset = review ? sy(28) : 0;
      const auto game = utf8_to_wstring(g_feedback.game);
      const auto result = utf8_to_wstring(g_feedback.result);
      text_out_line(g_f_body, x, details_y + offset, w, sy(29), game.c_str(), g_br_white);
      if (!result.empty())
        text_out_line(g_f_small, x, details_y + offset + sy(31), w, sy(24),
                      result.c_str(), g_br_sub);
      if (review && !g_feedback.launch_id.empty()) {
        text_out(g_f_small, x, details_y + sy(83), w, sy(25),
                 L"Includes a reference to the existing automatic report.", g_br_dim);
      }
    } else if (review) {
      text_out(g_f_small, x, details_y + sy(28), w, sy(27),
               L"Only the message, category, build and console model will be sent.", g_br_dim);
    }
  }
  if (g_feedback.page == feedback_page::category) {
    text_out(g_f_body, x, y + sy(187), w, sy(90),
             L"Feature requests help us prioritize what to build. Bug reports help us reproduce problems.",
             g_br_sub);
  }

  const bool games = g_feedback.page == feedback_page::games;
  const int first = games ? std::max(0, g_feedback.focus - k_feedback_visible_games) : 0;
  const int end = games ? std::min(feedback_button_count(), first + k_feedback_visible_games + 1) :
                         feedback_button_count();
  for (int i = first; i < end; ++i) {
    const auto button = feedback_button(panel, i);
    const bool focus = i == g_feedback.focus || ptr_in(button.x, button.y, button.w, button.h);
    const bool primary = (review || failure) && i == 0 && !g_feedback.sending;
    if (primary) draw_primary_control(button.x, button.y, button.w, button.h);
    else fill_rrect(button.x, button.y, button.w, button.h, sc(10), focus ? g_br_glass2 : g_br_pill_bg);
    if (focus && !g_feedback.sending)
      stroke_rrect(button.x, button.y, button.w, button.h, sc(10), g_br_white, sc(1.7f));
    const wchar_t key[] = {compose && i < k_feedback_keys ? k_feedback_keyboard[i] : L'\0', L'\0'};
    const auto label = compose && i < k_feedback_keys ? key : feedback_button_label(i);
    text_out_line(g_f_small, button.x, button.y, button.w, button.h, label,
                  primary ? g_br_ink : g_br_white, DWRITE_TEXT_ALIGNMENT_CENTER,
                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  }

  const wchar_t* hint = compose ? L"X / Enter to review · B / Esc to cancel" :
      review ? L"Keep account details and passwords out of your report." :
      L"A / Enter to select · B / Esc to close";
  text_out_line(g_f_small, x, y + panel.h - sy(45), w, sy(26),
                g_feedback.notice.empty() ? hint : g_feedback.notice.c_str(),
                g_feedback.notice.empty() ? g_br_dim : g_br_accent);
}

void feedback_click(float x, float y) {
  if (g_feedback.sending) return;
  const auto panel = feedback_panel();
  const bool games = g_feedback.page == feedback_page::games;
  const int first = games ? std::max(0, g_feedback.focus - k_feedback_visible_games) : 0;
  const int end = games ? std::min(feedback_button_count(), first + k_feedback_visible_games + 1) :
                         feedback_button_count();
  for (int i = first; i < end; ++i) {
    const auto b = feedback_button(panel, i);
    if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
      g_feedback.focus = i;
      ui_feedback_activate();
      return;
    }
  }
}
