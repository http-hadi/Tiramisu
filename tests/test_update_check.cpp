// tiramisu/tests/test_update_check.cpp
// Offline checks for the in-app update notification core (update_check.h):
// version parse/compare, GitHub release-feed extraction, the show
// decision, and the release-notes markdown strip.
#include <cstdio>
#include <string>

#include "../src/host/update_check.h"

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

using longan::release_info;
using longan::update_decision;
using longan::version_parts;

static int cmp(const char* a, const char* b) {
  version_parts va, vb;
  if (!longan::parse_version(a, va) || !longan::parse_version(b, vb)) return 99;
  return longan::compare_versions(va, vb);
}

// A realistic GitHub "latest release" payload (field order as the API
// returns it: the release's own name/tag/html_url ahead of the assets,
// body last), with markdown notes and escaped characters in the body.
static const char* k_feed = R"JSON({
  "url": "https://api.github.com/repos/xanstomper/Tiramisu/releases/123456",
  "assets_url": "https://api.github.com/repos/xanstomper/Tiramisu/releases/123456/assets",
  "upload_url": "https://uploads.github.com/repos/xanstomper/Tiramisu/releases/123456/assets{?name,label}",
  "html_url": "https://github.com/xanstomper/Tiramisu/releases/tag/v0.2.27.0",
  "id": 123456,
  "author": { "login": "xanstomper", "id": 42 },
  "node_id": "RE_kwDOAAAAAc4AAAAB",
  "tag_name": "v0.2.27.0",
  "target_commitish": "master",
  "name": "Tiramisu v0.2.27.0",
  "draft": false,
  "prerelease": false,
  "created_at": "2026-12-04T15:00:00Z",
  "published_at": "2026-12-04T15:05:00Z",
  "assets": [
    { "name": "Tiramisu.msix", "label": "", "url": "https://api.github.com/x" },
    { "name": "dev.cer", "label": "", "url": "https://api.github.com/y" }
  ],
  "tarball_url": "https://api.github.com/repos/xanstomper/Tiramisu/tarball/v0.2.27.0",
  "zipball_url": "https://api.github.com/repos/xanstomper/Tiramisu/zipball/v0.2.27.0",
  "body": "## What's new in v0.2.27.0\n\n- The **in-game menu** now renders over games.\n- Fixed a crash in \"Fart Together Demo\".\n\n> Full notes on the release page."
})JSON";

int main() {
  // ---- version parse + compare ----
  {
    version_parts v;
    CHECK(longan::parse_version("v0.2.27.0", v) && v.n[0] == 0 && v.n[1] == 2 &&
              v.n[2] == 27 && v.n[3] == 0,
          "parse v-prefixed 4-part version");
    CHECK(longan::parse_version("0.2.27.0", v), "parse bare version");
    CHECK(longan::parse_version("0.2.27", v) && v.n[3] == 0,
          "short form pads with zero");
    CHECK(longan::parse_version("1", v) && v.n[0] == 1 && v.n[1] == 0,
          "single component parses");
    CHECK(longan::parse_version(" 0.2.27.0 ", v), "surrounding spaces trimmed");
    CHECK(!longan::parse_version("", v), "empty rejected");
    CHECK(!longan::parse_version("v", v), "bare v rejected");
    CHECK(!longan::parse_version("0.2.x", v), "letters rejected");
    CHECK(!longan::parse_version("0..2", v), "empty component rejected");
    CHECK(!longan::parse_version("0.2.3.4.5", v), "five components rejected");
    CHECK(!longan::parse_version("-1.0.0", v), "negative rejected");
    CHECK(!longan::parse_version("0.2.3.", v), "trailing dot rejected");
  }
  CHECK(cmp("0.2.27.0", "v0.2.27.0") == 0, "v prefix compares equal");
  CHECK(cmp("0.2.27", "0.2.27.0") == 0, "short form compares equal");
  CHECK(cmp("0.2.27.0", "0.2.26.0") > 0, "newer build number wins");
  CHECK(cmp("0.2.26.0", "0.2.27.0") < 0, "older build number loses");
  CHECK(cmp("0.3.0.0", "0.2.99.9") > 0, "minor outranks build");
  CHECK(cmp("1.0.0.0", "0.9.9.9") > 0, "major outranks all");
  CHECK(cmp("0.2.26.0", "0.2.26.0") == 0, "identical compares equal");

  // ---- feed extraction ----
  {
    release_info r;
    CHECK(longan::parse_release_feed(k_feed, r), "realistic feed parses");
    CHECK(r.tag == "v0.2.27.0", "tag extracted");
    CHECK(r.version == "0.2.27.0", "version strips the v");
    CHECK(r.name == "Tiramisu v0.2.27.0",
          "release name wins over asset names");
    CHECK(r.html_url ==
              "https://github.com/xanstomper/Tiramisu/releases/tag/v0.2.27.0",
          "html_url extracted");
    CHECK(r.body.find("## What's new in v0.2.27.0") == 0,
          "body starts with the notes heading");
    CHECK(r.body.find("- The **in-game menu** now renders over games.") !=
              std::string::npos,
          "body keeps markdown for the strip step");
    CHECK(r.body.find("Fixed a crash in \"Fart Together Demo\".") !=
              std::string::npos,
          "escaped quotes decoded in body");
    CHECK(r.body.find('\n') != std::string::npos,
          "escaped newlines decoded in body");
  }
  {
    release_info r;
    CHECK(!longan::parse_release_feed("not json at all", r),
          "garbage rejected");
    CHECK(!longan::parse_release_feed("", r), "empty rejected");
    CHECK(!longan::parse_release_feed("{}", r), "empty object rejected");
    CHECK(!longan::parse_release_feed(
              "{\"html_url\": \"https://example.com/r\"}", r),
          "missing tag_name rejected");
    CHECK(!longan::parse_release_feed(
              "{\"tag_name\": \"release-x\", \"html_url\": "
              "\"https://example.com/r\"}",
              r),
          "unparseable tag rejected");
    CHECK(!longan::parse_release_feed(
              "{\"tag_name\": \"v0.2.27.0\"}", r),
          "missing html_url rejected");
    CHECK(!longan::parse_release_feed(
              "{\"tag_name\": \"v0.2.27.0\", \"html_url\": \"https://exa", r),
          "truncated string rejected");
    CHECK(r.tag.empty() && r.html_url.empty(),
          "failed parse leaves output untouched");
  }

  // ---- show decision ----
  {
    release_info rel;
    rel.tag = "v0.2.27.0";
    rel.version = "0.2.27.0";
    std::string latest;
    CHECK(longan::decide_update(true, true, "0.2.26.0", rel, "", &latest) ==
              update_decision::show,
          "newer + unseen shows");
    CHECK(latest == "0.2.27.0", "latest filled for the log line");
    CHECK(longan::decide_update(true, true, "0.2.26.0", rel, "0.2.27.0") ==
              update_decision::current,
          "newer + already seen does not show");
    CHECK(longan::decide_update(true, true, "0.2.27.0", rel, "") ==
              update_decision::current,
          "equal does not show");
    CHECK(longan::decide_update(true, true, "0.2.28.0", rel, "") ==
              update_decision::current,
          "older feed does not show");
    CHECK(longan::decide_update(false, true, "0.2.26.0", rel, "") ==
              update_decision::disabled,
          "setting off disables");
    CHECK(longan::decide_update(true, false, "0.2.26.0", rel, "") ==
              update_decision::error,
          "failed feed is an error");
    CHECK(std::string(longan::update_decision_name(update_decision::show)) ==
              "show",
          "decision name show");
    CHECK(std::string(longan::update_decision_name(
              update_decision::disabled)) == "disabled",
          "decision name disabled");
  }

  // ---- notes markdown strip ----
  {
    const std::string md =
        "## What's new\n\n- The **in-game menu** works.\n> quoted line\n"
        "plain **bold** text";
    const std::string plain = longan::update_notes_plain(md, 4000);
    CHECK(plain.find("What's new") == 0, "heading marker stripped");
    CHECK(plain.find('#') == std::string::npos, "no # remains");
    CHECK(plain.find("**") == std::string::npos, "emphasis markers stripped");
    CHECK(plain.find("The in-game menu works.") != std::string::npos,
          "list text kept");
    CHECK(plain.find("quoted line") != std::string::npos,
          "quote marker stripped, text kept");
    std::string big;
    for (int i = 0; i < 40; ++i) big += "line number forty chars long abcdefghij\n";
    const std::string cut = longan::update_notes_plain(big, 100);
    CHECK(cut.size() <= 100, "truncation honors the cap");
    CHECK(cut.empty() || cut.back() != '\n', "truncation trims the tail");
  }

  printf("RESULT: %s (%d passed, %d failed)\n", g_fail ? "FAIL" : "ALL PASS",
         g_pass, g_fail);
  return g_fail ? 1 : 0;
}
