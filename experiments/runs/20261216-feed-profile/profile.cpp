// Sampling profile of Reconstructor::apply (Linux, x86-64). Every 1 ms of CPU
// time the running instruction is recorded, only inside the timed loop.
//   g++ -std=c++20 -O3 -DNDEBUG -g -no-pie -I<includes> profile.cpp <libs>
#define main bench_main
#include "benchmarks/feed_bench.cpp"
#undef main
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
static void* g_pc[1 << 20];
static volatile std::size_t g_n = 0;
static volatile bool g_on = false;
static void on_prof(int, siginfo_t*, void* c) {
  if (g_on && g_n < (1u << 20)) { g_pc[g_n] = reinterpret_cast<void*>(static_cast<ucontext_t*>(c)->uc_mcontext.gregs[REG_RIP]); g_n = g_n + 1; }
}
int main(int argc, char** argv) {
  const std::string name = argv[1];
  const int rounds = argc > 2 ? std::atoi(argv[2]) : 20;
  const auto defs = bench::all_workloads();
  const auto def = std::find_if(defs.begin(), defs.end(), [&](const auto& d) { return d.name == name; });
  const Input in = make_input(*def, 1001);
  struct sigaction sa {};
  sa.sa_sigaction = on_prof;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigaction(SIGPROF, &sa, nullptr);
  itimerval t{{0, 1000}, {0, 1000}};
  setitimer(ITIMER_PROF, &t, nullptr);
  for (int i = 0; i < rounds; ++i) {
    Reconstructor books = make_books(false);
    for (const MdEvent& e : in.prefill) if (books.apply(e) != ApplyError::None) return 1;
    g_on = true;
    for (const MdEvent& e : in.events) if (books.apply(e) != ApplyError::None) return 1;
    g_on = false;
    if (books.snapshot(1) != in.truth) return 1;
  }
  for (std::size_t i = 0; i < g_n; ++i) std::printf("%p\n", g_pc[i]);
  std::fprintf(stderr, "%s levels bid %zu ask %zu resting %zu\n", name.c_str(), in.truth.bids.size(), in.truth.asks.size(), in.truth.order_count());
}
