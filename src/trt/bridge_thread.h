// tiramisu/src/trt/bridge_thread.h
// Threads and synchronisation for the guest (bridge_thread.cpp).
#ifndef TIRAMISU_BRIDGE_THREAD_H
#define TIRAMISU_BRIDGE_THREAD_H

#include "trt.h"

#ifdef __cplusplus
extern "C" {
#endif

int trt_bridge_register_threads(void);
u32 trt_file_bind_iocp(void* handle, u64 port, u64 key);
void trt_iocp_notify_io(u64 port, u64 key, u32 bytes, void* overlapped);
void trt_publish_overlapped_result(void* overlapped, u32 status, u64 bytes);

#ifdef __cplusplus
}
#endif

#endif
