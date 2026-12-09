// tiramisu/src/host/launch_failure.cpp
// Failure-card wording and the one-record on-disk history (see the header).
#include "launch_failure.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace longan {
namespace {

#if defined(_WIN32)
constexpr const char* k_sep = "\\";
#else
constexpr const char* k_sep = "/";
#endif

constexpr const char* k_record_name = "launch_failure.txt";

bool detail_mentions(const std::string& detail, const char* needle) {
  return !detail.empty() && detail.find(needle) != std::string::npos;
}

const char* state_name(launch_failure_state state) {
  switch (state) {
    case launch_failure_state::running: return "running";
    case launch_failure_state::failed: return "failed";
    case launch_failure_state::dismissed: return "dismissed";
    case launch_failure_state::none: break;
  }
  return "none";
}

launch_failure_state state_from_name(const std::string& name) {
  if (name == "running") return launch_failure_state::running;
  if (name == "failed") return launch_failure_state::failed;
  if (name == "dismissed") return launch_failure_state::dismissed;
  return launch_failure_state::none;
}

std::string record_path(const std::string& local_state) {
  if (local_state.empty()) return std::string();
  return local_state + k_sep + k_record_name;
}

// Values are one line each: a newline in a game name or a detail line would
// split the record, so fold them to spaces.
std::string one_line(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) out += (c == '\n' || c == '\r') ? ' ' : c;
  return out;
}

}  // namespace

std::string launch_failure_explanation(const launch_failure& f) {
  // A host fault outranks the code: from the user's side the app vanished.
  if (f.host_fault) return "The game took the whole app down.";
  if (f.code == 127 || detail_mentions(f.detail, "ExitProcess(127)"))
    return "The game needed a file that wasn't found.";
  if (f.code == 0xC0000005u || detail_mentions(f.detail, "0xc0000005"))
    return "The game crashed while accessing memory.";
  if (f.code == 0xC0000094u || detail_mentions(f.detail, "0xc0000094"))
    return "The game divided by zero.";
  return "Unknown failure — see the log.";
}

std::string launch_failure_advice(const launch_failure& f) {
  if (f.host_fault)
    return "Retry. If the app closes again, check that the game is supported.";
  if (f.code == 127 || detail_mentions(f.detail, "ExitProcess(127)"))
    return "Retry. If it stops again, check that the game is supported and read the log.";
  if (f.code == 0xC0000005u || f.code == 0xC0000094u ||
      detail_mentions(f.detail, "0xc0000005") ||
      detail_mentions(f.detail, "0xc0000094"))
    return "Retry. If it keeps crashing, the game is not supported yet.";
  return "Retry, and check that the game is supported. The log names the last thing it asked for.";
}

std::string launch_failure_code_line(const launch_failure& f) {
  if (!f.detail.empty()) return f.detail;
  char buf[48];
  if (f.host_fault && f.code == 0) return "host stopped before it could report a code";
  if (f.code == 0) return "no code reported";
  snprintf(buf, sizeof(buf), "code 0x%08x", static_cast<unsigned>(f.code));
  return buf;
}

bool launch_failure_store(const std::string& local_state,
                          launch_failure_state state,
                          const launch_failure& failure) {
  const std::string path = record_path(local_state);
  if (path.empty()) return false;
  FILE* file = fopen(path.c_str(), "wb");
  if (!file) return false;
  fprintf(file, "v1\n");
  fprintf(file, "state=%s\n", state_name(state));
  if (failure.host_fault) fprintf(file, "host=1\n");
  fprintf(file, "code=%08x\n", static_cast<unsigned>(failure.code));
  const std::string game = one_line(failure.game);
  if (!game.empty()) fprintf(file, "game=%s\n", game.c_str());
  const std::string detail = one_line(failure.detail);
  if (!detail.empty()) fprintf(file, "detail=%s\n", detail.c_str());
  const bool ok = fflush(file) == 0 && ferror(file) == 0;
  fclose(file);
  return ok;
}

bool launch_failure_load(const std::string& local_state,
                         launch_failure_state* state, launch_failure* failure) {
  if (state) *state = launch_failure_state::none;
  if (failure) *failure = {};
  const std::string path = record_path(local_state);
  if (path.empty()) return false;
  FILE* file = fopen(path.c_str(), "rb");
  if (!file) return false;
  bool saw_version = false;
  char line[512];
  while (fgets(line, sizeof(line), file)) {
    std::string text(line);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
      text.pop_back();
    if (text == "v1") { saw_version = true; continue; }
    const size_t eq = text.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = text.substr(0, eq);
    const std::string value = text.substr(eq + 1);
    if (key == "state" && state) *state = state_from_name(value);
    else if (key == "host" && failure) failure->host_fault = value != "0";
    else if (key == "code" && failure)
      failure->code = static_cast<uint32_t>(strtoul(value.c_str(), nullptr, 16));
    else if (key == "game" && failure) failure->game = value;
    else if (key == "detail" && failure) failure->detail = value;
  }
  fclose(file);
  return saw_version && state && *state != launch_failure_state::none;
}

}  // namespace longan
