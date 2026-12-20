#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"
#include "vm.h"
#include "procinfo.h"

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

// The whole snapshot (NPROC entries) must fit in the one page we kalloc.
_Static_assert(NPROC * sizeof(struct procinfo) <= PGSIZE,
               "procinfo snapshot does not fit in a page");

// int getprocs(struct procinfo *buf, int max)
// Copy a snapshot of up to max active processes into the user buffer.
// Returns the number of entries copied, or -1 if max <= 0 or buf is
// not a valid, writable user address.
uint64
sys_getprocs(void)
{
  uint64 ubuf;
  int max, n;
  struct procinfo *kbuf;

  argaddr(0, &ubuf);
  argint(1, &max);
  if (max <= 0 || ubuf == 0)
    return -1;
  if (max > NPROC)
    max = NPROC;

  // Build the snapshot in a kernel page, then copy it out after all
  // process locks are released (copyout may need to fault in pages).
  if ((kbuf = (struct procinfo *)kalloc()) == 0)
    return -1;
  n = procsnapshot(kbuf, max);
  struct proc *p = myproc();
  if (copyout(p->pagetable, p->sz, ubuf, (char *)kbuf,
              n * sizeof(struct procinfo)) < 0)
    n = -1;
  kfree(kbuf);
  return n;
}
