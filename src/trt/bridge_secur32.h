// tiramisu/src/trt/bridge_secur32.h
// secur32 / SSPI entry points for the guest (bridge_secur32.cpp).
//
// The console gives a packaged (UWP) app no usable Schannel/SSPI provider.
// Before this bridge, secur32.dll was a BUILTIN module with no registered
// functions, so InitSecurityInterfaceW/A fell through to whatever the
// console's own DLL returned (or NULL). Libraries that wrap SSPI for TLS --
// the GOG Galaxy SDK is one -- treat a NULL function table as impossible and
// throw a C++ exception from a worker thread, which kills that thread.
//
// This bridge answers InitSecurityInterfaceA/W with a real, fully populated
// SecurityFunctionTable. Every provider call in it fails honestly with a
// named SEC_E_* status and a log line (no fake TLS, no fake success):
//   EnumerateSecurityPackages -> SEC_E_OK, zero packages
//   AcquireCredentialsHandle / QuerySecurityPackageInfo -> SEC_E_SECPKG_NOT_FOUND
//   Free*/Delete* -> SEC_E_OK (freeing nothing is not a lie)
//   everything else -> SEC_E_UNSUPPORTED_FUNCTION
// Only the SSPI table entry points are registered; the direct secur32 exports
// keep their existing fall-through behaviour.
#ifndef TIRAMISU_BRIDGE_SECUR32_H
#define TIRAMISU_BRIDGE_SECUR32_H

#include "trt.h"

#ifdef __cplusplus
extern "C" {
#endif

// Register secur32.dll!InitSecurityInterfaceA/W (BUILTIN).
int trt_bridge_register_secur32(void);

#ifdef __cplusplus
}
#endif

#endif
