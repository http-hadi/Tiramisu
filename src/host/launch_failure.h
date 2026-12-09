// tiramisu/src/host/launch_failure.h
// The persistent half of a failed launch.
//
// Today a failed launch explains itself in a 3.6 s toast ("guest
// ExitProcess(127)") and then the dashboard is just a shelf again. This module
// owns the record behind the failure card: plain words for the codes the
// runtime produces, the advice line, and the small on-disk record that lets a
// launch which took the whole host down explain itself on the next boot.
//
// No UI here: ui.cpp draws the card, main.cpp decides when a session failed.
#ifndef TIRAMISU_HOST_LAUNCH_FAILURE_H
#define TIRAMISU_HOST_LAUNCH_FAILURE_H

#include <cstdint>
#include <string>

namespace longan {

struct launch_failure {
  std::string game;         // title name as the shelf shows it
  std::string detail;       // raw detail line the runtime produced
  uint32_t code = 0;        // guest/host code; 0 when the runtime gave none
  bool host_fault = false;  // the whole app died, not only the guest
};

// Plain words: what happened in this session.
std::string launch_failure_explanation(const launch_failure& f);
// One line: what to try next.
std::string launch_failure_advice(const launch_failure& f);
// The raw code line under the explanation ("guest ExitProcess(127)",
// "0xC0000005", ...). Never empty: an unknown code still prints itself so a
// report can quote it.
std::string launch_failure_code_line(const launch_failure& f);

// What the on-disk record says about the last launch. `running` without a
// concluded launch means the host died mid-session (a host fault).
enum class launch_failure_state { none, running, failed, dismissed };

// LocalState\launch_failure.txt keeps one record: the launch that just
// started (running), the failure that ended it (failed), or the user having
// dismissed that failure (dismissed). Written on the launcher thread only.
bool launch_failure_store(const std::string& local_state,
                          launch_failure_state state,
                          const launch_failure& failure);
bool launch_failure_load(const std::string& local_state,
                         launch_failure_state* state, launch_failure* failure);

}  // namespace longan

#endif
