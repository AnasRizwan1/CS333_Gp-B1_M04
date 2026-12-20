// pstreetest: reproducible tests for the pstree command and getprocs().
//
// Usage: pstreetest          run all tests
//        pstreetest N ...    run only the listed tests (1-6)
//
//   1  children and a grandchild (normal operation)
//   2  parent exits: grandchild is reparented to init
//   3  zombie child stays in the tree until its parent waits
//   4  invalid input (pstree arguments and getprocs arguments)
//   5  full process table (boundary)
//   6  deep fork chain (boundary: deep recursion in pstree)
//
// Each test builds the exact output pstree should print from the real
// pids, runs /pstree with its stdout and stderr captured through a pipe,
// and compares expected with actual. Run with CPUS=1 (make qemu CPUS=1)
// so that "running" is only ever the pstree process itself.
//
// Synchronisation is done with pipes, not timing: helper processes block
// in read() on a "go" pipe, so they are reliably in the "sleeping" state
// when the snapshot is taken, and they exit when the go pipe is closed.

#include "kernel/types.h"
#include "kernel/param.h"
#include "kernel/procinfo.h"
#include "user/user.h"

#define OUTSZ 16384 // the depth-60 tree in test 6 is about 9 KB

static char out[OUTSZ]; // captured pstree output
static int outlen;
static int lastpid;     // pid of the most recent pstree run
static char expbuf[2048];  // expected output being built
static int explen;
static int reaped[NPROC]; // children reaped while waiting for pstree
static int nreaped;
static struct procinfo snap[NPROC];
static int passed, failed;

// ---- small string helpers (xv6 has no sprintf/strstr) ----

static void
ecat(char *s)
{
  while (*s && explen < sizeof(expbuf) - 1)
    expbuf[explen++] = *s++;
  expbuf[explen] = 0;
}

static char *
itoa(int n)
{
  static char buf[4][16];
  static int which;
  char *b = buf[which++ % 4];
  char tmp[16];
  int i = 0, j = 0;

  if (n < 0) {
    b[j++] = '-';
    n = -n;
  }
  do {
    tmp[i++] = '0' + n % 10;
    n /= 10;
  } while (n > 0);
  while (i > 0)
    b[j++] = tmp[--i];
  b[j] = 0;
  return b;
}

static void
ereset(void)
{
  explen = 0;
  expbuf[0] = 0;
}

// Append one expected tree line: <pre><name>(<pid>) [<state>]
static void
eline(char *pre, char *name, int pid, char *state)
{
  ecat(pre);
  ecat(name);
  ecat("(");
  ecat(itoa(pid));
  ecat(") [");
  ecat(state);
  ecat("]\n");
}

static int
contains(char *hay, char *needle)
{
  int n = strlen(needle);
  for (; *hay; hay++)
    if (memcmp(hay, needle, n) == 0)
      return 1;
  return 0;
}

static int
countlines(char *s)
{
  int n = 0;
  for (; *s; s++)
    if (*s == '\n')
      n++;
  return n;
}

static void
check(char *what, int ok)
{
  printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
  if (ok)
    passed++;
  else
    failed++;
}

// Compare captured output with expbuf[]; print both on mismatch.
static void
checkoutput(char *what)
{
  int ok = strcmp(out, expbuf) == 0;
  check(what, ok);
  if (!ok)
    printf("  --- expected ---\n%s  --- actual ---\n%s", expbuf, out);
}

// ---- process helpers ----

// State of pid in a fresh snapshot, or -1 if pid is not in the table.
static int
pstate(int pid)
{
  int n = getprocs(snap, NPROC);
  for (int i = 0; i < n; i++)
    if (snap[i].pid == pid)
      return snap[i].state;
  return -1;
}

static int
ppidof(int pid)
{
  int n = getprocs(snap, NPROC);
  for (int i = 0; i < n; i++)
    if (snap[i].pid == pid)
      return snap[i].ppid;
  return -1;
}

// Poll (up to ~2 s) until pid is in the given state (-1 = gone).
static int
waitstate(int pid, int state)
{
  for (int t = 0; t < 200; t++) {
    if (pstate(pid) == state)
      return 1;
    pause(1);
  }
  return 0;
}

// Wait for a specific child, unless it was already reaped earlier.
static void
reap(int pid)
{
  for (int i = 0; i < nreaped; i++)
    if (reaped[i] == pid) {
      reaped[i] = reaped[--nreaped];
      return;
    }
  int w;
  while ((w = wait(0)) >= 0 && w != pid)
    if (nreaped < NPROC)
      reaped[nreaped++] = w;
}

// Run "pstree [a1] [a2]" with stdout+stderr captured into out[].
// Returns pstree's exit status, or -100 if it could not be started.
// xv6 wait() reaps any child, so other children reaped while waiting
// for pstree are remembered in reaped[].
static int
runpstree(char *a1, char *a2, int show)
{
  int p[2], pid, r, st = -1, w;

  outlen = 0;
  out[0] = 0;
  if (pipe(p) < 0)
    return -100;
  if ((pid = fork()) < 0) {
    close(p[0]);
    close(p[1]);
    return -100;
  }
  if (pid == 0) {
    char *argv[4];
    int n = 0;
    close(p[0]);
    close(1);
    dup(p[1]);
    close(2);
    dup(p[1]);
    close(p[1]);
    argv[n++] = "pstree";
    if (a1)
      argv[n++] = a1;
    if (a2)
      argv[n++] = a2;
    argv[n] = 0;
    exec("pstree", argv);
    fprintf(2, "exec pstree failed\n");
    exit(99);
  }
  lastpid = pid;
  close(p[1]);
  for (;;) {
    if (outlen < OUTSZ - 1) {
      if ((r = read(p[0], out + outlen, OUTSZ - 1 - outlen)) <= 0)
        break;
      outlen += r;
    } else {
      // Buffer full: keep draining so pstree never blocks on the pipe.
      char junk[64];
      if (read(p[0], junk, sizeof(junk)) <= 0)
        break;
      printf("  (warning: pstree output truncated)\n");
    }
  }
  out[outlen] = 0;
  close(p[0]);
  while ((w = wait(&st)) >= 0 && w != pid)
    if (nreaped < NPROC)
      reaped[nreaped++] = w;

  if (show) {
    printf("  $ pstree%s%s%s%s\n", a1 ? " " : "", a1 ? a1 : "",
           a2 ? " " : "", a2 ? a2 : "");
    printf("%s", out);
  }
  return st;
}

// Child side of a helper: report our pid on rdy, then block on go
// until the parent closes it. Never returns.
static void
helper(int go[2], int rdy[2])
{
  int me = getpid();
  char c;

  close(go[1]);
  close(rdy[0]);
  write(rdy[1], &me, sizeof(me));
  close(rdy[1]);
  read(go[0], &c, 1); // blocks: "sleeping"
  close(go[0]);
  exit(0);
}

static int
readpid(int fd)
{
  int pid = -1;
  if (read(fd, &pid, sizeof(pid)) != sizeof(pid))
    return -1;
  return pid;
}

// ---- tests ----

// Test 1: P -> A -> G and P -> B.
static void
test_tree(void)
{
  int go[2], rdy[2], me = getpid(), a, g, b;

  printf("\n== Test 1: children and a grandchild ==\n");
  pipe(go);
  pipe(rdy);

  if ((a = fork()) == 0) {
    // A: create grandchild G, then behave as a helper itself.
    if (fork() == 0)
      helper(go, rdy); // G
    helper(go, rdy);   // A
  }
  // A and G both report; read both pids before forking B so that
  // pid order is A < G < B.
  int p1 = readpid(rdy[0]), p2 = readpid(rdy[0]);
  g = (p1 == a) ? p2 : p1;
  if ((b = fork()) == 0)
    helper(go, rdy);
  readpid(rdy[0]);
  close(rdy[0]);
  close(rdy[1]);

  waitstate(a, PI_SLEEPING);
  waitstate(g, PI_SLEEPING);
  waitstate(b, PI_SLEEPING);
  printf("  parent P=%d, children A=%d B=%d, grandchild G=%d (child of A)\n",
         me, a, b, g);

  int st = runpstree(itoa(me), 0, 1);
  ereset();
  eline("", "pstreetest", me, "sleeping");
  eline("|-- ", "pstreetest", a, "sleeping");
  eline("|   `-- ", "pstreetest", g, "sleeping");
  eline("|-- ", "pstreetest", b, "sleeping");
  eline("`-- ", "pstree", lastpid, "running");
  checkoutput("subtree of P shows A, G nested under A, B, and pstree");
  check("pstree exit status 0", st == 0);

  st = runpstree(itoa(a), 0, 1);
  ereset();
  eline("", "pstreetest", a, "sleeping");
  eline("`-- ", "pstreetest", g, "sleeping");
  checkoutput("pstree A shows only A and its child G");

  close(go[1]); // release A, G, B
  close(go[0]);
  reap(a);
  reap(b);
}

// Test 2: P -> M -> G; M exits; G is reparented to init (pid 1).
static void
test_reparent(void)
{
  int go[2], rdy[2], cmd[2], me = getpid(), m, g;
  char c = 'x';

  printf("\n== Test 2: parent exits, child is reparented to init ==\n");
  pipe(go);
  pipe(rdy);
  pipe(cmd);

  if ((m = fork()) == 0) {
    // M: create G, report, then wait for the "exit" command.
    if (fork() == 0) {
      close(cmd[0]);
      close(cmd[1]);
      helper(go, rdy); // G
    }
    int self = getpid();
    close(go[0]);
    close(go[1]);
    close(rdy[0]);
    close(cmd[1]);
    write(rdy[1], &self, sizeof(self));
    close(rdy[1]);
    read(cmd[0], &c, 1);
    exit(0); // M exits without waiting for G
  }
  close(cmd[0]);
  int p1 = readpid(rdy[0]), p2 = readpid(rdy[0]);
  g = (p1 == m) ? p2 : p1;
  close(rdy[0]);
  close(rdy[1]);
  waitstate(m, PI_SLEEPING);
  waitstate(g, PI_SLEEPING);
  printf("  parent P=%d, middle M=%d, grandchild G=%d\n", me, m, g);

  printf("  [before] M is alive\n");
  runpstree(itoa(me), 0, 1);
  ereset();
  eline("", "pstreetest", me, "sleeping");
  eline("|-- ", "pstreetest", m, "sleeping");
  eline("|   `-- ", "pstreetest", g, "sleeping");
  eline("`-- ", "pstree", lastpid, "running");
  checkoutput("G is under M before M exits");

  printf("  [M exits] P has not called wait() yet\n");
  write(cmd[1], &c, 1);
  close(cmd[1]);
  check("M becomes a zombie", waitstate(m, PI_ZOMBIE));
  check("G's parent is now init (ppid 1)", ppidof(g) == 1);

  runpstree(itoa(me), 0, 1);
  ereset();
  eline("", "pstreetest", me, "sleeping");
  eline("|-- ", "pstreetest", m, "zombie");
  eline("`-- ", "pstree", lastpid, "running");
  checkoutput("P still has zombie M, but G is no longer under P");

  runpstree("1", 0, 1);
  ereset();
  ecat("\n`-- pstreetest(");
  ecat(itoa(g));
  ecat(") [sleeping]\n");
  check("G appears as a direct child of init", contains(out, expbuf));

  printf("  [P reaps M]\n");
  reap(m);
  runpstree(itoa(me), 0, 1);
  ereset();
  eline("", "pstreetest", me, "sleeping");
  eline("`-- ", "pstree", lastpid, "running");
  checkoutput("after wait() M is gone from the table");

  close(go[1]); // release G; init must reap it
  close(go[0]);
  check("orphan G exits and is reaped by init", waitstate(g, -1));
}

// Test 3: a child that has exited stays in the tree as a zombie.
static void
test_zombie(void)
{
  int me = getpid(), z;

  printf("\n== Test 3: zombie child ==\n");
  if ((z = fork()) == 0)
    exit(7);
  check("child Z becomes a zombie", waitstate(z, PI_ZOMBIE));
  runpstree(itoa(me), 0, 1);
  ereset();
  eline("", "pstreetest", me, "sleeping");
  eline("|-- ", "pstreetest", z, "zombie");
  eline("`-- ", "pstree", lastpid, "running");
  checkoutput("zombie Z is shown under its parent");
  reap(z);
  check("after wait() Z is gone", pstate(z) == -1);
}

// Test 4: invalid input to pstree and to getprocs().
static void
test_invalid(void)
{
  struct procinfo few[2];
  int st, n;

  printf("\n== Test 4: invalid input ==\n");

  st = runpstree("abc", 0, 1);
  check("non-numeric pid rejected, exit 1",
        st == 1 && contains(out, "invalid pid 'abc'"));
  st = runpstree("0", 0, 1);
  check("pid 0 rejected, exit 1", st == 1 && contains(out, "invalid pid"));
  st = runpstree("-1", 0, 1);
  check("negative pid rejected, exit 1",
        st == 1 && contains(out, "invalid pid"));
  st = runpstree("12x", 0, 1);
  check("pid with trailing junk rejected, exit 1",
        st == 1 && contains(out, "invalid pid"));
  st = runpstree("999", 0, 1);
  check("pid not in the table reported, exit 1",
        st == 1 && contains(out, "no process with pid 999"));
  st = runpstree("1", "2", 1);
  check("too many arguments gives usage, exit 1",
        st == 1 && contains(out, "usage: pstree [pid]"));
  st = runpstree("1", 0, 0);
  check("valid pid 1 still works, exit 0",
        st == 0 && memcmp(out, "init(1) [sleeping]\n", 19) == 0);

  printf("  getprocs() argument checks:\n");
  check("getprocs(buf, 0) == -1", getprocs(snap, 0) == -1);
  check("getprocs(buf, -5) == -1", getprocs(snap, -5) == -1);
  check("getprocs(0, 10) == -1 (null buffer)", getprocs(0, 10) == -1);
  check("getprocs(kernel address, 10) == -1",
        getprocs((struct procinfo *)0x80000000L, 10) == -1);
  check("getprocs(unmapped address, 10) == -1",
        getprocs((struct procinfo *)0x3000000000L, 10) == -1);
  n = getprocs(few, 2);
  check("getprocs(buf, 2) returns only 2 entries", n == 2);
  n = getprocs(snap, 1000);
  check("getprocs(buf, 1000) is capped and returns all active",
        n >= 3 && n <= NPROC);
}

// Test 5: fill the process table, then look at it.
static void
test_full(void)
{
  int go[2], me = getpid(), k = 0, pid, st, n;
  char c = 'x';

  printf("\n== Test 5: full process table (NPROC = %d) ==\n", NPROC);
  pipe(go);
  for (;;) {
    pid = fork();
    if (pid < 0)
      break;
    if (pid == 0) {
      close(go[1]);
      read(go[0], &c, 1);
      exit(0);
    }
    k++;
  }
  printf("  forked %d children before fork() failed\n", k);
  n = getprocs(snap, NPROC);
  check("getprocs returns NPROC entries when the table is full", n == NPROC);

  st = runpstree(itoa(me), 0, 0);
  check("pstree cannot start while the table is full (fork fails)",
        st == -100);

  write(go[1], &c, 1); // let exactly one child exit
  pid = wait(0);
  k--;
  printf("  released one child (pid %d) to free a slot\n", pid);

  st = runpstree(itoa(me), 0, 0);
  printf("  $ pstree %d   (%d lines; first 3 and last 2 shown)\n", me,
         countlines(out));
  {
    // Show only the first 3 and last 2 lines of the long listing.
    int line = 0, total = countlines(out);
    char *s = out;
    while (*s) {
      char *e = s;
      while (*e && *e != '\n')
        e++;
      if (line < 3 || line >= total - 2)
        write(1, s, e - s + 1);
      else if (line == 3)
        printf("  ...\n");
      line++;
      s = (*e) ? e + 1 : e;
    }
  }
  check("pstree prints P, every child and itself (k + 2 lines)",
        st == 0 && countlines(out) == k + 2);

  close(go[1]);
  close(go[0]);
  while (k-- > 0)
    wait(0);
  check("all children reaped, table back to normal",
        getprocs(snap, NPROC) < 10);
}

// Test 6: a chain P -> c1 -> c2 -> ... -> cD.
// 60 levels + init + sh + pstreetest + pstree = 64 = NPROC: the deepest
// tree the process table can hold.
#define DEPTH 60
// Each process in the chain forks the next one; the last (level DEPTH)
// reports its pid. All of them then block on go until it is closed.
static void
chain(int go[2], int rdy[2])
{
  char c;
  int level = 1, child = -1;

  while (level < DEPTH) {
    child = fork();
    if (child != 0)
      break;      // parent (or fork failure): stay at this level
    level++;      // child: go one level deeper
    child = -1;
  }
  close(go[1]);
  if (level == DEPTH) {
    int me = getpid();
    write(rdy[1], &me, sizeof(me));
  }
  close(rdy[0]);
  close(rdy[1]);
  read(go[0], &c, 1);
  if (child > 0)
    wait(0);
  exit(0);
}

static void
test_deep(void)
{
  int go[2], rdy[2], me = getpid(), first, leaf, st, i;

  printf("\n== Test 6: deep fork chain (depth %d) ==\n", DEPTH);
  pipe(go);
  pipe(rdy);
  if ((first = fork()) == 0)
    chain(go, rdy);
  leaf = readpid(rdy[0]);
  close(rdy[0]);
  close(rdy[1]);
  waitstate(leaf, PI_SLEEPING);

  st = runpstree(itoa(me), 0, 0);
  // The leaf sits DEPTH levels below P: 4*(DEPTH-1) chars of prefix,
  // then "`-- ".
  ereset();
  for (i = 0; i < DEPTH - 1; i++)
    ecat(i == 0 ? "|   " : "    ");
  ecat("`-- pstreetest(");
  ecat(itoa(leaf));
  ecat(") [sleeping]\n");
  printf("  $ pstree %d   (%d lines); deepest line:\n%s", me,
         countlines(out), expbuf);
  check("pstree prints P, the whole chain and itself (DEPTH + 2 lines)",
        st == 0 && countlines(out) == DEPTH + 2);
  check("leaf is indented DEPTH levels deep", contains(out, expbuf));

  close(go[1]);
  close(go[0]);
  reap(first);
}

int
main(int argc, char *argv[])
{
  int run[7] = {0};

  if (argc == 1) {
    for (int i = 1; i <= 6; i++)
      run[i] = 1;
  } else {
    for (int i = 1; i < argc; i++) {
      int t = atoi(argv[i]);
      if (t < 1 || t > 6) {
        fprintf(2, "usage: pstreetest [1-6 ...]\n");
        exit(1);
      }
      run[t] = 1;
    }
  }

  printf("pstreetest: pid %d\n", getpid());
  if (run[1])
    test_tree();
  if (run[2])
    test_reparent();
  if (run[3])
    test_zombie();
  if (run[4])
    test_invalid();
  if (run[5])
    test_full();
  if (run[6])
    test_deep();

  printf("\npstreetest: %d passed, %d failed\n", passed, failed);
  exit(failed ? 1 : 0);
}
