/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_ARM64_UNWIND_SFRAME_H
#define _ASM_ARM64_UNWIND_SFRAME_H

#include <linux/module.h>
#include <linux/sframe.h>
#include <asm/sections.h>

static __always_inline bool sframe_is_kernel_ip_valid(unsigned long ip)
{
	if (__is_kernel_text(ip) || is_kernel_inittext(ip))
		return true;

	/* .exit.text is retained in vmlinux on arm64. */
	if (ip >= (unsigned long)__exittext_begin &&
	    ip < (unsigned long)__exittext_end)
		return true;

	/*
	 * .rodata.text is never executed from the kernel mapping, but it still
	 * has sframe data.
	 */
	if (ip >= (unsigned long)_srodatatext &&
	    ip < (unsigned long)_erodatatext)
		return true;

	return false;
}

#define sframe_is_kernel_ip_valid sframe_is_kernel_ip_valid

#endif /* _ASM_ARM64_UNWIND_SFRAME_H */
