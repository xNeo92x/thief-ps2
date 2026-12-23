// Random hierarchies: donors and donor lists of the engine's cached traits
// against a plain search. Built once with the old and once with the new cache.
#include <appagg.h>
#include <trait_.h>
#include <trcache_.h>
#include <traitln_.h>
#include <traitman.h>
#include <traitqdb.h>
#include <objquer_.h>
#include <traisrch.h>
#include <dlisttem.h>
#include <vector>
#include <map>
#include <set>
#include <string>
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#undef min
#undef max
typedef std::vector<ObjID> tList;
static uint64_t g_seed = 1;
static uint32_t Rnd() { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17; return (uint32_t)(g_seed >> 16); }
static int R(int n) { return (int)(Rnd() % (uint32_t)n); }

// The hierarchy
struct sNode { cMetaPropLinks *links; std::vector<ObjID> heirs; std::set<int> traits; };
static std::map<ObjID, sNode> g_nodes;
static LinkID g_nextLink = 1;
MetaPropLinks *GetObjectMetaPropLinks(ObjID obj) { auto it = g_nodes.find(obj); return it == g_nodes.end() ? NULL : it->second.links; }

class cVecQuery : public cBaseObjectQuery
{
   tList m; size_t at;
public:
   cVecQuery(const tList &v) : m(v), at(0) {}
   STDMETHOD_(BOOL,Done)() { return at >= m.size(); }
   STDMETHOD(Next)() { ++at; return S_OK; }
   STDMETHOD_(ObjID,Object)() { return at < m.size() ? m[at] : OBJ_NULL; }
};
static void Heirs(ObjID o, tList &out) { for (ObjID h : g_nodes[o].heirs) { out.push_back(h); Heirs(h, out); } }
unsigned long g_heirQueries;
class cMan : public ITraitManager
{
public:
   DECLARE_UNAGGREGATABLE();
   virtual ~cMan() {}
   STDMETHOD(CreateBaseArchetype)(const char*, ObjID*) { abort(); }
   STDMETHOD_(ObjID,CreateArchetype)(const char*, ObjID) { abort(); }
   STDMETHOD_(ObjID,CreateConcreteArchetype)(const char*, ObjID) { abort(); }
   STDMETHOD_(ObjID,CreateMetaProperty)(const char*, ObjID) { abort(); }
   STDMETHOD(AddObject)(ObjID, ObjID) { abort(); }
   STDMETHOD(RemoveObject)(ObjID) { abort(); }
   STDMETHOD(AddObjMetaProperty)(ObjID, ObjID) { abort(); }
   STDMETHOD(AddObjMetaPropertyPrioritized)(ObjID, ObjID, tMetaPropertyPriority) { abort(); }
   STDMETHOD(RemoveObjMetaProperty)(ObjID, ObjID) { abort(); }
   STDMETHOD(RemoveObjMetaPropertyPrioritized)(ObjID, ObjID, tMetaPropertyPriority) { abort(); }
   STDMETHOD_(BOOL,ObjHasDonor)(ObjID, ObjID) { abort(); }
   STDMETHOD_(BOOL,ObjHasDonorIntrinsically)(ObjID, ObjID) { abort(); }
   STDMETHOD_(BOOL,ObjIsDonor)(ObjID) { abort(); }
   STDMETHOD_(IObjectQuery*, Query)(ObjID obj, eTraitQueryType type)
   {
      if (type != kTraitQueryAllDescendents) { fprintf(stderr, "query type %lx\n", (long)type); abort(); }
      ++g_heirQueries; tList v; Heirs(obj, v); return new cVecQuery(v);
   }
   STDMETHOD_(ITrait*,CreateTrait)(const sTraitDesc*, const sTraitPredicate*) { abort(); }
   STDMETHOD(Listen)(HierarchyListenFunc, HierarchyListenerData) { abort(); }
   STDMETHOD(Notify)(eObjNotifyMsg, ObjNotifyData) { abort(); }
   STDMETHOD_(ObjID,GetArchetype)(ObjID) { abort(); }
   STDMETHOD(SetArchetype)(ObjID,ObjID) { abort(); }
   STDMETHOD_(BOOL,IsMetaProperty)(ObjID) { abort(); }
   STDMETHOD_(BOOL,IsArchetype)(ObjID) { abort(); }
   STDMETHOD_(ObjID,RootMetaProperty)() { abort(); }
};
extern "C" const GUID IID_ITraitManager;
IMPLEMENT_UNAGGREGATABLE_SELF_DELETE(cMan, ITraitManager);
static cMan *g_man; static IDonorCache *g_cache;

// The aggregate
static std::vector<std::pair<const GUID *, IUnknown *>> g_parts;
struct cOuter : public IUnknown { STDMETHOD(QueryInterface)(REFIID, void **) { abort(); } STDMETHOD_(ULONG,AddRef)() { return 1; } STDMETHOD_(ULONG,Release)() { return 1; } } g_outer;
static IUnknown *g_control;
EXTERN void LGAPI _AddToAggregate(IUnknown *, const sAggAddInfo *info, unsigned) { g_control = info->pControl; g_control->AddRef(); }
EXTERN IUnknown *LGAPI _AppGetAggregated(REFIID iid)
{
   if (!memcmp(&iid, &IID_ITraitManager, sizeof(GUID))) { g_man->AddRef(); return (ITraitManager *)g_man; }
   if (!memcmp(&iid, &IID_IDonorCache, sizeof(GUID))) { g_cache->AddRef(); return g_cache; }
   abort();
}

// Plain searches
static bool Has(ObjID o, int t) { return g_nodes[o].traits.count(t) != 0; }
static void AllDonors(ObjID o, int t, tList &out)      // preorder, the object itself first
{
   if (Has(o, t)) out.push_back(o);
   MetaPropLinks *l = GetObjectMetaPropLinks(o);
   if (l) for (MetaPropLinks::cIter i = l->Iter(); !i.Done(); i.Next()) AllDonors(i.Value().dest, t, out);
}
struct sPred { int t; };
static BOOL Pred(ObjID o, TraitPredicateData d) { return Has(o, ((sPred *)d)->t); }

#ifdef NEW_CODE
static void FlushDonors(ObjID o) { g_cache->Flush(o, FLUSH_ALL_TRAITS); if (ObjMayHaveHeirs(o)) { IObjectQuery *q = g_man->Query(o, kTraitQueryAllDescendents); g_cache->FlushObjSet(q, FLUSH_ALL_TRAITS); SafeRelease(q); } }
#else
static void FlushDonors(ObjID o) { g_cache->Flush(o, FLUSH_ALL_TRAITS); IObjectQuery *q = g_man->Query(o, kTraitQueryAllDescendents); g_cache->FlushObjSet(q, FLUSH_ALL_TRAITS); SafeRelease(q); }
#endif
static void Link(ObjID o, ObjID to, int pri)
{
   sNode &n = g_nodes[o]; if (!n.links) n.links = new cMetaPropLinks;
   sMetaPropLink l = { g_nextLink++, to, pri }; n.links->AddLink(l); g_nodes[to].heirs.push_back(o); FlushDonors(o);
}
static void Unlink(ObjID o, int which)
{
   sNode &n = g_nodes[o]; if (!n.links) return; int k = 0;
   for (MetaPropLinks::cIter i = n.links->Iter(); !i.Done(); i.Next(), ++k) if (k == which)
   {
      sMetaPropLink l = i.Value(); n.links->RemoveLink(l); auto &h = g_nodes[l.dest].heirs; h.erase(std::find(h.begin(), h.end(), o));
      if (!n.links->GetFirst()) { delete n.links; n.links = NULL; }
      FlushDonors(o); return;
   }
}
static int Links(ObjID o) { int k = 0; MetaPropLinks *l = GetObjectMetaPropLinks(o); if (l) for (MetaPropLinks::cIter i = l->Iter(); !i.Done(); i.Next()) ++k; return k; }
static bool Reaches(ObjID from, ObjID to) { if (from == to) return true; MetaPropLinks *l = GetObjectMetaPropLinks(from); if (l) for (MetaPropLinks::cIter i = l->Iter(); !i.Done(); i.Next()) if (Reaches(i.Value().dest, to)) return true; return false; }

static double Sec() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv)
{
   const int first = atoi(argv[1]), runs = atoi(argv[2]); const bool concretes = argc > 3 && atoi(argv[3]);
   unsigned long answers = 0, lists = 0, wrong = 0; uint64_t all = 14695981039346656037ull; unsigned long hits = 0, misses = 0;
   g_man = new cMan; g_cache = new cDonorCache(&g_outer); enum { kTraits = 403 };
   std::vector<sPred> preds(kTraits); std::vector<cCachedTrait *> traits;
   for (int t = 0; t < kTraits; ++t) { preds[t].t = t; sTraitDesc d; memset(&d, 0, sizeof d); sprintf(d.name, "t%d", t); sTraitPredicate q = { Pred, &preds[t] }; traits.push_back(new cCachedTrait(d, q)); }
   for (int run = first; run < first + runs; ++run)
   {
      g_seed = 88172645463325252ull + run * 7919ull; for (int i = 0; i < 10; ++i) Rnd();
      for (auto &n : g_nodes) if (n.second.links) { while (n.second.links->GetFirst()) { sMetaPropLink l = n.second.links->GetFirst()->Value(); n.second.links->RemoveLink(l); } delete n.second.links; } g_nodes.clear();
      g_cache->Clear();
      sDonorCacheParams p; g_cache->GetParams(&p); p.flags = run % 4 ? 2 : 0; const int sizes[] = { 64, 100, 512, 1024, 2048, 8192 }; p.max_entries = sizes[R(6)]; g_cache->SetParams(&p);
      const int nTraits = 3 + R(run % 3 ? 20 : 400), nAbstract = 5 + R(60), nMeta = R(15), nConcrete = 5 + R(60);
      const int spread = R(3) ? 40 : 6000;                   // object numbers far apart
      std::vector<ObjID> abstracts, metas, conc;
      for (int i = 0; i < nAbstract; ++i) abstracts.push_back(-1 - i * (spread / 40));
      for (int i = 0; i < nMeta; ++i) metas.push_back(-7000 - i);
      for (int i = 0; i < nConcrete; ++i) conc.push_back(1 + i * (spread / 40));
      for (ObjID o : abstracts) g_nodes[o].links = NULL; for (ObjID o : metas) g_nodes[o].links = NULL;
      for (size_t i = 1; i < abstracts.size(); ++i) Link(abstracts[i], abstracts[R(4) ? R((int)i) : (int)i - 1], 0);
      for (size_t i = 1; i < metas.size(); ++i) if (R(2)) Link(metas[i], metas[R((int)i)], 0);
      for (size_t i = 0; i < metas.size(); ++i) for (int k = R(4); k > 0; --k) Link(abstracts[R((int)abstracts.size())], metas[i], (R(3) ? 1 : -1) * (1 + R(2000)));
      for (int k = (int)abstracts.size() * nTraits / 6; k > 0; --k) { ObjID o = R(4) || metas.empty() ? abstracts[R((int)abstracts.size())] : metas[R((int)metas.size())]; int t = R(nTraits); g_nodes[o].traits.insert(t); traits[t]->Touch(o); }
      std::vector<ObjID> live;
      for (int step = 0; step < 4000; ++step)
      {
         const int what = R(100);
         if (what < 3 && live.size() < conc.size())          // create
         {
            ObjID o; do o = conc[R((int)conc.size())]; while (g_nodes.count(o)); g_nodes[o].links = NULL; live.push_back(o);
            ObjID a = abstracts[R((int)abstracts.size())];
            if (concretes && !R(5) && live.size() > 1) { ObjID c = live[R((int)live.size() - 1)]; if (c != o) a = c; }
            Link(o, a, 0);
            for (int t = 0; t < nTraits; ++t) if (R(3)) { const ObjID d = traits[t]->GetDonor(o); all = (all ^ (uint32_t)d) * 1099511628211ull; if (d && R(2)) { g_nodes[o].traits.insert(t); traits[t]->Touch(o); } }
         }
         else if (what < 5 && !live.empty())                 // destroy
         {
            const int k = R((int)live.size()); ObjID o = live[k]; tList h; Heirs(o, h); if (!h.empty()) continue;
            while (Links(o)) Unlink(o, 0); for (int t : std::vector<int>(g_nodes[o].traits.begin(), g_nodes[o].traits.end())) { g_nodes[o].traits.erase(t); traits[t]->Touch(o); }
            g_cache->Flush(o, FLUSH_ALL_TRAITS); g_nodes.erase(o); live.erase(live.begin() + k);
         }
         else if (what < 9)                                  // a property comes or goes
         {
            const int k = R(10); ObjID o = k < 6 && !live.empty() ? live[R((int)live.size())] : k < 9 || metas.empty() ? abstracts[R((int)abstracts.size())] : metas[R((int)metas.size())];
            int t = R(nTraits); if (!g_nodes[o].traits.erase(t)) g_nodes[o].traits.insert(t);
            if (R(30)) traits[t]->Touch(o); else traits[t]->Touch(OBJ_NULL);
         }
         else if (what < 11 && !metas.empty())               // a metaproperty comes or goes
         {
            ObjID o = R(3) && !live.empty() ? live[R((int)live.size())] : abstracts[R((int)abstracts.size())];
            if (R(2)) Link(o, metas[R((int)metas.size())], (R(3) ? 1 : -1) * (1 + R(2000)));
            else { const int n = Links(o); if (n > 1) { int k = R(n), at = 0; bool arch = false; for (MetaPropLinks::cIter i = GetObjectMetaPropLinks(o)->Iter(); !i.Done(); i.Next(), ++at) if (at == k) arch = i.Value().pri == 0; if (!arch) Unlink(o, k); } }
         }
         else if (what == 11 && !R(10)) { sDonorCacheParams q; g_cache->GetParams(&q); q.flags |= kDonorCacheLoading; g_cache->SetParams(&q); for (int i = 0; i < 5; ++i) { int t = R(nTraits); ObjID o = abstracts[R((int)abstracts.size())]; g_nodes[o].traits.insert(t); traits[t]->GetDonor(o); } q.flags &= ~kDonorCacheLoading; g_cache->SetParams(&q); }
         else if (what == 12 && !R(20)) g_cache->Clear();
         else
         {
            ObjID o = R(3) && !live.empty() ? live[R((int)live.size())] : R(5) || metas.empty() ? abstracts[R((int)abstracts.size())] : metas[R((int)metas.size())];
            const int t = R(4) ? R(std::min(nTraits, 6)) : R(nTraits);
            tList want; AllDonors(o, t, want);
            if (what < 90)
            {
               const ObjID got = traits[t]->GetDonor(o); ObjID w = OBJ_NULL; for (ObjID d : want) if (d != o) { w = d; break; }
               ++answers; all = (all ^ (uint32_t)got) * 1099511628211ull;
               if (got != w) { if (wrong++ < 5) printf("run %d step %d: donor of %d for trait %d is %d, not %d\n", run, step, o, t, got, w); }
            }
            else
            {
               tList got; const int stop = R(3) ? 1000 : R(4); IObjectQuery *q = traits[t]->GetAllDonors(o);
               for (; !q->Done() && (int)got.size() < stop; q->Next()) got.push_back(q->Object()); SafeRelease(q);
               ++lists; for (ObjID d : got) all = (all ^ (uint32_t)d) * 1099511628211ull;
#if 1
               if ((int)want.size() > stop) want.resize(stop);
               if (got != want) { if (wrong++ < 5) { printf("run %d step %d: donors of %d for trait %d:", run, step, o, t); for (ObjID d : got) printf(" %d", d); printf(", not"); for (ObjID d : want) printf(" %d", d); printf("\n"); } }
#endif
            }
         }
      }
      sDonorCacheStats s; g_cache->GetTotalStats(&s); hits += s.hits; misses += s.misses;
   }
   printf("%lu donors, %lu lists, %lu wrong, hash %016llx, %lu hits, %lu misses, %lu queries for heirs\n", answers, lists, wrong, (unsigned long long)all, hits, misses, g_heirQueries);
   return wrong != 0;
}
