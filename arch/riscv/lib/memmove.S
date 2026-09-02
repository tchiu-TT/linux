/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2022 Michael T. Kloos <michael@michaelkloos.com>
 */

#include <linux/linkage.h>
#include <asm/asm.h>

#ifndef MEMMOVE
# define MEMMOVE memmove
#endif

#define dst a0
#define src a1
#define num a2

#define ivl a3
#define dst_ptr a4
#define diff a5

#define ELEM_LMUL_SETTING m8
#define vdata v0

SYM_FUNC_START(__memmove)
	/* There is nothing to do if we are copying zero bytes or DST == SRC.  */
	beqz num, .Ldone
	sub diff, dst, src
	beqz diff, .Ldone

	/* If (unsigned)(dst - src) < num, then we have an overlap scenario that
	   requires a backward copy loop.  Otherwise, we can use a faster forward
	   copy loop.  */
	bltu diff, num, .Ldo_backward_loop

	mv dst_ptr, dst

.Lforward_copy_loop:
	vsetvli ivl, num, e8, ELEM_LMUL_SETTING, ta, ma
	vle8.v vdata, (src)
	sub num, num, ivl
	add src, src, ivl
	vse8.v vdata, (dst_ptr)
	add dst_ptr, dst_ptr, ivl
	bnez num, .Lforward_copy_loop
.Ldone:
	ret

.Ldo_backward_loop:
	add src, src, num
	add dst_ptr, dst, num

.Lbackward_copy_loop:
	vsetvli ivl, num, e8, ELEM_LMUL_SETTING, ta, ma
	sub src, src, ivl
	sub dst_ptr, dst_ptr, ivl
	vle8.v vdata, (src)
	sub num, num, ivl
	vse8.v vdata, (dst_ptr)
	bnez num, .Lbackward_copy_loop
	ret

SYM_FUNC_END(__memmove)
SYM_FUNC_ALIAS_WEAK(memmove, __memmove)
SYM_FUNC_ALIAS(__pi_memmove, __memmove)
SYM_FUNC_ALIAS(__pi___memmove, __memmove)
