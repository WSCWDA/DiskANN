// Standalone MB-I; reuse V1 record format and Linux AIO backend, not its scheduler.
#define main lmr_v1_main
#include "../lmr_bench.cpp"
#undef main
#include <unordered_set>
#include <map>
#include <sys/resource.h>
namespace v2 {
using namespace lmr;
struct Options { Config c; unsigned stage=6, budget=4, rep=0; };
Options parse2(int argc,char**argv){
 Options o; std::vector<char*> a{argv[0]};
 for(int i=1;i<argc;i++){
  std::string k=argv[i];
  if(k=="--stage"||k=="--ready-mib"||k=="--rep"){
   require(i+1<argc,"missing option"); unsigned n=std::stoul(argv[++i]);
   if(k=="--stage")o.stage=n;else if(k=="--ready-mib")o.budget=n;else o.rep=n;
  }else a.push_back(argv[i]);
 }
 o.c=parse(a.size(),a.data());
 require(o.stage<=6&&o.c.group_capacity>0&&o.c.group_capacity<=64,"invalid stage/group");
 require(o.c.approach_width==1&&o.c.approach_depth>0,"MB-I requires approach width 1 and positive depth");
 require(o.c.io_delay_us==0,"real AIO only");
 require(o.c.io_credit>=o.c.threads,"global credit must cover workers");
 return o;
}
struct Group {std::vector<unsigned> ids;};
class Dispatch {
 const Config& c;const std::vector<Query>& qs;bool grouped;std::mutex mu;
 size_t next=0;std::deque<unsigned> pending;
public:
 Dispatch(const Config& x,const std::vector<Query>& y,bool g):c(x),qs(y),grouped(g){}
 Group take(){
  std::lock_guard<std::mutex> lock(mu);
  while(pending.size()<c.pending_window&&next<qs.size())pending.push_back(next++);
  Group g;if(pending.empty())return g;
  auto first=pending.front();pending.pop_front();g.ids.push_back(first);
  if(grouped)for(auto it=pending.begin();it!=pending.end()&&g.ids.size()<c.group_capacity;){
   auto& a=qs[first];auto& b=qs[*it];
   bool match=a.signature==b.signature;
   if(c.workload=="mq")match=match&&a.task==b.task;
   if(match){g.ids.push_back(*it);it=pending.erase(it);}else ++it;
  }
  return g;
 }
};
struct Metrics {
 Stats s;uint64_t frontier=0,ready=0,oracle=0,groups=0,group_queries=0,peak_ready=0,peak_active=0;
 std::vector<double> batch_latency;
};
struct Demand {Context* q;uint64_t node;bool approach;};
struct Cached {Record data;uint64_t stamp;};
void deliver(Context& q,uint64_t node,const Record& r,const Config& c,Stats& s){
 require(index_of(r.region,r.local,c)==node,"wrong record");
 Backend::Completion co{};co.node=node;co.record=r;advance(q,co,true,c,s);
}
Metrics execute2(const Options& o,const std::vector<Query>& qs){
 const auto& c=o.c;Dispatch dispatch(c,qs,o.stage>=3);
 std::vector<Metrics> per(c.threads);std::vector<std::thread> workers;
 std::atomic<bool> failed{false};std::mutex error_mu;std::string error;
 auto start=now_ns();
 for(unsigned tid=0;tid<c.threads;tid++)workers.emplace_back([&,tid]{
 try{
  auto cfg=c;cfg.io_credit=c.io_credit/c.threads+(tid<c.io_credit%c.threads);
  auto& m=per[tid];auto& s=m.s;Backend io(cfg);
  size_t pages=uint64_t(o.budget)*256/c.threads+(tid<uint64_t(o.budget)*256%c.threads);
  const unsigned cap=o.stage==0?1:c.contexts;
  // Stage 0-2 use rolling singleton admission; 3+ use bounded group waves.
  Group group;size_t next=0;std::vector<std::unique_ptr<Context>> active;
  std::unordered_map<uint64_t,Cached> cache;
  std::unordered_set<uint64_t> unique;
  uint64_t stamp=0;size_t rr=0;
  auto finish_group=[&](){if(!group.ids.empty()){m.oracle+=unique.size();unique.clear();cache.clear();group.ids.clear();}};
  while(!failed){
   for(auto it=active.begin();it!=active.end();){
    if((*it)->done){m.batch_latency.push_back((now_ns()-start)/1000.);it=active.erase(it);}else ++it;
   }
   if(o.stage>=3){
    if(active.empty()&&next==group.ids.size()){finish_group();group=dispatch.take();next=0;if(group.ids.empty())break;m.groups++;m.group_queries+=group.ids.size();}
   }
   while(active.size()<cap){
    unsigned id;
    if(o.stage>=3){if(next==group.ids.size())break;id=group.ids[next++];}
    else{auto g=dispatch.take();if(g.ids.empty())break;id=g.ids[0];m.groups++;m.group_queries++;}
    auto q=std::make_unique<Context>();q->q=&qs[id];q->cur=q->q->approach_start;q->start=now_ns();active.push_back(std::move(q));
   }
   if(active.empty())break;
   m.peak_active=std::max<uint64_t>(m.peak_active,active.size());
   // Enumerate only currently eligible requests. No future trace lookahead.
   std::vector<Demand> demands;
   size_t n=active.size();
   unsigned width=c.converge_width;
   for(size_t k=0;k<size_t(width)*n;k++){
    unsigned slot=o.stage<2?k%width:k/n;
    size_t j=o.stage<2?k/width:k%n;
    auto& q=*active[(rr+j)%n];if(q.done)continue;
    if(q.step<c.approach_depth){
     if(slot==0&&!q.primary_issued&&!q.pending)demands.push_back({&q,index_of(q.q->region,q.cur,c),true});
    }else if(q.pending+slot<width&&q.position+slot<q.q->converge.size())
     demands.push_back({&q,q.q->converge[q.position+slot],false});
   }
   // Keep per-query order; only heads eligible for utility selection.
   // Frontier dedup operates on simultaneous heads, repeated each round.
   bool progress=false;
   auto accept=[&](Demand d){
    auto& q=*d.q;
    if(d.approach){if(q.primary_issued||q.pending)return false;}
    else if(q.position>=q.q->converge.size()||q.q->converge[q.position]!=d.node||q.pending>=width)return false;
    return true;
   };
   auto mark=[&](Demand d){
    if(d.approach)d.q->primary_issued=true;else d.q->position++;
    d.q->pending++;if(o.stage>=3)unique.insert(d.node);progress=true;
   };
   // Each pass selects eligible heads; demand priority cannot bypass a query head.
   while(!demands.empty()){
    size_t best=demands.size();unsigned score=0;
    for(size_t i=0;i<demands.size();i++){
     auto d=demands[i];if(!accept(d))continue;
     unsigned v=1;
     if(o.stage>=5 && rr%4!=0){v=d.approach?4:1;for(size_t j=0;j<demands.size();j++)if(demands[j].node==d.node&&demands[j].q!=d.q&&accept(demands[j]))v++;}
     if(best==demands.size()||v>score){best=i;score=v;}
    }
    if(best==demands.size())break;
    auto d=demands[best];demands.erase(demands.begin()+best);
    auto hit=cache.find(d.node);
    if(o.stage>=6&&hit!=cache.end()){
     mark(d);s.logical++;m.ready++;hit->second.stamp=++stamp;deliver(*d.q,d.node,hit->second.data,cfg,s);continue;
    }
    bool share=o.stage>=2;
    if(o.stage<2&&io.inflight()>=cfg.io_credit)continue;
    if(!io.issue(d.node,d.q,true,share,s))continue;
    mark(d);
    // Explicitly attach other eligible heads before polling completions.
    if(o.stage>=4)for(auto it=demands.begin();it!=demands.end();){
     if(it->node==d.node&&it->q!=d.q&&accept(*it)){
      auto x=*it;auto h=s.shared;
      if(io.issue(x.node,x.q,true,true,s)){mark(x);m.frontier+=s.shared-h;it=demands.erase(it);continue;}
     }++it;
    }
   }
   if(o.stage>=2)rr++;
   auto completions=io.poll(!progress&&io.inflight()>0);
   for(auto& co:completions){
    if(o.stage>=6&&pages){
     // Retain only if unfinished group members remain; bounded LRU fallback.
     if(next<group.ids.size()||active.size()>1){
      if(!cache.count(co.node)&&cache.size()>=pages){
       auto victim=std::min_element(cache.begin(),cache.end(),[](auto& a,auto& b){return a.second.stamp<b.second.stamp;});cache.erase(victim);
      }
      cache[co.node]=Cached{co.record,++stamp};m.peak_ready=std::max<uint64_t>(m.peak_ready,cache.size()*RECORD);
     }
    }
    for(auto& w:co.waiters)deliver(*w.ctx,co.node,co.record,cfg,s);
   }
   require(progress||!completions.empty()||io.inflight()>0,"reactor stalled");
  }
  finish_group();
 }catch(const std::exception& e){failed=true;std::lock_guard<std::mutex> l(error_mu);error=e.what();}
 });
 for(auto& t:workers)t.join();require(!failed,error);
 Metrics m;auto& s=m.s;
 for(auto& x:per){
  s.logical+=x.s.logical;s.physical+=x.s.physical;s.shared+=x.s.shared;s.approach+=x.s.approach;s.converge+=x.s.converge;s.finished+=x.s.finished;
  s.latency.insert(s.latency.end(),x.s.latency.begin(),x.s.latency.end());
  m.batch_latency.insert(m.batch_latency.end(),x.batch_latency.begin(),x.batch_latency.end());
  m.frontier+=x.frontier;m.ready+=x.ready;m.oracle+=x.oracle;m.groups+=x.groups;m.group_queries+=x.group_queries;m.peak_ready+=x.peak_ready;m.peak_active+=x.peak_active;
 }
 s.seconds=(now_ns()-start)/1e9;s.qps=s.finished/s.seconds;
 require(s.finished==qs.size(),"lost queries");
 require(s.logical==uint64_t(c.queries)*(c.approach_depth+c.converge_nodes),"logical work changed");
 require(s.logical==s.physical+s.shared+m.ready,"accounting failure");
 std::sort(s.latency.begin(),s.latency.end());s.mean_us=std::accumulate(s.latency.begin(),s.latency.end(),0.)/s.latency.size();s.p99_us=s.latency[(s.latency.size()*99+99)/100-1];
 return m;
}
void report(const Options& o,Metrics& m){
 auto& c=o.c;auto& s=m.s;struct rusage ru{};getrusage(RUSAGE_SELF,&ru);
 std::sort(m.batch_latency.begin(),m.batch_latency.end());
 double batch99=m.batch_latency[(m.batch_latency.size()*99+99)/100-1];
 std::cout<<"stage="<<o.stage<<" qps="<<s.qps<<" physical="<<s.physical<<" frontier="<<m.frontier<<" ready="<<m.ready<<" p99_us="<<s.p99_us<<"\n";
 if(c.out.empty())return;
 struct stat st{};bool exists=stat(c.out.c_str(),&st)==0&&st.st_size>0;
 std::ofstream f(c.out,std::ios::app);require(bool(f),"CSV open failed");
 if(!exists)f<<"stage,rep,workload,queries,threads,contexts,group_capacity,pending_window,global_credit,ready_mib,approach_depth,converge_nodes,converge_width,shared_ratio,alpha,accuracy,seed,direct,seconds,qps,mean_us,p99_us,batch_p99_us,logical_io,physical_io,inflight_hits,frontier_hits,ready_hits,group_unique_pages,groups,group_queries,peak_ready_payload_upper_bytes,peak_active_upper,rss_kib\n";
 f<<o.stage<<','<<o.rep<<','<<c.workload<<','<<c.queries<<','<<c.threads<<','<<c.contexts<<','<<c.group_capacity<<','<<c.pending_window<<','<<c.io_credit<<','<<o.budget<<','<<c.approach_depth<<','<<c.converge_nodes<<','<<c.converge_width<<','<<c.shared_ratio<<','<<c.zipf_alpha<<','<<c.region_accuracy<<','<<c.seed<<','<<c.direct<<','<<s.seconds<<','<<s.qps<<','<<s.mean_us<<','<<s.p99_us<<','<<batch99<<','<<s.logical<<','<<s.physical<<','<<s.shared<<','<<m.frontier<<','<<m.ready<<','<<m.oracle<<','<<m.groups<<','<<m.group_queries<<','<<m.peak_ready<<','<<m.peak_active<<','<<ru.ru_maxrss<<'\n';
}
}
int main(int argc,char**argv){
 try{auto o=v2::parse2(argc,argv);auto& c=o.c;
 if(c.command=="generate"){lmr::generate(c);return 0;}
 lmr::require(c.command=="bench","use bench or generate");
 auto qs=lmr::workload(c);auto m=v2::execute2(o,qs);v2::report(o,m);return 0;
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
