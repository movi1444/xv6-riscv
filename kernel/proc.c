#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

static const uint nice_weights[40] = {
  88761, 71755, 56483, 46273, 36291,
  29154, 23254, 18705, 14949, 11916,
  9548, 7620, 6100, 4904, 3906,
  3121, 2501, 1991, 1586, 1277,
  1024, 820, 655, 526, 423,
  335, 272, 215, 172, 137,
  110, 87, 70, 56, 45,
  36, 29, 23, 18, 15
};

int
nice_to_weight(int nice)
{
  if (nice < -20 || nice > 19)
    return -1;

  return nice_weights[nice + 20];
}

struct cpu cpus[NCPU];

struct proc proc[NPROC];

#ifdef CFS
  static struct spinlock cfs_sched_lock;
#endif

struct proc *initproc;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void freeproc(struct proc *p);

extern char trampoline[]; // trampoline.S

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

#ifdef MLFQ
// Serializes the short scheduling decision across CPUs. It is never held
// while a process is executing or while swtch() is in progress.
static struct spinlock mlfq_sched_lock;
static uint mlfq_random_seed = 1;
static int rr_last = -1;

struct mlfq_candidate {
  struct proc *p;
  int burst_time;
  int confidence;
  int pid;
};

static uint
mlfq_random_locked(void)
{
  // Caller holds mlfq_sched_lock.
  mlfq_random_seed = 1103515245 * mlfq_random_seed + 12345;
  return (mlfq_random_seed >> 16) % 100;
}

static void
mlfq_init_proc(struct proc *p, int queue)
{
  p->queue = queue;
  p->queue_enter_tick = ticks;
  p->waiting_ticks = 0;
  p->burst_time = DEFAULT_BURST_TIME;
  p->confidence = DEFAULT_CONFIDENCE;
  p->quantum_ticks = 0;
}

// p->lock must be held.
static void
mlfq_promote(struct proc *p)
{
  if (p->queue > MLFQ_QUEUE_1) {
    p->queue--;
    p->queue_enter_tick = ticks;
    p->waiting_ticks = 0;
    p->quantum_ticks = 0;
  }
}

void
mlfq_tick(void)
{
  struct proc *p;

  // Called once per global timer tick, by CPU 0.
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == RUNNABLE) {
      p->waiting_ticks++;
      if (p->waiting_ticks >= MLFQ_AGING_LIMIT &&
          p->queue > MLFQ_QUEUE_1)
        mlfq_promote(p);
    }
    release(&p->lock);
  }
}

int
mlfq_quantum_expired(struct proc *p)
{
  // The current process is RUNNING on this CPU, so no other CPU can
  // update its quantum/burst counters. Do not acquire p->lock here:
  // this function is called from trap handling.
  if (p == 0)
    return 0;

  if (p->queue == MLFQ_QUEUE_1) {
    p->quantum_ticks++;
    if (p->quantum_ticks >= RR_QUANTUM) {
      p->quantum_ticks = 0;
      return 1;
    }
  } else if (p->queue == MLFQ_QUEUE_2) {
    p->burst_time++;
  }
  return 0;
}

static struct proc *
mlfq_reserve_queue1_locked(void)
{
  // Caller holds mlfq_sched_lock. Return with selected p->lock held.
  for (int i = 1; i <= NPROC; i++) {
    int index = (rr_last + i) % NPROC;
    struct proc *p = &proc[index];

    acquire(&p->lock);
    if (p->state == RUNNABLE && p->queue == MLFQ_QUEUE_1) {
      p->state = RUNNING;
      p->waiting_ticks = 0;
      p->quantum_ticks = 0;
      rr_last = index;
      return p;
    }
    release(&p->lock);
  }
  return 0;
}

static struct proc *
mlfq_reserve_queue2_locked(void)
{
  struct mlfq_candidate candidates[NPROC];
  struct proc *p;
  int count = 0;

  // Snapshot runnable Queue 2 candidates while the global selection lock
  // prevents another CPU's scheduler from making a competing decision.
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == RUNNABLE && p->queue == MLFQ_QUEUE_2) {
      candidates[count].p = p;
      candidates[count].burst_time = p->burst_time;
      candidates[count].confidence = p->confidence;
      candidates[count].pid = p->pid;
      count++;
    }
    release(&p->lock);
  }

  // Sort by ascending estimated burst time; PID breaks ties deterministically.
  for (int i = 0; i < count; i++) {
    for (int j = i + 1; j < count; j++) {
      if (candidates[j].burst_time < candidates[i].burst_time ||
          (candidates[j].burst_time == candidates[i].burst_time &&
           candidates[j].pid < candidates[i].pid)) {
        struct mlfq_candidate tmp = candidates[i];
        candidates[i] = candidates[j];
        candidates[j] = tmp;
      }
    }
  }

  for (int i = 0; i < count; i++) {
    int selected;

    if (i == count - 1) {
      selected = 1;
    } else {
      int confidence = candidates[i].confidence;
      uint random_value = mlfq_random_locked();
      // Confidence is a percentage and random_value is in [0, 99].
      selected = (random_value < (uint)confidence);
    }
    if (!selected)
      continue;

    p = candidates[i].p;
    acquire(&p->lock);
    if (p->state == RUNNABLE && p->queue == MLFQ_QUEUE_2) {
      p->state = RUNNING;
      p->waiting_ticks = 0;
      p->quantum_ticks = 0;
      return p;
    }
    release(&p->lock);
  }

  // The candidate that was last in the snapshot may have been promoted by
  // the aging tick. In that case, reserve the last candidate that is still
  // runnable in Queue 2, preserving the mandatory fallback selection.
  for (int i = count - 1; i >= 0; i--) {
    p = candidates[i].p;
    acquire(&p->lock);
    if (p->state == RUNNABLE && p->queue == MLFQ_QUEUE_2) {
      p->state = RUNNING;
      p->waiting_ticks = 0;
      p->quantum_ticks = 0;
      return p;
    }
    release(&p->lock);
  }

  return 0;
}

static struct proc *
mlfq_reserve_queue3_locked(void)
{
  struct proc *p;
  struct proc *selected = 0;
  uint oldest_tick = 0;
  int oldest_pid = 0;

  // Find oldest candidate. Queue 3 processes are revalidated and reserved
  // below while mlfq_sched_lock is still held.
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == RUNNABLE && p->queue == MLFQ_QUEUE_3 &&
        (selected == 0 || p->queue_enter_tick < oldest_tick ||
         (p->queue_enter_tick == oldest_tick && p->pid < oldest_pid))) {
      selected = p;
      oldest_tick = p->queue_enter_tick;
      oldest_pid = p->pid;
    }
    release(&p->lock);
  }

  if (selected != 0) {
    acquire(&selected->lock);
    if (selected->state == RUNNABLE &&
        selected->queue == MLFQ_QUEUE_3) {
      selected->state = RUNNING;
      selected->waiting_ticks = 0;
      selected->quantum_ticks = 0;
      return selected;
    }
    release(&selected->lock);
  }
  return 0;
}

// Returns the selected process with p->lock held, or 0. The global lock is
// released before returning, so it is never held across a context switch.
static struct proc *
mlfq_pick_next(void)
{
  struct proc *p;

  acquire(&mlfq_sched_lock);

  // init is assigned Queue 1 in userinit(). The shell is assigned
  // Queue 1 by exec() after its own executable name has been installed.
  // Do not infer the process identity from p->name here: a freshly forked
  // child temporarily inherits the parent's name ("sh") before exec().

  p = mlfq_reserve_queue1_locked();
  if (p == 0)
    p = mlfq_reserve_queue2_locked();
  if (p == 0)
    p = mlfq_reserve_queue3_locked();

  release(&mlfq_sched_lock);
  return p;
}
#endif

#ifdef CFS
static struct proc *
cfs_pick_next(void)
{
  struct proc *p;
  struct proc *best = 0;
  uint64 min_vruntime = ~0ULL;
  int best_pid = 0;
  uint64 total_weight = 0;

  acquire(&cfs_sched_lock);

  for (p = proc; p < &proc[NPROC]; p++) {
  acquire(&p->lock);

  if (p->state == RUNNABLE || p->state == RUNNING)
    total_weight += p->weight;

  if (p->state == RUNNABLE &&
      (best == 0 ||
       p->vruntime < min_vruntime ||
       (p->vruntime == min_vruntime && p->pid < best_pid))) {
    best = p;
    min_vruntime = p->vruntime;
    best_pid = p->pid;
  }

  release(&p->lock);
}

  if (best != 0) {
    acquire(&best->lock);

    if (best->state == RUNNABLE) {
    best->state = RUNNING;

    best->cfs_exec_ticks = 0;

    uint64 slice = (12ULL * best->weight) / total_weight;

    if (slice < 2)
      slice = 2;

    best->cfs_slice_ticks = slice;

    release(&cfs_sched_lock);
    return best;
  }

    release(&best->lock);
  }

  release(&cfs_sched_lock);
  return 0;
}

int
cfs_tick(struct proc *p)
{
  int expired = 0;

  if (p == 0)
    return 0;

  acquire(&p->lock);

  if (p->state == RUNNING && p->weight > 0) {
    p->vruntime += (1024ULL * 1024) / p->weight;
    p->cfs_exec_ticks++;

    if (p->cfs_exec_ticks >= p->cfs_slice_ticks)
      expired = 1;
  }

  release(&p->lock);

  return expired;
}
#endif

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if (pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int)(p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table.
void
procinit(void)
{
  struct proc *p;

  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  #ifdef MLFQ
    initlock(&mlfq_sched_lock, "mlfq_sched");
    rr_last = -1;
  #endif

  #ifdef CFS
    initlock(&cfs_sched_lock, "cfs_sched");
  #endif

  for (p = proc; p < &proc[NPROC]; p++) {
    initlock(&p->lock, "proc");
    p->state = UNUSED;
    p->kstack = KSTACK((int)(p - proc));
    #ifdef MLFQ
      mlfq_init_proc(p, MLFQ_QUEUE_3);
    #endif
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu *
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc *
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid()
{
  int pid;

  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

#ifdef CFS
// p->lock must be held.
static void
cfs_normalize_vruntime(struct proc *target)
{
  struct proc *p;
  uint64 min_vruntime = ~0ULL;
  int found = 0;

  for (p = proc; p < &proc[NPROC]; p++) {
    if (p == target)
      continue;

    acquire(&p->lock);

    if ((p->state == RUNNABLE || p->state == RUNNING) &&
        (!found || p->vruntime < min_vruntime)) {
      min_vruntime = p->vruntime;
      found = 1;
    }

    release(&p->lock);
  }

  if (found && target->vruntime < min_vruntime)
    target->vruntime = min_vruntime;
}
#endif

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc *
allocproc(void)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;
  p->nice = 0;
  p->weight = 1024;
  p->vruntime = 0;
  p->cfs_exec_ticks = 0;
  p->cfs_slice_ticks = 2;
  #ifdef MLFQ
    mlfq_init_proc(p, MLFQ_QUEUE_3);
  #endif

  #ifdef CFS
    cfs_normalize_vruntime(p);
  #endif

  // Allocate a trapframe page.
  if ((p->trapframe = (struct trapframe *)kalloc()) == 0) {
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if (p->pagetable == 0) {
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if (p->trapframe)
    kfree((void *)p->trapframe);
  p->trapframe = 0;
  if (p->pagetable)
    proc_freepagetable(p->pagetable, p->sz);
  p->pagetable = 0;
  p->sz = 0;
  p->pid = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if (pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if (mappages(pagetable, TRAMPOLINE, PGSIZE, (uint64)trampoline,
               PTE_R | PTE_X) < 0) {
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe page just below the trampoline page, for
  // trampoline.S.
  if (mappages(pagetable, TRAPFRAME, PGSIZE, (uint64)(p->trapframe),
               PTE_R | PTE_W) < 0) {
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;

  p->cwd = namei("/");

  #ifdef MLFQ
    mlfq_init_proc(p, MLFQ_QUEUE_1);
  #endif

#ifdef MLFQ
  p->queue_enter_tick = ticks;
  p->waiting_ticks = 0;
#endif
  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  sz = p->sz;
  if (n > 0) {
    if (sz + n > TRAPFRAME) {
      return -1;
    }
    if ((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0) {
      return -1;
    }
  } else if (n < 0) {
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
kfork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if ((np = allocproc()) == 0) {
    return -1;
  }

  // Copy user memory from parent to child.
  if (uvmcopy(p->pagetable, np->pagetable, p->sz) < 0) {
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for (i = 0; i < NOFILE; i++)
    if (p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));
  #ifdef MLFQ
    mlfq_init_proc(np, MLFQ_QUEUE_3);
  #endif

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&np->lock);
#ifdef MLFQ
  np->queue_enter_tick = ticks;
  np->waiting_ticks = 0;
#endif
  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for (pp = proc; pp < &proc[NPROC]; pp++) {
    if (pp->parent == p) {
      pp->parent = initproc;
      wakeup(initproc);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
kexit(int status)
{
  struct proc *p = myproc();

  if (p == initproc)
    panic("init exiting");

  // Close all open files.
  for (int fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd]) {
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);

  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
kwait(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for (;;) {
    // Scan through table looking for exited children.
    havekids = 0;
    for (pp = proc; pp < &proc[NPROC]; pp++) {
      if (pp->parent == p) {
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if (pp->state == ZOMBIE) {
          // Found one.
          pid = pp->pid;
          if (addr != 0 &&
              copyout(p->pagetable, p->sz, addr, (char *)&pp->xstate,
                      sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          pp->parent = 0;
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children.
    if (!havekids || killed(p)) {
      release(&wait_lock);
      return -1;
    }

    // Wait for a child to exit.
    sleep_prepare(p); //DOC: wait-sleep
    release(&wait_lock);
    sleep();
    acquire(&wait_lock);
  }
}

// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();

  c->proc = 0;

  for (;;) {
    intr_on();
    intr_off();

    int found = 0;

#ifdef MLFQ
    p = mlfq_pick_next();
    if (p != 0) {
      c->proc = p;
      swtch(&c->context, &p->context);
      mycpu()->intena = 0;
      c->proc = 0;
      release(&p->lock);
      found = 1;
    }

#elif defined(CFS)
    p = cfs_pick_next();
    if (p != 0) {
      c->proc = p;
      swtch(&c->context, &p->context);
      mycpu()->intena = 0;
      c->proc = 0;
      release(&p->lock);
      found = 1;
    }

#else
    /*
     * Original Round Robin scheduler.
     */
    for (p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);

      if (p->state == RUNNABLE) {
        p->state = RUNNING;
        c->proc = p;

        swtch(&c->context, &p->context);

        mycpu()->intena = 0;
        c->proc = 0;
        found = 1;
      }

      release(&p->lock);
    }

#endif

    if (found == 0)
      asm volatile("wfi");
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if (!holding(&p->lock))
    panic("sched p->lock");
  if (mycpu()->noff != 1)
    panic("sched locks");
  if (p->state == RUNNING)
    panic("sched RUNNING");
  if (intr_get())
    panic("sched interruptible");

  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
#ifdef MLFQ
    p->waiting_ticks = 0;
    p->queue_enter_tick = ticks;
#endif
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  extern char userret[];
  static int first = 1;
  struct proc *p = myproc();

  // Still holding p->lock from scheduler.
  release(&p->lock);

  if (first) {
    first = 0;

    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    fsinit(ROOTDEV);

    // We can invoke kexec() now that file system is initialized.
    // Put the return value (argc) of kexec into a0.
    p->trapframe->a0 = kexec("/init", (char *[]){"/init", 0});
    if (p->trapframe->a0 == -1) {
      panic("exec");
    }
  }

  // return to user space, mimicing usertrap()'s return.
  prepare_return();
  uint64 satp = MAKE_SATP(p->pagetable);
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
}

// Register current process as waiting for wakeups on chan.
void
sleep_prepare(void *chan)
{
  struct proc *p = myproc();

  acquire(&p->lock);
  if (chan == 0)
    panic("sleep_prepare: zero chan");
  p->chan = chan;
  release(&p->lock);
}

// Put the thread to sleep.  Assumes sleep_prepare() was called before.
// If the channel registered by sleep_prepare() has been woken up in
// the meantime, do not go to sleep, and instead return immediately.
void
sleep(void)
{
  struct proc *p = myproc();

  acquire(&p->lock);
  if (p->chan != 0) {
    p->state = SLEEPING;
    sched();
  }
  release(&p->lock);
}

// Wake up all processes sleeping on channel chan.

void
wakeup(void *chan)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->chan == chan) {
      if (p->state == SLEEPING) {
        p->state = RUNNABLE;

#ifdef MLFQ
        p->queue_enter_tick = ticks;
        p->waiting_ticks = 0;
#endif

#ifdef CFS
        cfs_normalize_vruntime(p);
#endif
      }

      // Clear the channel to prevent sleeping
      // if the wakeup happened before sleep().
      p->chan = 0;
    }

    release(&p->lock);
  }
}


// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kkill(int pid)
{
  struct proc *p;

  if (pid == 0)
    return -1;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->pid == pid) {
      p->killed = 1;
      if (p->state == SLEEPING) {
        // Wake process from sleep().
        p->state = RUNNABLE;
      #ifdef MLFQ
        p->queue_enter_tick = ticks;
        p->waiting_ticks = 0;
      #endif
      #ifdef CFS
        cfs_normalize_vruntime(p);
      #endif
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

void
setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
killed(struct proc *p)
{
  int k;

  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if (user_dst) {
    return copyout(p->pagetable, p->sz, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if (user_src) {
    return copyin(p->pagetable, p->sz, dst, src, len);
  } else {
    memmove(dst, (char *)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
    // clang-format off
    [UNUSED]    = "unused",
    [USED]      = "used",
    [SLEEPING]  = "sleep ",
    [RUNNABLE]  = "runble",
    [RUNNING]   = "run   ",
    [ZOMBIE]    = "zombie"
    // clang-format on
  };
  struct proc *p;
  char *state;

  printk("\n");
  for (p = proc; p < &proc[NPROC]; p++) {
    if (p->state == UNUSED)
      continue;
    if (p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printk("%d %s %s nice=%d vruntime=%lu",
       p->pid, state, p->name, p->nice, p->vruntime);
    printk("\n");
  }
}
