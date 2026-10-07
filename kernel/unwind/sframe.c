// SPDX-License-Identifier: GPL-2.0
/*
 * Kernel sframe access functions
 */

#define pr_fmt(fmt)	"sframe: " fmt

#include <linux/mm.h>
#include <linux/overflow.h>
#include <linux/rcupdate.h>
#include <linux/string_helpers.h>
#include <linux/sframe.h>
#include <linux/sort.h>
#include <linux/unaligned.h>
#include <linux/unwind_types.h>
#include <linux/kallsyms.h>
#include <asm/kprobes.h>
#include <asm/sections.h>
#include <asm/unwind_sframe.h>

#include "sframe.h"
#include "sframe_debug.h"

static bool sframe_init __ro_after_init;
struct sframe_section kernel_sfsec __ro_after_init;

struct sframe_fde_internal {
	unsigned long	func_addr;
	u32		func_size;
	u32		fda_off;
	u32		fres_off;
	u32		fres_num;
	u8		info;
	u8		info2;
	u8		rep_size;
};

struct sframe_fre_internal {
	unsigned int	size;
	u32		ip_off;
	s32		cfa_off;
	s32		ra_off;
	s32		fp_off;
	u8		info;
	unsigned long	dw_addr;
	unsigned char	dw_count;
	unsigned char	dw_size;
};

#ifndef sframe_is_kernel_ip_valid

static __always_inline bool sframe_is_kernel_ip_valid(unsigned long ip)
{
	return __is_kernel_text(ip) || is_kernel_inittext(ip);
}

#endif

#ifdef CONFIG_MODULES

static __always_inline bool sframe_is_sec_module_ip_valid(struct sframe_section *sec,
							  unsigned long ip)
{
	struct module *mod = container_of(sec, struct module, sframe_sec);

	return within_module_mem_type(ip, mod, MOD_TEXT) ||
		within_module_mem_type(ip, mod, MOD_INIT_TEXT);
}

#else

static __always_inline bool sframe_is_sec_module_ip_valid(struct sframe_section *sec,
							  unsigned long ip)
{
	return false;
}

#endif

static __always_inline bool is_sec_ip_valid(struct sframe_section *sec,
					    unsigned long ip)
{
	if (sec == &kernel_sfsec)
		return sframe_is_kernel_ip_valid(ip);

	return sframe_is_sec_module_ip_valid(sec, ip);
}

static __always_inline unsigned char fre_type_to_size(unsigned char fre_type)
{
	if (fre_type > 2)
		return 0;
	return 1 << fre_type;
}

static __always_inline unsigned char dataword_size_enum_to_size(unsigned char dataword_size)
{
	if (dataword_size > 2)
		return 0;
	return 1 << dataword_size;
}

static __always_inline int __read_fde(struct sframe_section *sec,
				      unsigned int fde_num,
				      struct sframe_fde_internal *fde)
{
	unsigned long fde_addr, fda_addr, fres_addr, func_addr;
	struct sframe_fde_v3 *_fde;
	struct sframe_fda_v3 *_fda;
	u32 fres_off;

	fde_addr = sec->fdes_start + (fde_num * sizeof(struct sframe_fde_v3));
	_fde = (struct sframe_fde_v3 *)fde_addr;

	func_addr = fde_addr + _fde->func_start_off;
	if (!is_sec_ip_valid(sec, func_addr))
		return -EINVAL;

	if (check_add_overflow(sec->fres_start, _fde->fres_off, &fda_addr) ||
	    check_add_overflow(fda_addr, sizeof(struct sframe_fda_v3), &fres_addr) ||
	    check_add_overflow(_fde->fres_off, (u32)sizeof(struct sframe_fda_v3), &fres_off) ||
	    fres_addr > sec->fres_end)
		return -EINVAL;
	_fda = (struct sframe_fda_v3 *)fda_addr;

	fde->func_addr	= func_addr;
	fde->func_size	= _fde->func_size;
	fde->fda_off	= _fde->fres_off;
	fde->fres_off	= fres_off;
	fde->fres_num	= _fda->fres_num;
	fde->info	= _fda->info;
	fde->info2	= _fda->info2;
	fde->rep_size	= _fda->rep_size;

	return 0;
}

static __always_inline int __find_fde(struct sframe_section *sec,
				      unsigned long ip,
				      struct sframe_fde_internal *fde)
{
	unsigned long func_addr_low = 0, func_addr_high = ULONG_MAX;
	struct sframe_fde_v3 *first, *low, *high, *found = NULL;
	int ret;

	if (!sec->fdes_sorted)
		return -EINVAL;

	first = (void *)sec->fdes_start;
	low = first;
	high = first + sec->num_fdes - 1;

	while (low <= high) {
		struct sframe_fde_v3 *mid;
		s64 func_off;
		unsigned long func_addr;

		mid = low + ((high - low) / 2);

		func_off = get_unaligned((s64 *)mid);
		func_addr = (unsigned long)mid + func_off;

		if (ip >= func_addr) {
			if (func_addr < func_addr_low)
				return -EFAULT;

			func_addr_low = func_addr;

			found = mid;
			low = mid + 1;
		} else {
			if (func_addr > func_addr_high)
				return -EFAULT;

			func_addr_high = func_addr;

			high = mid - 1;
		}
	}

	if (!found)
		return -EINVAL;

	ret = __read_fde(sec, found - first, fde);
	if (ret)
		return ret;

	/* make sure it's not in a gap */
	if (ip < fde->func_addr || ip - fde->func_addr >= fde->func_size)
		return -EINVAL;

	return 0;
}

#define ____GET_AND_INC(to, from, type)					\
({									\
	type __to;							\
	(__to) = get_unaligned((type *)(from));				\
	from += sizeof(__to);						\
	to = __to;							\
})

#define __GET_AND_INC(to, from, size, u_or_s)			\
({								\
	switch (size) {						\
	case 1:							\
		____GET_AND_INC(to, from, u_or_s##8);		\
		break;						\
	case 2:							\
		____GET_AND_INC(to, from, u_or_s##16);		\
		break;						\
	case 4:							\
		____GET_AND_INC(to, from, u_or_s##32);		\
		break;						\
	default:						\
		return -EFAULT;					\
	}							\
})

#define GET_UNSIGNED_AND_INC(to, from, size)			\
	__GET_AND_INC(to, from, size, u)

#define GET_SIGNED_AND_INC(to, from, size)			\
	__GET_AND_INC(to, from, size, s)

#define GET_AND_INC(to, from, size)				\
	_Generic(to,						\
		 u8 :	GET_UNSIGNED_AND_INC(to, from, size),	\
		 u16 :	GET_UNSIGNED_AND_INC(to, from, size),	\
		 u32 :	GET_UNSIGNED_AND_INC(to, from, size),	\
		 u64 :	GET_UNSIGNED_AND_INC(to, from, size),	\
		 s8 :	GET_SIGNED_AND_INC(to, from, size),	\
		 s16 :	GET_SIGNED_AND_INC(to, from, size),	\
		 s32 :	GET_SIGNED_AND_INC(to, from, size),	\
		 s64 :	GET_SIGNED_AND_INC(to, from, size))

static __always_inline int
__read_default_fre_datawords(struct sframe_section *sec,
			     struct sframe_fde_internal *fde,
			     struct sframe_fre_internal *fre)
{
	unsigned char dataword_count = fre->dw_count;
	unsigned char dataword_size = fre->dw_size;
	unsigned long cur = fre->dw_addr;
	s32 cfa_off, ra_off, fp_off;

	GET_AND_INC(cfa_off, cur, dataword_size);
	dataword_count--;

	ra_off = sec->ra_off;
	if (!ra_off && dataword_count) {
		dataword_count--;
		GET_AND_INC(ra_off, cur, dataword_size);
	}

	fp_off = sec->fp_off;
	if (!fp_off && dataword_count) {
		dataword_count--;
		GET_AND_INC(fp_off, cur, dataword_size);
	}

	if (dataword_count)
		return -EFAULT;

	fre->cfa_off	= cfa_off;
	fre->ra_off	= ra_off;
	fre->fp_off	= fp_off;

	return 0;
}

static __always_inline int
__read_fre_datawords(struct sframe_section *sec,
		     struct sframe_fde_internal *fde,
		     struct sframe_fre_internal *fre)
{
	unsigned char fde_type = SFRAME_V3_FDE_TYPE(fde->info2);
	unsigned char dataword_count = fre->dw_count;

	if (!dataword_count) {
		/* A FRE without data words indicates an outermost frame. */
		fre->cfa_off	= 0;
		fre->ra_off	= 0;
		fre->fp_off	= 0;

		return 0;
	}

	switch (fde_type) {
	case SFRAME_FDE_TYPE_DEFAULT:
		return __read_default_fre_datawords(sec, fde, fre);
	/* Flexible FDEs not supported */
	default:
		return -EFAULT;
	}
}

static __always_inline int __read_fre(struct sframe_section *sec,
				      struct sframe_fde_internal *fde,
				      unsigned long fre_addr,
				      struct sframe_fre_internal *fre)
{
	unsigned char fde_type = SFRAME_V3_FDE_TYPE(fde->info2);
	unsigned char fde_pctype = SFRAME_V3_FDE_PCTYPE(fde->info);
	unsigned char fre_type = SFRAME_V3_FDE_FRE_TYPE(fde->info);
	unsigned char dataword_count, dataword_size;
	unsigned long cur = fre_addr;
	unsigned char addr_size;
	u32 ip_off;
	u8 info;

	addr_size = fre_type_to_size(fre_type);
	if (!addr_size)
		return -EFAULT;

	if (fre_addr + addr_size + 1 > sec->fres_end ||
	    fre_addr + addr_size + 1 < fre_addr)
		return -EFAULT;

	GET_AND_INC(ip_off, cur, addr_size);
	if (fde_pctype == SFRAME_FDE_PCTYPE_INC && ip_off > fde->func_size)
		return -EFAULT;

	GET_AND_INC(info, cur, 1);
	dataword_count = SFRAME_V3_FRE_DATAWORD_COUNT(info);
	dataword_size  = dataword_size_enum_to_size(SFRAME_V3_FRE_DATAWORD_SIZE(info));
	if (!dataword_size)
		return -EFAULT;

	if (cur + (dataword_count * dataword_size) > sec->fres_end ||
	    cur + (dataword_count * dataword_size) < cur)
		return -EFAULT;

	/* Flexible FDEs not supported */
	if (fde_type != SFRAME_FDE_TYPE_DEFAULT)
		return -EFAULT;

	fre->size	= addr_size + 1 + (dataword_count * dataword_size);
	fre->ip_off	= ip_off;
	fre->info	= info;
	fre->dw_addr	= cur;
	fre->dw_count	= dataword_count;
	fre->dw_size	= dataword_size;

	return 0;
}

static __always_inline int
sframe_init_cfa_rule_data(struct unwind_cfa_rule_data *cfa_rule_data,
			  u8 info, s32 offset)
{
	switch (SFRAME_V3_FRE_CFA_BASE_REG_ID(info)) {
	case SFRAME_BASE_REG_SP:
		cfa_rule_data->rule = UNWIND_CFA_RULE_SP_OFFSET;
		break;
	case SFRAME_BASE_REG_FP:
		cfa_rule_data->rule = UNWIND_CFA_RULE_FP_OFFSET;
		break;
	default:
		/* Flex FDEs not supported; base can't be another register */
		return -EINVAL;
	}

	cfa_rule_data->offset = offset;

	return 0;
}

static __always_inline void
sframe_init_rule_data(struct unwind_rule_data *rule_data, s32 offset)
{
	if (!offset) {
		rule_data->rule = UNWIND_RULE_RETAIN;
		return;
	}
	/* Flex FDEs not supported; always deref */
	rule_data->rule = UNWIND_RULE_CFA_OFFSET_DEREF;
	rule_data->offset = offset;
}

static __always_inline int __find_fre(struct sframe_section *sec,
				      struct sframe_fde_internal *fde,
				      unsigned long ip,
				      struct unwind_frame *frame)
{
	unsigned char fde_pctype = SFRAME_V3_FDE_PCTYPE(fde->info);
	struct sframe_fre_internal *fre, *prev_fre = NULL;
	struct sframe_fre_internal fres[2];
	unsigned long fre_addr;
	bool which = false;
	unsigned int i;
	u32 ip_off;
	int ret;

	ip_off = ip - fde->func_addr;

	if (fde_pctype == SFRAME_FDE_PCTYPE_MASK) {
		if (!fde->rep_size)
			return -EFAULT;
		ip_off %= fde->rep_size;
	}

	fre_addr = sec->fres_start + fde->fres_off;

	for (i = 0; i < fde->fres_num; i++) {
		int ret;

		/*
		 * Alternate between the two fre_addr[] entries for 'fre' and
		 * 'prev_fre'.
		 */
		fre = which ? fres : fres + 1;
		which = !which;

		ret = __read_fre(sec, fde, fre_addr, fre);
		if (ret)
			return ret;

		fre_addr += fre->size;

		if (prev_fre && fre->ip_off <= prev_fre->ip_off)
			return -EFAULT;

		if (fre->ip_off > ip_off)
			break;

		prev_fre = fre;
	}

	if (!prev_fre)
		return -EINVAL;
	fre = prev_fre;

	ret = __read_fre_datawords(sec, fde, fre);
	if (ret)
		return ret;

	if (sframe_init_cfa_rule_data(&frame->cfa, fre->info, fre->cfa_off))
		return -EINVAL;

	sframe_init_rule_data(&frame->ra, fre->ra_off);
	sframe_init_rule_data(&frame->fp, fre->fp_off);
	frame->outermost = SFRAME_V3_FRE_RA_UNDEFINED_P(fre->info);

	return 0;
}

static __always_inline int __sframe_find(struct sframe_section *sec,
					 unsigned long ip,
					 struct unwind_frame *frame)
{
	struct sframe_fde_internal fde;
	int ret;

	ret = __find_fde(sec, ip, &fde);
	if (ret)
		return ret;

	return __find_fre(sec, &fde, ip, frame);
}

#ifdef CONFIG_MODULES

static __always_inline int __sframe_find_module(unsigned long ip,
						struct unwind_frame *frame)
{
	struct module *mod;
	int ret;

	if (!rcu_is_watching())
		return -EINVAL;

	instrumentation_begin();
	scoped_guard(preempt_notrace) {
		mod = __module_text_address(ip);
		if (mod && smp_load_acquire(&mod->sframe_init))
			ret = __sframe_find(&mod->sframe_sec, ip, frame);
		else
			ret = -EINVAL;
	}
	instrumentation_end();

	return ret;
}

#else

static __always_inline int __sframe_find_module(unsigned long ip,
						struct unwind_frame *frame)
{
	return -EINVAL;
}

#endif

noinstr int sframe_find(unsigned long ip, struct unwind_frame *frame)
{
	if (!frame)
		return -EINVAL;

	if (sframe_is_kernel_ip_valid(ip)) {
		if (!sframe_init)
			return -EINVAL;

		return __sframe_find(&kernel_sfsec, ip, frame);
	}

	return  __sframe_find_module(ip, frame);
}
NOKPROBE_SYMBOL(sframe_find);

#ifdef CONFIG_SFRAME_VALIDATION

static int sframe_validate_section(struct sframe_section *sec)
{
	unsigned long prev_ip = 0;
	unsigned int i;

	for (i = 0; i < sec->num_fdes; i++) {
		struct sframe_fre_internal *fre, *prev_fre = NULL;
		unsigned long ip, fre_addr;
		struct sframe_fde_internal fde;
		struct sframe_fre_internal fres[2];
		bool which = false;
		unsigned int j;
		int ret;

		ret = __read_fde(sec, i, &fde);
		if (ret) {
			dbg_sec(sec, "__read_fde(%u) failed\n", i);
			return ret;
		}

		ip = fde.func_addr;
		if (ip <= prev_ip) {
			dbg_sec(sec, "FDE %u not sorted\n", i);
			return -EFAULT;
		}
		prev_ip = ip;

		fre_addr = sec->fres_start + fde.fres_off;
		for (j = 0; j < fde.fres_num; j++) {
			int ret;

			fre = which ? fres : fres + 1;
			which = !which;

			ret = __read_fre(sec, &fde, fre_addr, fre);
			if (ret) {
				dbg_sec(sec, "FDE %u: __read_fre(%u) failed\n", i, j);
				return ret;
			}
			ret = __read_fre_datawords(sec, &fde, fre);
			if (ret) {
				dbg_sec(sec, "FDE %u: __read_fre_datawords(%u) failed\n", i, j);
				return ret;
			}

			fre_addr += fre->size;

			if (prev_fre && fre->ip_off <= prev_fre->ip_off) {
				dbg_sec(sec, "FDE %u: FRE %u not sorted\n", i, j);
				return -EFAULT;
			}

			prev_fre = fre;
		}
	}

	return 0;
}

#else /*  !CONFIG_SFRAME_VALIDATION */

static int sframe_validate_section(struct sframe_section *sec) { return 0; }

#endif /* !CONFIG_SFRAME_VALIDATION */

static int sframe_read_header(struct sframe_section *sec)
{
	unsigned long header_end, fdes_start, fdes_end, fdes_size, fres_start, fres_end;
	struct sframe_header *shdr;
	unsigned int num_fdes;

	if (check_add_overflow(sec->sframe_start, sizeof(struct sframe_header), &header_end) ||
	    header_end >= sec->sframe_end) {
		dbg_sec(sec, "header struct doesn't fit in section\n");
		return -EINVAL;
	}

	shdr = (struct sframe_header *)sec->sframe_start;

	if (shdr->preamble.magic != SFRAME_MAGIC ||
	    shdr->preamble.version != SFRAME_VERSION_3 ||
	    !(shdr->preamble.flags & SFRAME_F_FDE_FUNC_START_PCREL) ||
	    shdr->auxhdr_len) {
		dbg_sec(sec, "bad/unsupported sframe header\n");
		return -EINVAL;
	}

	if (!shdr->num_fdes || !shdr->num_fres) {
		dbg_sec(sec, "no fde/fre entries\n");
		return -EINVAL;
	}

	num_fdes = shdr->num_fdes;
	if (check_mul_overflow(num_fdes, sizeof(struct sframe_fde_v3), &fdes_size) ||
	    check_add_overflow(header_end, shdr->fdes_off, &fdes_start) ||
	    check_add_overflow(fdes_start, fdes_size, &fdes_end) ||
	    check_add_overflow(header_end, shdr->fres_off, &fres_start) ||
	    check_add_overflow(fres_start, shdr->fre_len, &fres_end) ||
	    fres_start < fdes_end || fres_end > sec->sframe_end) {
		dbg_sec(sec, "inconsistent fde/fre offsets\n");
		return -EINVAL;
	}

	sec->fdes_sorted	= shdr->preamble.flags & SFRAME_F_FDE_SORTED;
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

	if (sframe_read_header(&kernel_sfsec) || !kernel_sfsec.fdes_sorted) {
		pr_warn("invalid vmlinux SFrame header\n");
		return;
	}

	if (sframe_validate_section(&kernel_sfsec)) {
		pr_warn("invalid vmlinux SFrame section\n");
		return;
	}

	sframe_init = true;
	dbg_print_header(&kernel_sfsec);
}

#ifdef CONFIG_MODULES

static int sframe_sort_cmp_fde(const void *a, const void *b)
{
	const struct sframe_fde_v3 *fde_a = a, *fde_b = b;
	unsigned long func_start_a, func_start_b;

	func_start_a = (unsigned long)fde_a + fde_a->func_start_off;
	func_start_b = (unsigned long)fde_b + fde_b->func_start_off;

	return cmp_int(func_start_a, func_start_b);
}

static void sframe_sort_swap_fde(void *a, void *b, int size)
{
	struct sframe_fde_v3 *fde_a = a, *fde_b = b;
	struct sframe_fde_v3 temp;
	long delta;

	/* Swap potentially unaligned FDE */
	memcpy(&temp, fde_a, sizeof(struct sframe_fde_v3));
	memcpy(fde_a, fde_b, sizeof(struct sframe_fde_v3));
	memcpy(fde_b, &temp, sizeof(struct sframe_fde_v3));

	/* Adjust FDE function start offset from FDE */
	delta = (long)((unsigned long)fde_b - (unsigned long)fde_a);
	fde_a->func_start_off += delta;
	fde_b->func_start_off -= delta;
}

static void sframe_sort_fdes(struct sframe_section *sec)
{
	void *fdes = (void *)sec->fdes_start;
	size_t num_fdes = sec->num_fdes;

	if (sec->fdes_sorted)
		return;

	sort(fdes, num_fdes, sizeof(struct sframe_fde_v3),
	     sframe_sort_cmp_fde, sframe_sort_swap_fde);
	sec->fdes_sorted = true;
}

void sframe_module_init(struct module *mod, void *addr, unsigned int size)
{
	struct sframe_section *sec = &mod->sframe_sec;

	sec->sframe_start = (unsigned long)addr;
	sec->sframe_end   = (unsigned long)addr + size;

	if (sframe_read_header(sec)) {
		pr_warn("invalid SFrame header in module %s\n", mod->name);
		return;
	}
	sframe_sort_fdes(sec);

	if (sframe_validate_section(sec)) {
		pr_warn("invalid SFrame section in module %s\n", mod->name);
		return;
	}

	/* Ensure SFrame is initialized when sframe_find() happens */
	smp_store_release(&mod->sframe_init, true);
	dbg_print_header(sec);
}

#endif
