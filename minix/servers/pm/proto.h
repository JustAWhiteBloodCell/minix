/* Function prototypes. */

struct mproc;

#include <minix/timers.h>

/* alarm.c */
int do_itimer(void);
void set_alarm(struct mproc *rmp, clock_t ticks);
void check_vtimer(int proc_nr, int sig);

/* event.c */
int do_proceventmask(void);
int do_proc_event_reply(void);
int event_is_nested(void);
void publish_event(struct mproc *rmp);

/* exec.c */
int do_exec(void);
int do_newexec(void);
int do_execrestart(void);
void exec_try(struct mproc *rmp);
void exec_restart(struct mproc *rmp, int result, vir_bytes pc, vir_bytes sp,
	vir_bytes ps_str);

/* forkexit.c */
int get_free_slot(struct mproc *caller);
int do_fork(void);
int do_srv_fork(void);
int do_exit(void);
void exit_proc(struct mproc *rmp, int exit_status, int dump_core);
void exit_hangup(struct mproc *rmp);
void exit_notify(struct mproc *rmp);
void exit_restart(struct mproc *rmp);
int do_vm_exit_done(void);
int do_wait4(void);
int wait_test(struct mproc *rmp, struct mproc *child);
void job_tell_parent(struct mproc *child);

/* reaper.c */
int do_reaper(void);
int reaper_of(int slot);

/* thread.c */
struct mproc *group_leader(struct mproc *rmp);
struct mproc *group_thread(int lwp);
int do_thread_create(void);
int do_thread_exit(void);
int do_thread_park(void);
int do_thread_unpark(void);
int do_thread_kill(void);
int do_thread_self(void);
int do_thread_name(void);
int do_sched_yield(void);
void wait_cancel(struct mproc *rmp);
void wait_timeout(int slot);
int wait_ticks(int64_t sec, long nsec, int abstime, int clock_id,
	clock_t *ticksp);
int thread_call(int nr);
int thread_make_pm(const mess_lc_pm_thread *ts);
void thread_end(struct mproc *rmp);
void thread_exec(struct mproc *rmp);
void thread_done(struct mproc *rmp);
void group_exit(struct mproc *rmp, int exit_status, int dump_core);

/* getset.c */
int do_get(void);
int do_set(void);
int groupset_get(int ngroups, const gid_t *groups);
void groupset_ref(int set);
void groupset_unref(int set);
int do_setpgid(void);
void set_procgrp(struct mproc *leader, pid_t session, pid_t procgrp);

/* main.c */
int main(void);
void reply(int proc_nr, int result);

/* mcontext.c */
int do_getmcontext(void);
int do_setmcontext(void);

/* misc.c */
int do_reboot(void);
int do_sysuname(void);
int do_getsysinfo(void);
int do_settls(void);
int do_getprocnr(void);
int do_getepinfo(void);
int do_svrctl(void);
int do_getsetpriority(void);
int do_getrusage(void);
int do_rlimit(void);

/* schedule.c */
void sched_init(void);
int sched_start_user(endpoint_t ep, struct mproc *rmp);
void sched_start_thread(struct mproc *rmp);
int sched_nice(struct mproc *rmp, int nice);

/* profile.c */
int do_sprofile(void);

/* signal.c */
void do_kqsignals(void);
void kqueue_signal(struct mproc *rmp, int signo);
int do_kill(void);
int do_srv_kill(void);
int process_ksig(endpoint_t proc_nr_e, int signo);
int check_sig(pid_t proc_id, int signo, int ksig);
int check_sig_user(pid_t proc_id, int signo);
void sig_proc(struct mproc *rmp, int signo, int trace, int ksig);
int do_sigaction(void);
int do_sigaltstack(void);
int do_sigpending(void);
int do_sigprocmask(void);
int do_sigreturn(void);
int do_sigsuspend(void);
int do_sigtimedwait(void);
int do_sigqueue(void);
void check_pending(struct mproc *rmp);
int orphaned_procgrp(struct mproc *rmp);
int do_job_access(void);
void job_discard(struct mproc *leader, int signo);
int unpause(struct mproc *rmp, int restart);
void thread_wakeup(struct mproc *rmp);
int mask_call_is_quiet(void);
void delay_done(struct mproc *rmp);
void restart_sigs(struct mproc *rmp);

/* time.c */
int do_stime(void);
int do_time(void);
int do_getres(void);
int do_gettime(void);
int do_settime(void);

/* trace.c */
int do_trace(void);
void trace_stop(struct mproc *rmp, int signo);

/* utility.c */
pid_t get_free_pid(void);
char *find_param(const char *key);
void slot_use(int slot);
void slot_free(int slot);
void slot_reserve(int slot);
void slot_unreserve(int slot);
int slot_is_free(int slot);
void vm_call_begin(struct mproc *rmp);
void vm_call_end(struct mproc *rmp);
struct mproc *proc_next(const struct mproc *rmp);
struct mproc *proc_prev(const struct mproc *rmp);
struct mproc *find_proc(pid_t lpid);
int nice_to_priority(int nice, unsigned *new_q);
int pm_isokendpt(int ep, int *proc);
void tell_vfs(struct mproc *rmp, message *m_ptr);
void set_rusage_times(struct rusage *r_usage, clock_t user_time,
	clock_t sys_time);
