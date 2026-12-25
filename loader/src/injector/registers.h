/* INFO: Some libc functions, such as memcpy, have hardware-accelerated paths,
           noticeably SIMD/NEON.

         SIMD/NEON have their own set of registers, which are caller-saved. That
           means that if a function uses them, it is expected to restore them before
           returning. However, libc functions do not restore them, and they leave
           data in them.

         To address this, we provide a function to clear these registers. To assure
           we will not leave the string data in the registers, which can be abused
           to detect ReZygisk.
*/

#ifndef REGISTERS_H
#define REGISTERS_H

#include <stddef.h>

#ifdef __aarch64__
  /* INFO: In ARM64, we clear the following caller-saved registers:
             NEON: v0..v7, v16..v31, and upper 64 bits of v8..v15 (lower 64-bit d8..d15 are callee-saved)
             GPR : x2..x17
  */
  __attribute__((always_inline))
  static inline void registers_clear(void) {
    __asm__ volatile(
      "mov x2, xzr\n"
      "mov x3, xzr\n"
      "mov x4, xzr\n"
      "mov x5, xzr\n"
      "mov x6, xzr\n"
      "mov x7, xzr\n"
      "mov x8, xzr\n"
      "mov x9, xzr\n"
      "mov x10, xzr\n"
      "mov x11, xzr\n"
      "mov x12, xzr\n"
      "mov x13, xzr\n"
      "mov x14, xzr\n"
      "mov x15, xzr\n"
      "mov x16, xzr\n"
      "mov x17, xzr\n"
      "movi v0.16b, #0\n"
      "movi v1.16b, #0\n"
      "movi v2.16b, #0\n"
      "movi v3.16b, #0\n"
      "movi v4.16b, #0\n"
      "movi v5.16b, #0\n"
      "movi v6.16b, #0\n"
      "movi v7.16b, #0\n"
      "ins v8.d[1], xzr\n"
      "ins v9.d[1], xzr\n"
      "ins v10.d[1], xzr\n"
      "ins v11.d[1], xzr\n"
      "ins v12.d[1], xzr\n"
      "ins v13.d[1], xzr\n"
      "ins v14.d[1], xzr\n"
      "ins v15.d[1], xzr\n"
      "movi v16.16b, #0\n"
      "movi v17.16b, #0\n"
      "movi v18.16b, #0\n"
      "movi v19.16b, #0\n"
      "movi v20.16b, #0\n"
      "movi v21.16b, #0\n"
      "movi v22.16b, #0\n"
      "movi v23.16b, #0\n"
      "movi v24.16b, #0\n"
      "movi v25.16b, #0\n"
      "movi v26.16b, #0\n"
      "movi v27.16b, #0\n"
      "movi v28.16b, #0\n"
      "movi v29.16b, #0\n"
      "movi v30.16b, #0\n"
      "movi v31.16b, #0\n"
      : : : "x2","x3","x4","x5","x6","x7","x8","x9","x10",
            "x11","x12","x13","x14","x15","x16","x17",
            "v0","v1","v2","v3","v4","v5","v6","v7",
            "v16","v17","v18","v19","v20","v21","v22","v23",
            "v24","v25","v26","v27","v28","v29","v30","v31"
    );
  }
#elif defined(__arm__)
  /* INFO: In ARM32, clear caller-saved GPRs and q0..q3 when NEON is enabled
             (avoiding q8..q15 which SIGILL on VFPv3-D16 cores). */
  __attribute__((always_inline))
  static inline void registers_clear(void) {
    __asm__ volatile(
      "mov r0, #0\n"
      "mov r1, #0\n"
      "mov r2, #0\n"
      "mov r3, #0\n"
      "mov ip, #0\n"
      #ifdef __ARM_NEON
        "veor q0, q0, q0\n"
        "veor q1, q1, q1\n"
        "veor q2, q2, q2\n"
        "veor q3, q3, q3\n"
      #endif
      : : : "r0","r1","r2","r3","ip"
      #ifdef __ARM_NEON
            ,"q0","q1","q2","q3"
      #endif
    );
  }
#elif defined(__x86_64__)
  /* INFO: In x64, we clear the following registers:
             SSE: xmm0, xmm1, ..., xmm15
             GPR: rax, rcx, rdx, rsi, rdi, r8, r9, r10, r11
  */
  __attribute__((always_inline))
  static inline void registers_clear(void) {
    __asm__ volatile(
      "xor %%rax, %%rax\n"
      "xor %%rcx, %%rcx\n"
      "xor %%rdx, %%rdx\n"
      "xor %%rsi, %%rsi\n"
      "xor %%rdi, %%rdi\n"
      "xor %%r8, %%r8\n"
      "xor %%r9, %%r9\n"
      "xor %%r10, %%r10\n"
      "xor %%r11, %%r11\n"
      "xorps %%xmm0, %%xmm0\n"
      "xorps %%xmm1, %%xmm1\n"
      "xorps %%xmm2, %%xmm2\n"
      "xorps %%xmm3, %%xmm3\n"
      "xorps %%xmm4, %%xmm4\n"
      "xorps %%xmm5, %%xmm5\n"
      "xorps %%xmm6, %%xmm6\n"
      "xorps %%xmm7, %%xmm7\n"
      "xorps %%xmm8, %%xmm8\n"
      "xorps %%xmm9, %%xmm9\n"
      "xorps %%xmm10, %%xmm10\n"
      "xorps %%xmm11, %%xmm11\n"
      "xorps %%xmm12, %%xmm12\n"
      "xorps %%xmm13, %%xmm13\n"
      "xorps %%xmm14, %%xmm14\n"
      "xorps %%xmm15, %%xmm15\n"
      : : : "rax","rcx","rdx","rsi","rdi","r8","r9","r10","r11",
            "xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7",
            "xmm8","xmm9","xmm10","xmm11","xmm12","xmm13","xmm14","xmm15"
    );
  }
#elif defined(__i386__)
  /* INFO: In x86 (32-bit), only 32-bit GPRs and xmm0..xmm7 exist.
             GPR: eax, ecx, edx (caller-saved)
             SSE: xmm0, xmm1, ..., xmm7
  */
  __attribute__((always_inline))
  static inline void registers_clear(void) {
    __asm__ volatile(
      "xor %%eax, %%eax\n"
      "xor %%ecx, %%ecx\n"
      "xor %%edx, %%edx\n"
      "xorps %%xmm0, %%xmm0\n"
      "xorps %%xmm1, %%xmm1\n"
      "xorps %%xmm2, %%xmm2\n"
      "xorps %%xmm3, %%xmm3\n"
      "xorps %%xmm4, %%xmm4\n"
      "xorps %%xmm5, %%xmm5\n"
      "xorps %%xmm6, %%xmm6\n"
      "xorps %%xmm7, %%xmm7\n"
      : : : "eax","ecx","edx",
            "xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7"
    );
  }
#else
  __attribute__((always_inline))
  static inline void registers_clear(void) {}
#endif

#endif /* REGISTERS_H */
