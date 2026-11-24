#!/bin/bash
# SPDX-License-Identifier: GPL-2.0

. $(dirname $0)/functions.sh

MOD_LIVEPATCH=test_klp_livepatch
MOD_RESCHED=test_klp_cond_resched
SUBTEST="${1:-all}"

case "$SUBTEST" in
	all|kthread|usertask) ;;
	*)
		echo "Usage: $0 [all|kthread|usertask]" >&2
		exit 1
		;;
esac

setup_config

if [[ $(nproc) -lt 2 ]]; then
	skip "test-cond-resched requires at least 2 online CPUs"
fi

# Pin the test runner (and a userspace busy-loop so global timers such as
# klp_transition_work stay on CPU 0) to CPU 0, and disable RT bandwidth
# throttling and the DL fair_server on TARGET_CPU so our SCHED_FIFO spinner
# remains the sole runnable task until klp_send_signals() fires at
# SIGNALS_TIMEOUT (15s).
TARGET_CPU=$(($(nproc) - 1))
FAIR_RUNTIME_FILE="$SYSFS_DEBUG_DIR/sched/fair_server/cpu$TARGET_CPU/runtime"
if [[ ! -w "$FAIR_RUNTIME_FILE" ]]; then
	skip "fair_server debugfs control ($FAIR_RUNTIME_FILE) not available"
fi

taskset -cp 0 $$ >/dev/null

ORIG_RT_RUNTIME=$(sysctl -n kernel.sched_rt_runtime_us)
ORIG_FAIR_RUNTIME=$(cat "$FAIR_RUNTIME_FILE")
RV_DIR="$SYSFS_TRACING_DIR/rv"
ENABLED_OPID=0
USER_SPIN_PID=""
BG_BUSY_PID=""

function cleanup_cond_resched() {
	if [[ -e /proc/test_klp_cond_resched ]]; then
		echo 1 > /proc/test_klp_cond_resched 2>/dev/null || true
	fi
	if [[ -n "$USER_SPIN_PID" ]]; then
		wait "$USER_SPIN_PID" 2>/dev/null || true
	fi
	if [[ -n "$BG_BUSY_PID" ]]; then
		kill "$BG_BUSY_PID" 2>/dev/null || true
		wait "$BG_BUSY_PID" 2>/dev/null || true
	fi
	rmmod $MOD_RESCHED 2>/dev/null || true
	if [[ -e "$SYSFS_KLP_DIR/$MOD_LIVEPATCH" ]]; then
		echo 0 > "$SYSFS_KLP_DIR/$MOD_LIVEPATCH/enabled" 2>/dev/null || true
		loop_until '[[ ! -e "$SYSFS_KLP_DIR/$MOD_LIVEPATCH" ]]' || true
	fi
	rmmod $MOD_LIVEPATCH 2>/dev/null || true
	if [[ "$ENABLED_OPID" -eq 1 ]]; then
		echo "!sched:opid" > "$RV_DIR/enabled_monitors" 2>/dev/null || true
		echo nop > "$RV_DIR/monitors/sched/opid/reactors" 2>/dev/null || true
	fi
	echo "$ORIG_FAIR_RUNTIME" > "$FAIR_RUNTIME_FILE" 2>/dev/null || true
	sysctl -q kernel.sched_rt_runtime_us="$ORIG_RT_RUNTIME" 2>/dev/null || true
	cleanup
}
trap cleanup_cond_resched EXIT INT TERM HUP

sysctl -q kernel.sched_rt_runtime_us=-1
echo 0 > "$FAIR_RUNTIME_FILE"

taskset -c 0 bash -c 'while :; do :; done' &
BG_BUSY_PID=$!

if [[ -f "$RV_DIR/available_monitors" ]] &&
   grep -q '^sched:opid$' "$RV_DIR/available_monitors"; then
	echo printk > "$RV_DIR/monitors/sched/opid/reactors" 2>/dev/null || true
	if ! grep -q '^sched:opid$' "$RV_DIR/enabled_monitors"; then
		echo sched:opid > "$RV_DIR/enabled_monitors" && ENABLED_OPID=1
	fi
fi

function check_rv_opid() {
	local opid_err

	opid_err=$(dmesg -r | awk -v last="$LAST_DMESG" 'p { print } $0 == last { p = 1 }' |
		   grep 'rv: monitor opid does not allow' || true)
	if [[ -n "$opid_err" ]]; then
		echo -e "\n$opid_err" >&2
		return 1
	fi
	return 0
}

function user_spin_started() {
	dmesg -r | awk -v last="$LAST_DMESG" 'p { print } $0 == last { p = 1 }' |
		grep -q "$MOD_RESCHED: user_spin_read: spinning"
}

# Test 1: Verify a sole-runnable CPU-bound kthread spinning in cond_resched()
# transitions cleanly via klp_send_signals() -> __schedule().
if [[ "$SUBTEST" == "all" || "$SUBTEST" == "kthread" ]]; then
	start_test "CPU-bound kthread spinning in cond_resched() transition"

	load_mod $MOD_RESCHED target_cpu=$TARGET_CPU spawn_kthread=1
	load_lp $MOD_LIVEPATCH

	if [[ "$(cat /proc/cmdline)" != "$MOD_LIVEPATCH: this has been live patched" ]]; then
		echo -e "FAIL\n\n"
		die "livepatch kselftest(s) failed"
	fi

	disable_lp $MOD_LIVEPATCH
	unload_lp $MOD_LIVEPATCH

	if [[ "$(cat /proc/cmdline)" == "$MOD_LIVEPATCH: this has been live patched" ]]; then
		echo -e "FAIL\n\n"
		die "livepatch kselftest(s) failed"
	fi

	unload_mod $MOD_RESCHED

	OPID_RC=0
	check_rv_opid || OPID_RC=1

	check_result "% insmod test_modules/$MOD_RESCHED.ko target_cpu=$TARGET_CPU spawn_kthread=1
$MOD_RESCHED: cond_resched_kthread_fn: spinning in cond_resched()
% insmod test_modules/$MOD_LIVEPATCH.ko
livepatch: enabling patch '$MOD_LIVEPATCH'
livepatch: '$MOD_LIVEPATCH': initializing patching transition
livepatch: '$MOD_LIVEPATCH': starting patching transition
livepatch: signaling remaining tasks
livepatch: '$MOD_LIVEPATCH': completing patching transition
livepatch: '$MOD_LIVEPATCH': patching complete
% echo 0 > $SYSFS_KLP_DIR/$MOD_LIVEPATCH/enabled
livepatch: '$MOD_LIVEPATCH': initializing unpatching transition
livepatch: '$MOD_LIVEPATCH': starting unpatching transition
livepatch: '$MOD_LIVEPATCH': completing unpatching transition
livepatch: '$MOD_LIVEPATCH': unpatching complete
% rmmod $MOD_LIVEPATCH
% rmmod $MOD_RESCHED
$MOD_RESCHED: stopped"

	if [[ "$OPID_RC" -ne 0 ]]; then
		die "RV sched:opid violation detected during klp_send_signals()"
	fi
fi

# Test 2: Verify a normal userspace task (!(PF_KTHREAD | PF_USER_WORKER))
# spinning inside a kernel cond_resched() loop (without checking
# signal_pending()) transitions cleanly via klp_send_signals() -> __schedule().
if [[ "$SUBTEST" == "all" || "$SUBTEST" == "usertask" ]]; then
	start_test "CPU-bound user task spinning in kernel cond_resched() transition"

	load_mod $MOD_RESCHED target_cpu=$TARGET_CPU

	cat /proc/test_klp_cond_resched >/dev/null &
	USER_SPIN_PID=$!
	loop_until 'user_spin_started' ||
		die "user task failed to enter kernel spin"

	load_lp $MOD_LIVEPATCH

	wait "$USER_SPIN_PID"
	USER_SPIN_PID=""

	if [[ "$(cat /proc/cmdline)" != "$MOD_LIVEPATCH: this has been live patched" ]]; then
		echo -e "FAIL\n\n"
		die "livepatch kselftest(s) failed"
	fi

	disable_lp $MOD_LIVEPATCH
	unload_lp $MOD_LIVEPATCH
	unload_mod $MOD_RESCHED

	OPID_RC=0
	check_rv_opid || OPID_RC=1

	check_result "% insmod test_modules/$MOD_RESCHED.ko target_cpu=$TARGET_CPU
$MOD_RESCHED: user_spin_read: spinning in cond_resched()
% insmod test_modules/$MOD_LIVEPATCH.ko
livepatch: enabling patch '$MOD_LIVEPATCH'
livepatch: '$MOD_LIVEPATCH': initializing patching transition
livepatch: '$MOD_LIVEPATCH': starting patching transition
livepatch: signaling remaining tasks
livepatch: '$MOD_LIVEPATCH': completing patching transition
livepatch: '$MOD_LIVEPATCH': patching complete
% echo 0 > $SYSFS_KLP_DIR/$MOD_LIVEPATCH/enabled
livepatch: '$MOD_LIVEPATCH': initializing unpatching transition
livepatch: '$MOD_LIVEPATCH': starting unpatching transition
livepatch: '$MOD_LIVEPATCH': completing unpatching transition
livepatch: '$MOD_LIVEPATCH': unpatching complete
% rmmod $MOD_LIVEPATCH
% rmmod $MOD_RESCHED
$MOD_RESCHED: stopped"

	if [[ "$OPID_RC" -ne 0 ]]; then
		die "RV sched:opid violation detected during klp_send_signals()"
	fi
fi

exit 0
