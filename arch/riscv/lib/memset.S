/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2013 Regents of the University of California
 */


#include <linux/linkage.h>
#include <asm/asm.h>
#include <asm/asm-offsets.h>
#include <asm/thread_info.h>

#define dst a0
#define value a1
#define num a2

#define ivl a3
#define dst_ptr a5

#define ELEM_LMUL_SETTING m8
#define vdata v0

/* void *memset(void *, int, size_t) */
SYM_FUNC_START(__memset)
#if defined(CONFIG_RISCV_ISA_V_PREEMPTIVE) && !defined(__NO_RISCV_V_LAZY)
	/* inside a lazy V window (V off since IRQ entry)? see thread_info.h */
	REG_L	t0, TASK_TI_RISCV_V_LAZY(tp)
	bnez	t0, .Lmemset_lazy
#endif
.Lmemset_vec:
	mv dst_ptr, dst

	vsetvli ivl, num, e8, ELEM_LMUL_SETTING, ta, ma
	vmv.v.x vdata, value
.Lloop:
	vse8.v vdata, (dst_ptr)
	sub num, num, ivl
	add dst_ptr, dst_ptr, ivl
	vsetvli ivl, num, e8, ELEM_LMUL_SETTING, ta, ma
	bnez num, .Lloop
	ret
#if defined(CONFIG_RISCV_ISA_V_PREEMPTIVE) && !defined(__NO_RISCV_V_LAZY)
.Lmemset_lazy:
	/* never use V in the hardirq handler, only for big sizes otherwise */
	andi	t0, t0, RISCV_V_LAZY_HARDIRQ
	bnez	t0, 1f
	li	t0, RISCV_V_LAZY_MEM_MIN
	bgeu	num, t0, .Lmemset_vec
1:
	tail	__memset_scalar
#endif
SYM_FUNC_END(__memset)
SYM_FUNC_ALIAS_WEAK(memset, __memset)
SYM_FUNC_ALIAS(__pi_memset, __memset)
SYM_FUNC_ALIAS(__pi___memset, __memset)
