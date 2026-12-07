// tiramisu/src/trt/bridge_msvcrt.h
// MSVCRT (msvcrt.dll) C-runtime bridge for MinGW / GCC / legacy Win64 PEs.
#ifndef TIRAMISU_BRIDGE_MSVCRT_H
#define TIRAMISU_BRIDGE_MSVCRT_H

#include "trt.h"

#ifdef __cplusplus
extern "C" {
#endif

int trt_bridge_register_msvcrt(void);
int trt_bridge_register_vcruntime_fallback(void);

// Shared CRT types & host primitives used by both PE64 tables
// (bridge_msvcrt.cpp) and the PE32 trap lane (x86_bridge.cpp).
#include <stddef.h>
#include <stdio.h>

struct trt_crt_tm {
  i32 tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};

struct trt_crt_stat64 {
  u32 st_dev;
  u16 st_ino;
  u16 st_mode;
  i16 st_nlink;
  i16 st_uid;
  i16 st_gid;
  u16 _pad1;
  u32 st_rdev;
  u32 _pad2;
  i64 st_size;
  i64 w_atime;
  i64 w_mtime;
  i64 w_ctime;
};

struct trt_crt_va_reader {
  void* user;
  bool ptr_64;
  u64 (*next_u32_or_u64)(void* user, bool is_64);
  u64 (*next_f64_bits)(void* user);
  const char* (*map_cstr)(void* user, u64 ptr_val);
  const u16* (*map_wstr)(void* user, u64 ptr_val);
};

struct trt_crt_scan_reader {
  void* user;
  void* (*next_out_ptr)(void* user, size_t min_bytes, u64* cap_out, bool need_cap);
};

// Shared Wine-ported VFS / fd / stream / time / format / scan core
FILE* trt_crt_open_vfs_stream(const char* path, const char* mode, int* host_fd_out, int* err_out);
int   trt_crt_open_vfs_fd(const char* path, i32 oflags, i32 pmode, i32* textmode_out, int* err_out);
FILE* trt_crt_fdopen_host(int host_fd, const char* mode, int* err_out);
int   trt_crt_close_host(FILE* stream, int host_fd, int* err_out);
i32   trt_crt_read_host(int host_fd, void* buf, u32 cnt, int* err_out);
i32   trt_crt_write_host(int host_fd, const void* buf, u32 cnt, int* err_out);
i64   trt_crt_lseeki64_host(int host_fd, i64 off, i32 origin, int* err_out);
i32   trt_crt_filelength_host(int host_fd, int* err_out);
i32   trt_crt_fstat64_host(int host_fd, trt_crt_stat64* out, int* err_out);
i32   trt_crt_valid_setmode(i32 mode);
i64   trt_crt_osfhandle_host(int host_fd);
i32   trt_crt_localtime64_fill(const i64* secs, trt_crt_tm* out, int* err_out);
i32   trt_crt_gmtime64_fill(const i64* secs, trt_crt_tm* out);
i32   trt_crt_format_va(char* out, size_t cap, const char* fmt, bool terminate,
                        const trt_crt_va_reader* rd);
i32   trt_crt_sscanf_va(const char* str, const char* fmt, bool secure_sizes,
                        const trt_crt_scan_reader* rd);

// Shared scalar / string / ctype / math / CRT implementations
i32   trt_crt_errno_get(void);
void  trt_crt_errno_set(i32 err);
i32   trt_crt_timezone(void);
i32   trt_crt_sys_nerr(void);
void* TRT_GUEST_ABI trt_crt_encoded_null(void);
i32   TRT_GUEST_ABI trt_crt_CppXcptFilter(u32 ex, void* ptrs);
i32   TRT_GUEST_ABI trt_crt_C_specific_handler(void* rec, void* frame, void* ctx, void* disp);
i32   TRT_GUEST_ABI trt_crt_chmod(const char* p, i32 mode);
i32   TRT_GUEST_ABI trt_crt_mkdir(const char* p);
i64   TRT_GUEST_ABI trt_crt_time64(i64* t);
i32   TRT_GUEST_ABI trt_crt_clock(void);
char* TRT_GUEST_ABI trt_crt_strerror(i32 e);
i32   TRT_GUEST_ABI trt_crt_atoi(const char* s);
double TRT_GUEST_ABI trt_crt_atof(const char* s);
i32   TRT_GUEST_ABI trt_crt_abs(i32 x);
i32   TRT_GUEST_ABI trt_crt_labs(i32 x);
double TRT_GUEST_ABI trt_crt_floor(double x);
double TRT_GUEST_ABI trt_crt_ldexp(double x, i32 e);
i32   TRT_GUEST_ABI trt_crt_ftol_val(double x);
void  TRT_GUEST_ABI trt_crt_srand(u32 s);
i32   TRT_GUEST_ABI trt_crt_rand(void);
void* TRT_GUEST_ABI trt_crt_memchr(const void* s, i32 c, u64 n);
i32   TRT_GUEST_ABI trt_crt_strncmp(const char* a, const char* b, u64 n);
i32   TRT_GUEST_ABI trt_crt_stricmp(const char* a, const char* b);
i32   TRT_GUEST_ABI trt_crt_strnicmp(const char* a, const char* b, u64 n);
char* TRT_GUEST_ABI trt_crt_strrchr(const char* s, i32 c);
char* TRT_GUEST_ABI trt_crt_strncat(char* d, const char* s, u64 n);
i64   TRT_GUEST_ABI trt_crt_strtol(const char* s, char** end, i32 base);
i64   TRT_GUEST_ABI trt_crt_strtoi64(const char* s, char** end, i32 base);
u64   TRT_GUEST_ABI trt_crt_strtoui64(const char* s, char** end, i32 base);
i32   TRT_GUEST_ABI trt_crt_isalpha(i32 c);
i32   TRT_GUEST_ABI trt_crt_isdigit(i32 c);
i32   TRT_GUEST_ABI trt_crt_isgraph(i32 c);
i32   TRT_GUEST_ABI trt_crt_islower(i32 c);
i32   TRT_GUEST_ABI trt_crt_isprint(i32 c);
i32   TRT_GUEST_ABI trt_crt_isspace(i32 c);
i32   TRT_GUEST_ABI trt_crt_isupper(i32 c);
i32   TRT_GUEST_ABI trt_crt_isxdigit(i32 c);
i32   TRT_GUEST_ABI trt_crt_tolower(i32 c);
i32   TRT_GUEST_ABI trt_crt_toupper(i32 c);
const char* trt_crt_lconv_decimal_point(void);
const char* trt_crt_lconv_empty(void);

#ifdef __cplusplus
}
#endif

#endif
