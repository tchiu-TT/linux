/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2013 Regents of the University of California
 */

#include <linux/linkage.h>
#include <asm/asm.h>

#define dst a0
#define src a1
#define num a2

#define ivl a3
#define dst_ptr a4

#define ELEM_LMUL_SETTING m8
#define vdata v0

/* void *memcpy(void *, const void *, size_t) */
SYM_FUNC_START(__memcpy)
	mv dst_ptr, dst
1:
	vsetvli ivl, num, e8, ELEM_LMUL_SETTING, ta, ma
	vle8.v vdata, (src)
	sub num, num, ivl
	add src, src, ivl
	vse8.v vdata, (dst_ptr)
	add dst_ptr, dst_ptr, ivl
	bnez num, 1b
	ret
SYM_FUNC_END(__memcpy)
SYM_FUNC_ALIAS_WEAK(memcpy, __memcpy)
SYM_FUNC_ALIAS(__pi_memcpy, __memcpy)
SYM_FUNC_ALIAS(__pi___memcpy, __memcpy)
