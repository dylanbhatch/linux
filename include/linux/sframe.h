/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_SFRAME_H
#define _LINUX_SFRAME_H

#include <linux/elf.h>
#include <linux/init.h>
#include <linux/unwind_types.h>

#include <asm-generic/module.h>

#ifdef CONFIG_UNWIND_SFRAME_LOOKUP

struct sframe_section {
	unsigned long	sframe_start;
	unsigned long	sframe_end;

	unsigned long	fdes_start;
	unsigned long	fres_start;
	unsigned long	fres_end;
	unsigned int	num_fdes;
	bool		fdes_sorted;

	signed char	ra_off;
	signed char	fp_off;
};

extern struct sframe_section kernel_sfsec __ro_after_init;

void __init init_sframe_table(void);
void sframe_module_init(struct module *mod, void *addr, unsigned int size);

extern int sframe_find(unsigned long ip, struct unwind_frame *frame);

#else /* !CONFIG_UNWIND_SFRAME_LOOKUP */

static inline void __init init_sframe_table(void) {}
static inline void sframe_module_init(struct module *mod, void *addr, unsigned int size) {}

static inline int sframe_find(unsigned long ip, struct unwind_frame *frame) { return -EINVAL; }

#endif /* CONFIG_UNWIND_SFRAME_LOOKUP */

#endif /* _LINUX_SFRAME_H */
