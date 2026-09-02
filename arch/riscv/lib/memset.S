/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2013 Regents of the University of California
 */


#include <linux/linkage.h>
#include <asm/asm.h>

#define dst a0
#define value a1
#define num a2

#define ivl a3
#define dst_ptr a5

#define ELEM_LMUL_SETTING m8
#define vdata v0

/* void *memset(void *, int, size_t) */
SYM_FUNC_START(__memset)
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
SYM_FUNC_END(__memset)
SYM_FUNC_ALIAS_WEAK(memset, __memset)
SYM_FUNC_ALIAS(__pi_memset, __memset)
SYM_FUNC_ALIAS(__pi___memset, __memset)
