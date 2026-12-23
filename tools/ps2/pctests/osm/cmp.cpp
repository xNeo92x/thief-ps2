// Runs modules with the plain and the fast core and compares every step.
#include "run.cpp"
#include <thread>
#include <atomic>
int main(int c, char **v)
{
   const int seeds = atoi(v[1]);
   int bad = 0; double slow = 0, fast = 0; unsigned long long messages = 0, calls = 0;
   for (int i = 2; i < c; ++i)
      for (int seed = 1; seed <= seeds; ++seed)
      {
         g_osmFast = 0; sResult a = RunModule(v[i], seed, 1, 1000, false);
         g_osmFast = 1; g_osmFastStats = sOsmFastStats(); sResult b = RunModule(v[i], seed, 1, 1000, false);
         size_t n = std::min(a.trail.size(), b.trail.size()), k = 0;
         while (k < n && a.trail[k] == b.trail[k]) ++k;
         const bool same = k == n && a.trail.size() == b.trail.size() && a.errors == b.errors;
         slow += a.seconds; fast += b.seconds; messages += a.messages; calls += a.calls;
         printf("%-14s seed %d: %s  %.2f s -> %.2f s  blocks %u, instructions decoded %u, dropped %u times, hash %016llx%s", strrchr(v[i], '/') + 1, seed, same ? "same" : "DIFFERENT", a.seconds, b.seconds, g_osmFastStats.blocks, g_osmFastStats.instructions, g_osmFastStats.drops, (unsigned long long)a.hash, "\n");
         if (!same) { ++bad; printf("   first difference after step %zu of %zu/%zu\n", k, a.trail.size(), b.trail.size()); for (auto &e : b.errors) if (!a.errors.count(e)) printf("   new: %s\n", e.c_str()); }
      }
   printf("%d different; %llu messages, %llu host calls; %.2f s -> %.2f s\n", bad, messages, calls, slow, fast);
   return bad != 0;
}
