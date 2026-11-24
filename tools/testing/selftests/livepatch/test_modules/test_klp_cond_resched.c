// SPDX-License-Identifier: GPL-2.0
/*
 * test_klp_cond_resched.c - Helper module for testing livepatch transitions
 * while CPU-bound kthreads or user tasks spin in kernel cond_resched() loops.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/completion.h>
#include <linux/cpumask.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/processor.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/smp.h>

static int target_cpu = -1;
module_param(target_cpu, int, 0444);
MODULE_PARM_DESC(target_cpu, "CPU to pin spinner task to");

static bool spawn_kthread;
module_param(spawn_kthread, bool, 0444);
MODULE_PARM_DESC(spawn_kthread, "Spawn a SCHED_FIFO kthread spinner on load");

static struct task_struct *cond_resched_tsk;
static struct proc_dir_entry *proc_entry;
static DECLARE_COMPLETION(spinner_started);
static bool stop_spin;

static void spin_until_patched(void)
{
	bool saw_pending = false;

	while (!READ_ONCE(stop_spin)) {
		if ((current->flags & PF_KTHREAD) && kthread_should_stop())
			break;
		if (test_thread_flag(TIF_PATCH_PENDING))
			saw_pending = true;
		else if (saw_pending)
			break;
		cpu_relax();
		cond_resched_tasks_rcu_qs();
	}
}

static int cond_resched_kthread_fn(void *data)
{
	sched_set_fifo_low(current);
	pr_info("%s: spinning in cond_resched()\n", __func__);
	complete(&spinner_started);

	spin_until_patched();

	sched_set_normal(current, 0);
	while (!kthread_should_stop())
		schedule_timeout_interruptible(HZ);

	return 0;
}

static ssize_t user_spin_read(struct file *file, char __user *buf,
			      size_t count, loff_t *ppos)
{
	int ret;

	if (*ppos > 0)
		return 0;

	ret = set_cpus_allowed_ptr(current, cpumask_of(target_cpu));
	if (ret)
		return ret;

	sched_set_fifo_low(current);
	WRITE_ONCE(stop_spin, false);
	pr_info("%s: spinning in cond_resched()\n", __func__);

	spin_until_patched();

	sched_set_normal(current, 0);
	*ppos = 1;
	return 0;
}

static ssize_t user_spin_write(struct file *file, const char __user *buf,
			       size_t count, loff_t *ppos)
{
	WRITE_ONCE(stop_spin, true);
	return count;
}

static const struct proc_ops user_spin_ops = {
	.proc_read	= user_spin_read,
	.proc_write	= user_spin_write,
};

static int __init test_klp_cond_resched_init(void)
{
	if (target_cpu < 0)
		target_cpu = cpumask_last(cpu_online_mask);
	if ((unsigned int)target_cpu >= nr_cpu_ids || !cpu_online(target_cpu))
		return -EINVAL;

	proc_entry = proc_create("test_klp_cond_resched", 0600, NULL,
				 &user_spin_ops);
	if (!proc_entry)
		return -ENOMEM;

	if (spawn_kthread) {
		cond_resched_tsk = kthread_create_on_cpu(cond_resched_kthread_fn,
							 NULL, target_cpu,
							 "klp_cond_resched/%u");
		if (IS_ERR(cond_resched_tsk)) {
			int ret = PTR_ERR(cond_resched_tsk);

			cond_resched_tsk = NULL;
			proc_remove(proc_entry);
			return ret;
		}
		wake_up_process(cond_resched_tsk);
		wait_for_completion(&spinner_started);
	}

	return 0;
}

static void __exit test_klp_cond_resched_exit(void)
{
	WRITE_ONCE(stop_spin, true);
	if (cond_resched_tsk)
		kthread_stop(cond_resched_tsk);
	proc_remove(proc_entry);
	pr_info("stopped\n");
}

module_init(test_klp_cond_resched_init);
module_exit(test_klp_cond_resched_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Livepatch test: CPU-bound cond_resched() transition");
