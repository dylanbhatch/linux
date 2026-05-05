/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_UNWIND_TYPES_H
#define _LINUX_UNWIND_TYPES_H

enum unwind_cfa_rule {
	UNWIND_CFA_RULE_SP_OFFSET,		/* CFA = SP + offset */
	UNWIND_CFA_RULE_FP_OFFSET,		/* CFA = FP + offset */
	/* REG and DEREF variants not implemented -- flex FDEs not supported. */
};

struct unwind_cfa_rule_data {
	enum unwind_cfa_rule rule;
	s32 offset;
	unsigned int regnum;
};

enum unwind_rule {
	UNWIND_RULE_RETAIN,		/* entity = entity */
	UNWIND_RULE_CFA_OFFSET_DEREF,	/* entity = *(CFA + offset) */
};

struct unwind_rule_data {
	enum unwind_rule rule;
	s32 offset;
};

struct unwind_frame {
	struct unwind_cfa_rule_data cfa;
	struct unwind_rule_data ra;
	struct unwind_rule_data fp;
	bool outermost;
};

#endif /* _LINUX_UNWIND_TYPES_H */
