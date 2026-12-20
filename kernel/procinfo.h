// procinfo.h -- process-table snapshot entry returned by getprocs().
// Shared by the kernel (sysproc.c, proc.c) and user programs (pstree).

#define PI_NAMELEN 16

// Process states as reported to user space.
// Values match enum procstate in kernel/proc.h (checked in proc.c).
#define PI_UNUSED   0
#define PI_USED     1
#define PI_SLEEPING 2
#define PI_RUNNABLE 3
#define PI_RUNNING  4
#define PI_ZOMBIE   5

struct procinfo {
  int pid;              // process ID
  int ppid;             // parent's PID, 0 if the process has no parent
  int state;            // one of PI_* above
  char name[PI_NAMELEN]; // process name (NUL-terminated)
};
