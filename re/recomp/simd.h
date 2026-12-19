/* simd.h: the SSE intrinsics. x86: the compiler's own (immintrin.h). Other CPUs (ARM64): simd_port.h, the same
 * functions in portable vector code. */
#ifndef MNR_SIMD_H
#define MNR_SIMD_H
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
#include <immintrin.h>
#else
#include "simd_port.h"
#endif
#endif
