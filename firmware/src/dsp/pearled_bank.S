/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
    .section __TEXT,__const
    .balign 4
    .globl _pearled_bank_data
_pearled_bank_data:
#else
    .section .rodata.pearled_bank,"a",@progbits
    .balign 4
    .globl pearled_bank_data
pearled_bank_data:
#endif
    .incbin "firmware/assets/pearled-aluminum.ima"
#if defined(__linux__) && !defined(__APPLE__)
    .section .note.GNU-stack,"",@progbits
#endif
