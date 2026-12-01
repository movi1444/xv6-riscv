#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"
#include "vm.h"
#include "pinfo.h"

extern struct proc proc[NPROC];
extern struct spinlock wait_lock;

uint64
sys_exit(void)
{
  int n;
  argint(0, &n);
  kexit(n);
  return 0; // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  return kfork();
}

uint64
sys_wait(void)
{
  uint64 p;
  argaddr(0, &p);
  return kwait(p);
}

uint64
sys_sbrk(void)
{
  uint64 addr;
  int t;
  int n;

  argint(0, &n);
  argint(1, &t);
  addr = myproc()->sz;

  if (t == SBRK_EAGER || n < 0) {
    if (growproc(n) < 0) {
      return -1;
    }
  } else {
    // Lazily allocate memory for this process: increase its memory
    // size but don't allocate memory. If the processes uses the
    // memory, vmfault() will allocate it.
    if (addr + n < addr)
      return -1;
    if (addr + n > TRAPFRAME)
      return -1;
    myproc()->sz += n;
  }
  return addr;
}

uint64
sys_pause(void)
{
  int n;
  uint ticks0;

  argint(0, &n);
  if (n < 0)
    n = 0;
  acquire(&tickslock);
  ticks0 = ticks;
  while (ticks - ticks0 < n) {
    if (killed(myproc())) {
      release(&tickslock);
      return -1;
    }
    sleep_prepare(&ticks);
    release(&tickslock);
    sleep();
    acquire(&tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64
sys_kill(void)
{
  int pid;

  argint(0, &pid);
  return kkill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

uint64
sys_getprocs(void)
{
    uint64 user_buf;
    int max;
    
    argint(0, &max);
    argaddr(1, &user_buf);

    if (max <= 0 || user_buf == 0)
        return -1;

    if (max > NPROC)
        max = NPROC;

    struct pinfo info[NPROC];
    int count = 0;
    struct proc *p;

    for (p = proc; p < &proc[NPROC] && count < max; p++) {
      acquire(&wait_lock);
      acquire(&p->lock);

      if (p->state != UNUSED) {
          info[count].pid = p->pid;

          if (p->parent == 0)
              info[count].ppid = 0;
          else
              info[count].ppid = p->parent->pid;

          info[count].state = p->state;
          info[count].sz = p->sz;
          info[count].queue = p->queue;
          info[count].waiting_ticks = p->waiting_ticks;
          info[count].burst_time = p->burst_time;
          info[count].confidence = p->confidence;

          safestrcpy(info[count].name,
                    p->name,
                    sizeof(info[count].name));

            count++;
        }

        release(&p->lock);
        release(&wait_lock);
    }

    if (count == 0)
        return 0;

    if (copyout(myproc()->pagetable,
            myproc()->sz,
            user_buf,
            (char *)info,
            count * sizeof(struct pinfo)) < 0)
    return -1;

    return count;
}

uint64
sys_setburst(void)
{
    int burst_time, confidence;
    argint(0, &burst_time);
    argint(1, &confidence);

    if (burst_time <= 0)
        return -1;
    if (confidence < 0 || confidence > 100)
        return -1;

    struct proc *p = myproc();

    acquire(&p->lock);
    p->burst_time = burst_time;
    p->confidence = confidence;
    release(&p->lock);

    return 0;
}

uint64
sys_setnice(void)
{
  int pid, nice;

  argint(0, &pid);
  argint(1, &nice);

  int weight = nice_to_weight(nice);
  if (weight < 0)
    return -1;

  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->state != UNUSED && p->pid == pid) {
      p->nice = nice;
      p->weight = weight;
      release(&p->lock);
      return 0;
    }

    release(&p->lock);
  }

  return -1;
}