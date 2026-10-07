/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _SFRAME_DEBUG_H
#define _SFRAME_DEBUG_H

#include <linux/container_of.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/sframe.h>
#include <linux/stddef.h>
#include "sframe.h"

#ifdef CONFIG_MODULES

#define objname(sec) ((sec) == &kernel_sfsec					\
		     ? "vmlinux"						\
		     : container_of((sec), struct module, sframe_sec)->name)

#else

#define objname(...) "vmlinux"

#endif

#define dbg_sec(sec, fmt, ...)						\
	pr_debug("(%s): " fmt, objname(sec), ##__VA_ARGS__)

static __always_inline void dbg_print_header(struct sframe_section *sec)
{
	unsigned long fdes_end;

	fdes_end = sec->fdes_start + (sec->num_fdes * sizeof(struct sframe_fde_v3));

	dbg_sec(sec, "SEC:0x%lx-0x%lx fdes:0x%lx-0x%lx fres:0x%lx-0x%lx ra_off:%d fp_off:%d\n",
		sec->sframe_start, sec->sframe_end, sec->fdes_start, fdes_end, sec->fres_start,
		sec->fres_end, sec->ra_off, sec->fp_off);
}

#endif /* _SFRAME_DEBUG_H */
