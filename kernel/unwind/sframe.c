// SPDX-License-Identifier: GPL-2.0
/*
 * Kernel sframe access functions
 */

#define pr_fmt(fmt)	"sframe: " fmt

#include <linux/mm.h>
#include <linux/overflow.h>
#include <linux/string_helpers.h>
#include <linux/sframe.h>
#include <asm/sections.h>

#include "sframe.h"

static bool sframe_init __ro_after_init;
struct sframe_section kernel_sfsec __ro_after_init;

static int sframe_read_header(struct sframe_section *sec)
{
	unsigned long header_end, fdes_start, fdes_end, fdes_size, fres_start, fres_end;
	struct sframe_header *shdr;
	unsigned int num_fdes;

	if (check_add_overflow(sec->sframe_start, sizeof(struct sframe_header), &header_end) ||
	    header_end >= sec->sframe_end) {
		pr_debug("header struct doesn't fit in section\n");
		return -EINVAL;
	}

	shdr = (struct sframe_header *)sec->sframe_start;

	if (shdr->preamble.magic != SFRAME_MAGIC ||
	    shdr->preamble.version != SFRAME_VERSION_3 ||
	    !(shdr->preamble.flags & SFRAME_F_FDE_SORTED) ||
	    !(shdr->preamble.flags & SFRAME_F_FDE_FUNC_START_PCREL) ||
	    shdr->auxhdr_len) {
		pr_debug("bad/unsupported sframe header\n");
		return -EINVAL;
	}

	if (!shdr->num_fdes || !shdr->num_fres) {
		pr_debug("no fde/fre entries\n");
		return -EINVAL;
	}

	num_fdes = shdr->num_fdes;
	if (check_mul_overflow(num_fdes, sizeof(struct sframe_fde_v3), &fdes_size) ||
	    check_add_overflow(header_end, shdr->fdes_off, &fdes_start) ||
	    check_add_overflow(fdes_start, fdes_size, &fdes_end) ||
	    check_add_overflow(header_end, shdr->fres_off, &fres_start) ||
	    check_add_overflow(fres_start, shdr->fre_len, &fres_end) ||
	    fres_start < fdes_end || fres_end > sec->sframe_end) {
		pr_debug("inconsistent fde/fre offsets\n");
		return -EINVAL;
	}

	sec->num_fdes		= num_fdes;
	sec->fdes_start		= fdes_start;
	sec->fres_start		= fres_start;
	sec->fres_end		= fres_end;

	sec->ra_off		= shdr->cfa_fixed_ra_offset;
	sec->fp_off		= shdr->cfa_fixed_fp_offset;

	return 0;
}

void __init init_sframe_table(void)
{
	kernel_sfsec.sframe_start	= (unsigned long)__start_sframe;
	kernel_sfsec.sframe_end		= (unsigned long)__end_sframe;

	if (sframe_read_header(&kernel_sfsec)) {
		pr_warn("invalid vmlinux SFrame header\n");
		return;
	}

	sframe_init = true;
}
