#!/bin/bash
# SPDX-License-Identifier: GPL-2.0

. $(dirname $0)/functions.sh

MOD_LIVEPATCH=test_klp_livepatch
MOD_COND_RESCHED=test_klp_cond_resched

setup_config

if [[ $(nproc) -lt 3 ]]; then
	skip "test-cond-resched requires at least 3 online CPUs"
fi

function cleanup_cond_resched() {
	# Stop the spinning kthread first so any stalled livepatch transition
	# can complete before unloading the livepatch module.
	rmmod $MOD_COND_RESCHED 2>/dev/null || true
	if [[ -e "$SYSFS_KLP_DIR/$MOD_LIVEPATCH" ]]; then
		echo 0 > "$SYSFS_KLP_DIR/$MOD_LIVEPATCH/enabled" 2>/dev/null || true
		loop_until '[[ ! -e "$SYSFS_KLP_DIR/$MOD_LIVEPATCH" ]]' || true
	fi
	rmmod $MOD_LIVEPATCH 2>/dev/null || true
	cleanup
}
trap cleanup_cond_resched EXIT INT TERM HUP

# - start CPU-bound kthreads spinning in a cpu_relax() +
#   cond_resched_tasks_rcu_qs() loop on other online CPUs
# - load a livepatch and verify the patching transition completes
# - disable and unload the livepatch and verify the unpatching transition
#   completes
# - unload the cond_resched kthread module

start_test "kthread spinning in cond_resched() transition"

load_mod $MOD_COND_RESCHED

load_lp $MOD_LIVEPATCH

if [[ "$(cat /proc/cmdline)" != "$MOD_LIVEPATCH: this has been live patched" ]] ; then
	echo -e "FAIL\n\n"
	die "livepatch kselftest(s) failed"
fi

disable_lp $MOD_LIVEPATCH
unload_lp $MOD_LIVEPATCH

if [[ "$(cat /proc/cmdline)" == "$MOD_LIVEPATCH: this has been live patched" ]] ; then
	echo -e "FAIL\n\n"
	die "livepatch kselftest(s) failed"
fi

unload_mod $MOD_COND_RESCHED

check_result "% insmod test_modules/$MOD_COND_RESCHED.ko
$MOD_COND_RESCHED: cond_resched_fn: spinning in cond_resched()
% insmod test_modules/$MOD_LIVEPATCH.ko
livepatch: enabling patch '$MOD_LIVEPATCH'
livepatch: '$MOD_LIVEPATCH': initializing patching transition
livepatch: '$MOD_LIVEPATCH': starting patching transition
livepatch: '$MOD_LIVEPATCH': completing patching transition
livepatch: '$MOD_LIVEPATCH': patching complete
% echo 0 > $SYSFS_KLP_DIR/$MOD_LIVEPATCH/enabled
livepatch: '$MOD_LIVEPATCH': initializing unpatching transition
livepatch: '$MOD_LIVEPATCH': starting unpatching transition
livepatch: '$MOD_LIVEPATCH': completing unpatching transition
livepatch: '$MOD_LIVEPATCH': unpatching complete
% rmmod $MOD_LIVEPATCH
% rmmod $MOD_COND_RESCHED
$MOD_COND_RESCHED: cond_resched_fn: stopping"

exit 0
