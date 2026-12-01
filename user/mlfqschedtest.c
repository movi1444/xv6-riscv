
#include "kernel/types.h"
#include "user/user.h"

#define AGING_LIMIT 800
#define TEST_MARGIN 50
#define RR_ROUNDS 8

static void
check(const char *name, int passed)
{
  printf("%s: %s\n", name, passed ? "PASS" : "FAIL");
}

// Busy-wait for the requested number of global timer ticks.
// This process does not voluntarily yield.
static void
run_for_ticks(int duration)
{
  int start = uptime();

  while (uptime() - start < duration);
}

// Read exactly count bytes from a pipe.
static int
read_exact(int fd, char *buffer, int count)
{
  int total = 0;
  int n;

  while (total < count) {
    n = read(fd, buffer + total, count - total);

    if (n <= 0)
      return -1;

    total += n;
  }

  return total;
}

// ------------------------------------------------------------
// Queue 1: Round Robin
// ------------------------------------------------------------

static int
test_queue1_rr(void)
{
  int fd[2];
  int child1, child2;
  int passed = 1;
  char trace[RR_ROUNDS * 2];

  printf("\n--- Queue 1: Round Robin ---\n");

  if (pipe(fd) < 0) {
    check("create trace pipe", 0);
    return 0;
  }

  child1 = fork();

  if (child1 < 0) {
    check("fork first child", 0);
    close(fd[0]);
    close(fd[1]);
    return 0;
  }

  if (child1 == 0) {
    char marker = 'A';

    close(fd[0]);

    // Remain RUNNABLE until Aging promotes this process
    // from Queue 3 to Queue 2 and then to Queue 1.
    for (int i = 0; i < RR_ROUNDS; i++) {
      write(fd[1], &marker, 1);
      run_for_ticks(6);
    }

    close(fd[1]);
    exit(0);
  }

  child2 = fork();

  if (child2 < 0) {
    check("fork second child", 0);

    kill(child1);
    wait(0);

    close(fd[0]);
    close(fd[1]);
    return 0;
  }

  if (child2 == 0) {
    char marker = 'B';

    close(fd[0]);

    for (int i = 0; i < RR_ROUNDS; i++) {
      write(fd[1], &marker, 1);
      run_for_ticks(6);
    }

    close(fd[1]);
    exit(0);
  }

  check("fork two children", 1);

  // Both children remain RUNNABLE while the parent occupies
  // the CPU in Queue 3.
  run_for_ticks(2 * AGING_LIMIT + TEST_MARGIN);

  printf("Both children should now be in Queue 1.\n");

  close(fd[1]);

  // The parent blocks here, allowing the two Queue 1
  // processes to execute.
  wait(0);
  wait(0);

  check("both children terminated", 1);

  int n = read_exact(fd[0], trace, RR_ROUNDS * 2);
  close(fd[0]);

  check("received all scheduling markers",
        n == RR_ROUNDS * 2);

  if (n != RR_ROUNDS * 2)
    return 0;

  // With two continuously runnable Queue 1 processes,
  // Round Robin should alternate their execution.
  for (int i = 1; i < RR_ROUNDS * 2; i++) {
    if (trace[i] == trace[i - 1]) {
      passed = 0;
      break;
    }
  }

  printf("Execution order: ");

  for (int i = 0; i < RR_ROUNDS * 2; i++)
    printf("%c", trace[i]);

  printf("\n");

  check("Queue 1 processes alternate execution", passed);

  return passed;
}

// ------------------------------------------------------------
// Queue 2: Probabilistic Scheduling
// ------------------------------------------------------------

static void
queue2_child(int ready_read, int ready_write,
             int release_read, int release_write,
             int trace_read, int trace_write,
             char marker, int burst, int confidence)
{
  char signal;
  char release_signal;

  close(ready_read);
  close(release_write);
  close(trace_read);

  // Each child configures its own scheduling parameters.
  if (setburst(burst, confidence) < 0)
    exit(1);

  // Notify the parent that configuration is complete.
  signal = marker;

  if (write(ready_write, &signal, 1) != 1)
    exit(1);

  close(ready_write);

  // Wait until the parent releases both children.
  if (read(release_read, &release_signal, 1) != 1)
    exit(1);

  close(release_read);

  // The parent keeps the CPU until both processes have
  // aged into Queue 2.
  if (write(trace_write, &marker, 1) != 1)
    exit(1);

  close(trace_write);
  exit(0);
}

static int
test_queue2_priority(void)
{
  int ready[2];
  int release[2];
  int trace_pipe[2];

  int child1, child2;
  char ready_trace[2];
  char result[2];
  char release_signals[2] = {'X', 'Y'};

  int passed = 1;

  printf("\n--- Queue 2: Probabilistic Scheduling ---\n");

  if (pipe(ready) < 0 ||
      pipe(release) < 0 ||
      pipe(trace_pipe) < 0) {
    check("create synchronization pipes", 0);
    return 0;
  }

  child1 = fork();

  if (child1 < 0) {
    check("fork first child", 0);
    return 0;
  }

  if (child1 == 0) {
    queue2_child(
      ready[0], ready[1],
      release[0], release[1],
      trace_pipe[0], trace_pipe[1],
      'A', 1, 100
    );
  }

  child2 = fork();

  if (child2 < 0) {
    check("fork second child", 0);

    kill(child1);
    wait(0);
    return 0;
  }

  if (child2 == 0) {
    queue2_child(
      ready[0], ready[1],
      release[0], release[1],
      trace_pipe[0], trace_pipe[1],
      'B', 100, 0
    );
  }

  check("fork two children", 1);

  // Parent does not need these pipe ends.
  close(ready[1]);
  close(release[0]);
  close(trace_pipe[1]);

  // Wait until both children have configured their parameters
  // and are blocked on the release pipe.
  int n = read_exact(ready[0], ready_trace, 2);

  check("both children configured their parameters", n == 2);

  close(ready[0]);

  if (n != 2) {
    close(release[1]);
    close(trace_pipe[0]);
    kill(child1);
    kill(child2);
    wait(0);
    wait(0);
    return 0;
  }

  // Release both children. They become RUNNABLE.
  check("release both children",
        write(release[1], release_signals, 2) == 2);

  close(release[1]);

  // Keep the parent running so both children can age
  // from Queue 3 into Queue 2.
  run_for_ticks(AGING_LIMIT + TEST_MARGIN);

  printf("Both children should now be in Queue 2.\n");

  // Once the parent blocks, Queue 2 selects the candidate
  // with the lower burst time. A has confidence 100.
  wait(0);
  wait(0);

  check("both children terminated", 1);

  n = read_exact(trace_pipe[0], result, 2);
  close(trace_pipe[0]);

  check("received both scheduling markers", n == 2);

  if (n != 2)
    return 0;

  printf("Execution order: %c%c\n", result[0], result[1]);

  // A: burst_time = 1, confidence = 100
  // B: burst_time = 100, confidence = 0
  //
  // A must be selected first. B is selected afterward
  // through the mandatory last-candidate fallback.
  passed = result[0] == 'A' && result[1] == 'B';

  check("lower burst with confidence 100 is selected first",
        passed);

  return passed;
}

// ------------------------------------------------------------
// Queue 3: First Come First Served
// ------------------------------------------------------------

static int
test_queue3_fcfs(void)
{
  int fd[2];
  int child1, child2;
  char trace[2];
  int passed;

  printf("\n--- Queue 3: FCFS ---\n");

  if (pipe(fd) < 0) {
    check("create trace pipe", 0);
    return 0;
  }

  child1 = fork();

  if (child1 < 0) {
    check("fork first child", 0);
    close(fd[0]);
    close(fd[1]);
    return 0;
  }

  if (child1 == 0) {
    char marker = 'A';

    close(fd[0]);
    write(fd[1], &marker, 1);
    close(fd[1]);

    exit(0);
  }

  // Ensure the first child has an earlier queue-entry time.
  // The parent is in Queue 3 and does not yield on timer ticks.
  run_for_ticks(5);

  child2 = fork();

  if (child2 < 0) {
    check("fork second child", 0);

    kill(child1);
    wait(0);

    close(fd[0]);
    close(fd[1]);
    return 0;
  }

  if (child2 == 0) {
    char marker = 'B';

    close(fd[0]);
    write(fd[1], &marker, 1);
    close(fd[1]);

    exit(0);
  }

  check("fork two children", 1);

  close(fd[1]);

  // Both children are in Queue 3. The first child entered
  // the queue earlier, so FCFS must select it first.
  wait(0);
  wait(0);

  check("both children terminated", 1);

  int n = read_exact(fd[0], trace, 2);
  close(fd[0]);

  check("received both scheduling markers", n == 2);

  if (n != 2)
    return 0;

  printf("Execution order: %c%c\n", trace[0], trace[1]);

  passed = trace[0] == 'A' && trace[1] == 'B';

  check("older Queue 3 process executes first", passed);

  return passed;
}

// ------------------------------------------------------------
// Main
// ------------------------------------------------------------

int
main(void)
{
  int q1_result;
  int q2_result;
  int q3_result;

  printf("\n===== MLFQ SCHEDULER TESTS =====\n");

  q1_result = test_queue1_rr();
  q2_result = test_queue2_priority();
  q3_result = test_queue3_fcfs();

  printf("\n===== FINAL RESULTS =====\n");

  printf("Queue 1 (Round Robin): %s\n",
         q1_result ? "PASS" : "FAIL");

  printf("Queue 2 (Probabilistic): %s\n",
         q2_result ? "PASS" : "FAIL");

  printf("Queue 3 (FCFS): %s\n",
         q3_result ? "PASS" : "FAIL");

  if (q1_result && q2_result && q3_result)
    printf("\nALL SCHEDULER TESTS PASSED!\n");
  else
    printf("\nSOME SCHEDULER TESTS FAILED!\n");

  exit(0);
}
