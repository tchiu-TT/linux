// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2012 ARM Ltd.
 * Author: Catalin Marinas <catalin.marinas@arm.com>
 * Copyright (C) 2017 Linaro Ltd. <ard.biesheuvel@linaro.org>
 * Copyright (C) 2021 SiFive
 */
#include <linux/compiler.h>
#include <linux/irqflags.h>
#include <linux/percpu.h>
#include <linux/preempt.h>
#include <linux/types.h>
#include <linux/kvm_types.h>
#include <linux/debugfs.h>
#include <linux/printk.h>
#include <linux/seq_file.h>
#include <linux/atomic.h>

#include <asm/vector.h>
#include <asm/kvm_vcpu_vector.h>
#include <asm/switch_to.h>
#include <asm/simd.h>
#ifdef CONFIG_RISCV_ISA_V_PREEMPTIVE
#include <asm/asm-prototypes.h>
#endif

static void (* __rcu kvm_flush_vector_ctx_callback)(void);

void kvm_riscv_register_vctx_callback(void (*func)(void))
{
	if (WARN_ON_ONCE(rcu_access_pointer(kvm_flush_vector_ctx_callback)))
		return;

	rcu_assign_pointer(kvm_flush_vector_ctx_callback, func);
}
EXPORT_SYMBOL_GPL(kvm_riscv_register_vctx_callback);

void kvm_riscv_unregister_vctx_callback(void)
{
	rcu_assign_pointer(kvm_flush_vector_ctx_callback, NULL);
	synchronize_rcu();
}
EXPORT_SYMBOL_GPL(kvm_riscv_unregister_vctx_callback);


static inline void riscv_v_start(u32 flags)
{
	int orig;

	orig = riscv_v_flags();
	BUG_ON((orig & flags) != 0);
	riscv_v_flags_set(orig | flags);
	barrier();
}

static inline void riscv_v_stop(u32 flags)
{
	int orig;

	barrier();
	orig = riscv_v_flags();
	BUG_ON((orig & flags) == 0);
	riscv_v_flags_set(orig & ~flags);
}

/*
 * Claim ownership of the CPU vector context for use by the calling context.
 *
 * The caller may freely manipulate the vector context metadata until
 * put_cpu_vector_context() is called.
 */
void get_cpu_vector_context(void)
{
	/*
	 * disable softirqs so it is impossible for softirqs to nest
	 * get_cpu_vector_context() when kernel is actively using Vector.
	 */
	if (!IS_ENABLED(CONFIG_PREEMPT_RT)) {
		if (!irqs_disabled())
			local_bh_disable();
	} else {
		preempt_disable();
	}

	riscv_v_start(RISCV_KERNEL_MODE_V);
}
EXPORT_SYMBOL_FOR_KVM(get_cpu_vector_context);

/*
 * Release the CPU vector context.
 *
 * Must be called from a context in which get_cpu_vector_context() was
 * previously called, with no call to put_cpu_vector_context() in the
 * meantime.
 */
void put_cpu_vector_context(void)
{
	riscv_v_stop(RISCV_KERNEL_MODE_V);

	if (!IS_ENABLED(CONFIG_PREEMPT_RT)) {
		if (!irqs_disabled())
			local_bh_enable();
	} else {
		preempt_enable();
	}
}
EXPORT_SYMBOL_FOR_KVM(put_cpu_vector_context);

static void __riscv_flush_vector_context(void)
{
	void (*vcpu_flush_v_callback)(void);

	if (riscv_v_flags() & RISCV_V_VCPU_CTX) {
		rcu_read_lock();
		vcpu_flush_v_callback = rcu_dereference(kvm_flush_vector_ctx_callback);
		vcpu_flush_v_callback();
		rcu_read_unlock();
		return;
	}

	riscv_v_vstate_save(&current->thread.vstate, task_pt_regs(current));
	riscv_v_vstate_set_restore(current, task_pt_regs(current));
}

#ifdef CONFIG_RISCV_ISA_V_PREEMPTIVE
static __always_inline u32 *riscv_v_flags_ptr(void)
{
	return &current->thread.riscv_v_flags;
}

static inline void riscv_preempt_v_set_dirty(void)
{
	*riscv_v_flags_ptr() |= RISCV_PREEMPT_V_DIRTY;
}

static inline void riscv_preempt_v_reset_flags(void)
{
	*riscv_v_flags_ptr() &= ~(RISCV_PREEMPT_V_DIRTY | RISCV_PREEMPT_V_NEED_RESTORE);
}

static inline void riscv_v_ctx_depth_inc(void)
{
	*riscv_v_flags_ptr() += RISCV_V_CTX_UNIT_DEPTH;
}

static inline void riscv_v_ctx_depth_dec(void)
{
	*riscv_v_flags_ptr() -= RISCV_V_CTX_UNIT_DEPTH;
}

static inline u32 riscv_v_ctx_get_depth(void)
{
	return *riscv_v_flags_ptr() & RISCV_V_CTX_DEPTH_MASK;
}

static int riscv_v_stop_kernel_context(void)
{
	if (riscv_v_ctx_get_depth() != 0 || !riscv_preempt_v_started(current))
		return 1;

	riscv_preempt_v_clear_dirty(current);
	riscv_v_stop(RISCV_PREEMPT_V);
	return 0;
}

static int riscv_v_start_kernel_context(void)
{
	struct __riscv_v_ext_state *kvstate;

	kvstate = &current->thread.kernel_vstate;
	if (!kvstate->datap)
		return -ENOENT;

	if (riscv_preempt_v_started(current)) {
		WARN_ON(riscv_v_ctx_get_depth() == 0);
		get_cpu_vector_context();
		if (riscv_preempt_v_dirty(current)) {
			riscv_v_enable();
			__riscv_v_vstate_save(kvstate, kvstate->datap);
			riscv_v_disable();
			riscv_preempt_v_clear_dirty(current);
		}
		riscv_preempt_v_set_restore(current);
		return 0;
	}

	/* Transfer the ownership of V from user to kernel, then save */
	get_cpu_vector_context();
	__riscv_flush_vector_context();
	put_cpu_vector_context();
	riscv_v_start(RISCV_PREEMPT_V);
	return 0;
}

/*
 * Autovectorized kernel code may keep live values in v0-v7 (plus vl/vtype/
 * vstart/vcsr) at any point, so every trap that can interrupt it has to
 * preserve them in its own pt_regs. Exceptions still do this eagerly. On the
 * hard-irq path the save is deferred instead: VS is turned off at entry and
 * the frame becomes the "lazy owner" in thread_info.riscv_v_lazy. The first
 * vector instruction executed while the window is open traps into
 * riscv_v_lazy_trap(), which saves the still-live vregs into the owner frame
 * (not the trapping frame) and re-enables V. Traps taken inside the window
 * keep VS off and point at the owner, so a vector use at any nesting level
 * lands in the right frame. The window never survives a context switch, so
 * a per-task owner is the same as a per-cpu one.
 *
 * Everything here runs with VS off and so is built without autovectorization.
 */
#define RISCV_V_FRAME_SAVED	BIT(0)	/* v0-v7 + vcsrs saved in this frame */
#define RISCV_V_FRAME_LAZY	BIT(1)	/* hardirq frame owning a lazy window */
#define RISCV_V_FRAME_NESTED	BIT(2)	/* trap taken inside a lazy window */

static __always_inline struct pt_regs *riscv_v_lazy_owner(void)
{
	return (struct pt_regs *)(current_thread_info()->riscv_v_lazy &
				  ~(unsigned long)RISCV_V_LAZY_HARDIRQ);
}

static __always_inline void riscv_v_lazy_set_owner(struct pt_regs *regs)
{
	current_thread_info()->riscv_v_lazy = (unsigned long)regs;
}

#ifdef CONFIG_DEBUG_FS
enum {
	RISCV_V_LAZY_OPENED,		/* hardirq frames that deferred the save */
	RISCV_V_LAZY_UNTOUCHED,		/* ... and returned without any V use */
	RISCV_V_LAZY_TRAP_HARDIRQ,	/* closed by a V insn in hardirq */
	RISCV_V_LAZY_TRAP_OTHER,	/* closed by a V insn in softirq/irq exit */
	RISCV_V_LAZY_SWITCH,		/* closed by a context switch */
	RISCV_V_LAZY_KVSTATE,		/* closed to restore preempt_v state */
	RISCV_V_LAZY_NR_STATS,
};

static const char * const riscv_v_lazy_stat_names[] = {
	"opened", "untouched", "trap_hardirq", "trap_other", "switch", "kvstate",
};

static DEFINE_PER_CPU(unsigned long [RISCV_V_LAZY_NR_STATS], riscv_v_lazy_stats);

#define riscv_v_lazy_stat(i)	this_cpu_inc(riscv_v_lazy_stats[i])

/* vector instructions that hit a lazy window in hardirq, by address */
#define RISCV_V_LAZY_NR_SITES	128
static struct {
	unsigned long epc;
	unsigned long ra;
	atomic_long_t count;
} riscv_v_lazy_sites[RISCV_V_LAZY_NR_SITES];

/* returns true the first time a site is seen */
static bool riscv_v_lazy_record_site(struct pt_regs *regs)
{
	int i;

	for (i = 0; i < RISCV_V_LAZY_NR_SITES; i++) {
		unsigned long epc = READ_ONCE(riscv_v_lazy_sites[i].epc);

		if (!epc && !cmpxchg(&riscv_v_lazy_sites[i].epc, 0, regs->epc)) {
			riscv_v_lazy_sites[i].ra = regs->ra;
			atomic_long_inc(&riscv_v_lazy_sites[i].count);
			return true;
		}
		if (READ_ONCE(riscv_v_lazy_sites[i].epc) == regs->epc) {
			atomic_long_inc(&riscv_v_lazy_sites[i].count);
			return false;
		}
	}
	return false;
}

static int riscv_v_lazy_show(struct seq_file *m, void *v)
{
	int cpu, i;

	for (i = 0; i < RISCV_V_LAZY_NR_STATS; i++) {
		unsigned long sum = 0;

		for_each_possible_cpu(cpu)
			sum += per_cpu(riscv_v_lazy_stats, cpu)[i];
		seq_printf(m, "%-14s %lu\n", riscv_v_lazy_stat_names[i], sum);
	}
	seq_puts(m, "\nhardirq V users (count site caller):\n");
	for (i = 0; i < RISCV_V_LAZY_NR_SITES; i++) {
		unsigned long epc = READ_ONCE(riscv_v_lazy_sites[i].epc);

		if (!epc)
			break;
		seq_printf(m, "%10ld %pS %pS\n",
			   atomic_long_read(&riscv_v_lazy_sites[i].count),
			   (void *)epc, (void *)riscv_v_lazy_sites[i].ra);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(riscv_v_lazy);

static int __init riscv_v_lazy_debugfs_init(void)
{
	if (has_vector())
		debugfs_create_file("riscv_v_lazy", 0400, NULL, NULL, &riscv_v_lazy_fops);
	return 0;
}
late_initcall(riscv_v_lazy_debugfs_init);
#else
#define riscv_v_lazy_stat(i)			do {} while (0)
static inline bool riscv_v_lazy_record_site(struct pt_regs *regs) { return true; }
#endif

/* Called with VS on */
static __always_inline void riscv_v_frame_save(struct pt_regs *regs)
{
	unsigned long vl;

	regs->vstart = csr_read(CSR_VSTART);
	regs->vtype = csr_read(CSR_VTYPE);
	regs->vl = csr_read(CSR_VL);
	regs->vcsr = csr_read(CSR_VCSR);
	csr_write(CSR_VSTART, 0);

	asm volatile (
		".option push\n\t"
		".option arch, +zve32x\n\t"
		"vsetvli	%0, x0, e8, m8, ta, ma\n\t"
		"vse8.v		v0, (%1)\n\t"
		".option pop\n\t"
		: "=&r" (vl) : "r" (regs->scratchpad) : "memory");

	regs->vflags |= RISCV_V_FRAME_SAVED;
}

/* Called with VS on */
static __always_inline void riscv_v_frame_restore(struct pt_regs *regs)
{
	unsigned long vl;

	asm volatile (
		".option push\n\t"
		".option arch, +zve32x\n\t"
		"vsetvli	%0, x0, e8, m8, ta, ma\n\t"
		"vle8.v		v0, (%1)\n\t"
		".option pop\n\t"
		: "=&r" (vl) : "r" (regs->scratchpad) : "memory");

	asm volatile (
		".option push\n\t"
		".option arch, +zve32x\n\t"
		"vsetvl	 x0, %2, %1\n\t"
		".option pop\n\t"
		"csrw	" __stringify(CSR_VSTART) ", %0\n\t"
		: : "r" (regs->vstart), "r" (regs->vtype), "r" (regs->vl));

	csr_write(CSR_VCSR, regs->vcsr);
}

/* Close the lazy window of @owner: save its live vregs and turn V back on */
static __always_inline void riscv_v_lazy_close(struct pt_regs *owner)
{
	csr_set(CSR_STATUS, SR_VS_INITIAL);
	riscv_v_frame_save(owner);
	riscv_v_lazy_set_owner(NULL);
}

/* Called from __switch_to_vector() when switching out inside a lazy window */
notrace void riscv_v_lazy_flush(void)
{
	struct pt_regs *owner = riscv_v_lazy_owner();

	if (owner) {
		riscv_v_lazy_close(owner);
		riscv_v_lazy_stat(RISCV_V_LAZY_SWITCH);
	}
}

static __always_inline u32 riscv_v_fetch_kernel_insn(unsigned long epc)
{
	u32 insn = *(u16 *)epc;

	if (GET_INSN_LENGTH(insn) == 4)
		insn |= (u32)*(u16 *)(epc + 2) << 16;
	return insn;
}

/*
 * Illegal-instruction trap from the kernel: returns true if it was a vector
 * instruction hitting a lazy window, in which case the window is closed and
 * the instruction is retried with V on.
 */
asmlinkage notrace bool riscv_v_lazy_trap(struct pt_regs *regs)
{
	struct pt_regs *owner = riscv_v_lazy_owner();

	if (!(regs->vflags & RISCV_V_FRAME_NESTED) || !owner ||
	    WARN_ON_ONCE(owner != regs->vowner))
		return false;

	if (!insn_is_vector(riscv_v_fetch_kernel_insn(regs->epc)))
		return false;

	/* insn_is_vector() is out of line; don't save twice if it got closed */
	if (riscv_v_lazy_owner() != owner)
		return true;
	riscv_v_lazy_close(owner);

	if (!in_hardirq()) {
		riscv_v_lazy_stat(RISCV_V_LAZY_TRAP_OTHER);
		return true;
	}

	riscv_v_lazy_stat(RISCV_V_LAZY_TRAP_HARDIRQ);
	if (riscv_v_lazy_record_site(regs)) {
		/*
		 * This trap may hit printk or a console driver with its locks
		 * held (and without irqentry_nmi_enter()), so only store the
		 * report and let the console output happen later.
		 */
		printk_deferred_enter();
		pr_warn("riscv: vector instruction at %pS (ra %pS) in hardirq forces a V context save, avoid vector code in hardirq handlers\n",
			(void *)regs->epc, (void *)regs->ra);
		dump_stack();
		printk_deferred_exit();
	}
	return true;
}

/* low-level V context handling code, called with irq disabled */
asmlinkage notrace void riscv_v_context_nesting_start(struct pt_regs *regs)
{
	struct pt_regs *owner = riscv_v_lazy_owner();
	unsigned long vs;
	int depth;

	regs->vflags = 0;
	vs = regs->status & SR_VS;

	if (owner && !user_mode(regs)) {
		/*
		 * The interrupted code runs inside a lazy window: nothing of
		 * its own is live in V, and the vregs still belong to the
		 * owner. Keep V off so any use here saves them to the owner.
		 */
		WARN_ON_ONCE(vs != SR_VS_OFF);
		regs->vflags = RISCV_V_FRAME_NESTED;
		regs->vowner = owner;
		csr_clear(CSR_STATUS, SR_VS);
		return;
	}

	if (regs->cause == EXC_SYSCALL || vs == SR_VS_INITIAL || vs == SR_VS_OFF)
		return;

	if (riscv_preempt_v_started(current)) {
		depth = riscv_v_ctx_get_depth();
		if (depth == 0 && __riscv_v_vstate_check(regs->status, DIRTY))
			riscv_preempt_v_set_dirty();

		riscv_v_ctx_depth_inc();
	}

	if (regs->cause & CAUSE_IRQ_FLAG) {
		regs->vflags = RISCV_V_FRAME_LAZY;
		riscv_v_lazy_set_owner(regs);
		csr_clear(CSR_STATUS, SR_VS);
		riscv_v_lazy_stat(RISCV_V_LAZY_OPENED);
		return;
	}

	riscv_v_frame_save(regs);
	csr_clear(CSR_STATUS, SR_VS_CLEAN);
}

asmlinkage notrace void riscv_v_context_nesting_end(struct pt_regs *regs)
{
	struct __riscv_v_ext_state *vstate = &current->thread.kernel_vstate;
	u32 depth;

	WARN_ON(!irqs_disabled());

	if (regs->vflags & RISCV_V_FRAME_NESTED) {
		/*
		 * If the window got closed while we were here, V is live
		 * again and the interrupted code must resume with it on.
		 */
		if (riscv_v_lazy_owner() != regs->vowner)
			riscv_v_vstate_init(regs);
		return;
	}

	if (!(regs->vflags & (RISCV_V_FRAME_SAVED | RISCV_V_FRAME_LAZY)))
		return;

	if (riscv_preempt_v_started(current)) {
		riscv_v_ctx_depth_dec();
		depth = riscv_v_ctx_get_depth();
		if (depth == 0 && riscv_preempt_v_restore(current)) {
			/* restoring kernel_vstate clobbers vl/vtype, save first */
			if (riscv_v_lazy_owner() == regs) {
				riscv_v_lazy_close(regs);
				riscv_v_lazy_stat(RISCV_V_LAZY_KVSTATE);
			}
			riscv_v_enable();
			__riscv_v_vstate_restore(vstate, vstate->datap);
			riscv_v_disable();
			__riscv_v_vstate_clean(regs);
			riscv_preempt_v_reset_flags();
		}
	}

	if (riscv_v_lazy_owner() == regs) {
		/* V was never touched: vregs are intact, sret turns VS back on */
		riscv_v_lazy_set_owner(NULL);
		riscv_v_lazy_stat(RISCV_V_LAZY_UNTOUCHED);
		return;
	}

	if (regs->vflags & RISCV_V_FRAME_SAVED)
		riscv_v_frame_restore(regs);
}
#else
#define riscv_v_start_kernel_context()		(-ENOENT)
#define riscv_v_stop_kernel_context()		(-ENOENT)
#endif /* CONFIG_RISCV_ISA_V_PREEMPTIVE */

/*
 * kernel_vector_begin(): obtain the CPU vector registers for use by the calling
 * context
 *
 * Must not be called unless may_use_simd() returns true.
 * Task context in the vector registers is saved back to memory as necessary.
 *
 * A matching call to kernel_vector_end() must be made before returning from the
 * calling context.
 *
 * The caller may freely use the vector registers until kernel_vector_end() is
 * called.
 */
void kernel_vector_begin(void)
{
	if (WARN_ON(!(has_vector() || has_xtheadvector())))
		return;

	BUG_ON(!may_use_simd());

	if (riscv_v_start_kernel_context()) {
		get_cpu_vector_context();
		__riscv_flush_vector_context();
	}

	riscv_v_enable();
}
EXPORT_SYMBOL_GPL(kernel_vector_begin);

/*
 * kernel_vector_end(): give the CPU vector registers back to the current task
 *
 * Must be called from a context in which kernel_vector_begin() was previously
 * called, with no call to kernel_vector_end() in the meantime.
 *
 * The caller must not use the vector registers after this function is called,
 * unless kernel_vector_begin() is called again in the meantime.
 */
void kernel_vector_end(void)
{
	if (WARN_ON(!(has_vector() || has_xtheadvector())))
		return;

	riscv_v_disable();

	if (riscv_v_stop_kernel_context())
		put_cpu_vector_context();
}
EXPORT_SYMBOL_GPL(kernel_vector_end);
