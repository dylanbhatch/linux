// SPDX-License-Identifier: GPL-2.0
/*
 * test_klp_cond_resched.c - Support module for testing livepatch
 * transitions while a CPU-bound kthread spins in cond_resched().
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/completion.h>
#include <linux/cpumask.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/processor.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/smp.h>

#define NUM_COND_RESCHED_TASKS 2

static struct task_struct *cond_resched_tsks[NUM_COND_RESCHED_TASKS];
static atomic_t cond_resched_ready = ATOMIC_INIT(NUM_COND_RESCHED_TASKS);
static DECLARE_COMPLETION(cond_resched_started);

static int cond_resched_fn(void *data)
{
	if (atomic_dec_and_test(&cond_resched_ready)) {
		pr_info("%s: spinning in cond_resched()\n", __func__);
		complete(&cond_resched_started);
	}
	while (!kthread_should_stop()) {
		cpu_relax();
		cond_resched_tasks_rcu_qs();
	}
	return 0;
}

static void stop_cond_resched_tasks(void)
{
	int i;

	for (i = 0; i < NUM_COND_RESCHED_TASKS; i++) {
		if (cond_resched_tsks[i]) {
			kthread_stop(cond_resched_tsks[i]);
			cond_resched_tsks[i] = NULL;
		}
	}
}

static int test_klp_cond_resched_init(void)
{
	int cur_cpu, cpu, i = 0;
	int target_cpus[NUM_COND_RESCHED_TASKS];

	cur_cpu = get_cpu();
	for_each_online_cpu(cpu) {
		if (cpu != cur_cpu)
			target_cpus[i++ % NUM_COND_RESCHED_TASKS] = cpu;
	}
	put_cpu();

	if (i < NUM_COND_RESCHED_TASKS)
		return -EINVAL;

	for (i = 0; i < NUM_COND_RESCHED_TASKS; i++) {
		struct task_struct *tsk;

		tsk = kthread_create_on_cpu(cond_resched_fn, NULL,
					    target_cpus[i],
					    "klp_cond_resched/%u");
		if (IS_ERR(tsk)) {
			stop_cond_resched_tasks();
			return PTR_ERR(tsk);
		}
		cond_resched_tsks[i] = tsk;
	}

	for (i = 0; i < NUM_COND_RESCHED_TASKS; i++)
		wake_up_process(cond_resched_tsks[i]);

	wait_for_completion(&cond_resched_started);
	return 0;
}

static void test_klp_cond_resched_exit(void)
{
	stop_cond_resched_tasks();
	pr_info("cond_resched_fn: stopping\n");
}

module_init(test_klp_cond_resched_init);
module_exit(test_klp_cond_resched_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Livepatch test: cond_resched() kthread transition");
