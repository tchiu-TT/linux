// SPDX-License-Identifier: GPL-2.0-only
/*
 * libgcc population-count helpers.
 *
 * When the kernel is built with autovectorization enabled, GCC's loop idiom
 * recognition can turn open-coded bit-counting loops into calls to the libgcc
 * __popcount*2 helpers. The kernel does not link against libgcc, so provide
 * them here.
 *
 * These forward to __sw_hweight*(), which are plain arithmetic implementations
 * in lib/hweight.c and therefore cannot recurse back into these helpers.
 */
#include <linux/export.h>
#include <linux/types.h>
#include <linux/bitops.h>

int __popcountsi2(u32 val);
int __popcountdi2(u64 val);

int __popcountsi2(u32 val)
{
	return __sw_hweight32(val);
}
EXPORT_SYMBOL(__popcountsi2);

int __popcountdi2(u64 val)
{
	return __sw_hweight64(val);
}
EXPORT_SYMBOL(__popcountdi2);
