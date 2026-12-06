#pragma once
#include <string>

struct trt_engine_profile;

namespace longan {
// Runs before import binding on the guest launch worker.
void prepare_launch_depot(const std::string& local_state, const trt_engine_profile& profile);
}
