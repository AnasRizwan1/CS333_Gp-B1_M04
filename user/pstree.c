// pstree: display the process tree (parent-child relationships).
//
// Usage: pstree          show every process, starting from the root(s)
//        pstree <pid>    show only the subtree rooted at <pid>
//
// The process list comes from one getprocs() snapshot, so the tree shows
// a single moment in time; processes may start or exit right after it.
//
// Policies:
//  - Root: init (pid 1) is the root of the tree. It is the only process
//    whose ppid is 0.
//  - Missing parent: a process whose parent pid is not in the snapshot is
//    printed as an extra root and marked "(orphan)". In xv6 this should
//    not normally happen, because exit() hands children to init, but a
//    process caught in the middle of fork() (state "used") has no parent
//    pointer yet, so it can briefly appear this way.
//  - Order: children are listed by increasing pid.
//  - Each node is printed as name(pid) [state]; zombies are included
//    because they still occupy a process-table slot until wait().
//  - Errors: a bad pid argument or a pid that is not in the snapshot
//    prints a message to stderr and exits with status 1.

#include "kernel/types.h"
#include "kernel/param.h"
#include "kernel/procinfo.h"
#include "user/user.h"

static struct procinfo procs[NPROC];
static int nprocs;
static char shown[NPROC];          // guards against printing a node twice
static char prefix[4 * NPROC + 1]; // indentation for the current depth

static char *statenames[] = {
  [PI_UNUSED] = "unused",     [PI_USED] = "used",
  [PI_SLEEPING] = "sleeping", [PI_RUNNABLE] = "runnable",
  [PI_RUNNING] = "running",   [PI_ZOMBIE] = "zombie",
};

static char *
statename(int s)
{
  if (s >= 0 && s < sizeof(statenames) / sizeof(statenames[0]) &&
      statenames[s])
    return statenames[s];
  return "???";
}

// Index of pid in procs[], or -1 if it is not in the snapshot.
static int
findpid(int pid)
{
  for (int i = 0; i < nprocs; i++)
    if (procs[i].pid == pid)
      return i;
  return -1;
}

// True if procs[i] should be drawn as a root: it has no parent (init),
// or its parent is missing from the snapshot.
static int
isroot(int i)
{
  return procs[i].ppid == 0 || findpid(procs[i].ppid) < 0;
}

// Sort the snapshot by pid so the output is stable and easy to read.
static void
sortbypid(void)
{
  for (int i = 1; i < nprocs; i++) {
    struct procinfo key = procs[i];
    int j = i - 1;
    while (j >= 0 && procs[j].pid > key.pid) {
      procs[j + 1] = procs[j];
      j--;
    }
    procs[j + 1] = key;
  }
}

static void
printnode(int i, int root)
{
  printf("%s(%d) [%s]", procs[i].name, procs[i].pid,
         statename(procs[i].state));
  if (root && procs[i].ppid != 0)
    printf(" (orphan, ppid %d)", procs[i].ppid);
  printf("\n");
}

// Index of the next not-yet-printed child of procs[i] at or after
// position from (procs[] is sorted by pid), or -1 if there is none.
static int
nextchild(int i, int from)
{
  for (int c = from; c < nprocs; c++)
    if (c != i && !shown[c] && procs[c].ppid == procs[i].pid)
      return c;
  return -1;
}

// Print the children of procs[i]. prefix[] holds the indentation of
// procs[i]'s children; depth is its length in characters.
// Recursion depth is bounded by NPROC and each frame is small, so a long
// fork chain still fits in xv6's one-page user stack.
static void
printchildren(int i, int depth)
{
  int c = nextchild(i, 0);

  while (c >= 0) {
    int next = nextchild(i, c + 1);
    int last = (next < 0);

    shown[c] = 1;
    printf("%s%s", prefix, last ? "`-- " : "|-- ");
    printnode(c, 0);

    // Children of c are indented under it; keep the bar if c has
    // younger siblings still to be printed.
    if (depth + 4 < sizeof(prefix)) {
      strcpy(prefix + depth, last ? "    " : "|   ");
      printchildren(c, depth + 4);
      prefix[depth] = 0;
    }
    c = nextchild(i, c + 1);
  }
}

static void
printtree(int i)
{
  shown[i] = 1;
  printnode(i, isroot(i));
  prefix[0] = 0;
  printchildren(i, 0);
}

// Parse a positive decimal pid; returns -1 if s is not a valid pid.
static int
parsepid(char *s)
{
  int n = 0;

  if (*s == 0)
    return -1;
  for (; *s; s++) {
    if (*s < '0' || *s > '9')
      return -1;
    n = n * 10 + (*s - '0');
    if (n > 1000000000)
      return -1;
  }
  return n > 0 ? n : -1;
}

int
main(int argc, char *argv[])
{
  int pid = 0;

  if (argc > 2) {
    fprintf(2, "usage: pstree [pid]\n");
    exit(1);
  }
  if (argc == 2 && (pid = parsepid(argv[1])) < 0) {
    fprintf(2, "pstree: invalid pid '%s'\n", argv[1]);
    exit(1);
  }

  nprocs = getprocs(procs, NPROC);
  if (nprocs < 0) {
    fprintf(2, "pstree: getprocs failed\n");
    exit(1);
  }
  sortbypid();

  if (pid > 0) {
    int i = findpid(pid);
    if (i < 0) {
      fprintf(2, "pstree: no process with pid %d\n", pid);
      exit(1);
    }
    printtree(i);
    exit(0);
  }

  // Whole tree: every root (init, plus any orphans) in pid order.
  for (int i = 0; i < nprocs; i++)
    if (!shown[i] && isroot(i))
      printtree(i);

  // Anything still unprinted is part of a parent cycle, which a correct
  // kernel never produces; report it instead of silently dropping it.
  for (int i = 0; i < nprocs; i++)
    if (!shown[i]) {
      printf("? ");
      printtree(i);
    }

  exit(0);
}
