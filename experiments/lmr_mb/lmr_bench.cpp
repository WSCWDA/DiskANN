#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <linux/aio_abi.h>
#include <sys/syscall.h>

namespace lmr {
constexpr size_t RECORD = 4096;
uint64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
uint64_t mix(uint64_t x) { x += 0x9e3779b97f4a7c15ULL; x = (x ^ (x >> 30))*0xbf58476d1ce4e5b9ULL; x = (x ^ (x >> 27))*0x94d049bb133111ebULL; return x ^ (x >> 31); }
void require(bool v, const std::string& s) { if (!v) throw std::runtime_error(s); }
struct Config {
 std::string command="bench", engine="reactor", workload="zipf", scheduler="locality", graph="/tmp/lmr_mb_graph.bin", out="";
 uint32_t regions=128, nodes_per_region=256, queries=4000, threads=4, contexts=4, approach_depth=5, approach_width=2, converge_nodes=24, converge_width=8, group_capacity=8, pending_window=128, io_credit=64, seed=42, task_size=4, io_delay_us=0, max_wait_us=5000, compute_us=0;
 double zipf_alpha=1.0, correlated=0.8, shared_ratio=0.6, region_accuracy=1.0;
 bool direct=false, sharing=true;
};
Config parse(int argc, char** argv) {
 Config c; if(argc>1 && argv[1][0]!='-') c.command=argv[1];
 for(int i=(argc>1&&argv[1][0]!='-')?2:1;i<argc;i++) {
  std::string k=argv[i]; require(k.rfind("--",0)==0,"invalid argument: "+k);
  if(k=="--help") { std::cout<<"lmr_bench [generate|bench|selftest] [--graph PATH] [--engine openmp|reactor] [--workload uniform|zipf|mq] [--scheduler fifo|locality|noisy] [--queries N] [--threads N] [--contexts N] [--regions N] [--nodes-per-region N] [--approach-depth N] [--approach-width N] [--converge-nodes N] [--converge-width N] [--io-credit N] [--shared-ratio 0..1] [--correlated 0..1] [--region-accuracy 0..1] [--direct 0|1] [--sharing 0|1] [--io-delay-us N] [--out CSV] [--seed N]\n"; std::exit(0); }
  require(i+1<argc,"missing value for "+k); std::string v=argv[++i];
  auto u=[&](){return static_cast<uint32_t>(std::stoul(v));}; auto d=[&](){return std::stod(v);}; auto b=[&](){return v=="1"||v=="true";};
  if(k=="--graph")c.graph=v;else if(k=="--engine")c.engine=v;else if(k=="--workload")c.workload=v;else if(k=="--scheduler")c.scheduler=v;else if(k=="--out")c.out=v;
  else if(k=="--regions")c.regions=u();else if(k=="--nodes-per-region")c.nodes_per_region=u();else if(k=="--queries")c.queries=u();else if(k=="--threads")c.threads=u();else if(k=="--contexts")c.contexts=u();else if(k=="--approach-depth")c.approach_depth=u();else if(k=="--approach-width")c.approach_width=u();else if(k=="--converge-nodes")c.converge_nodes=u();else if(k=="--converge-width")c.converge_width=u();else if(k=="--group-capacity")c.group_capacity=u();else if(k=="--pending-window")c.pending_window=u();else if(k=="--io-credit")c.io_credit=u();else if(k=="--seed")c.seed=u();else if(k=="--task-size")c.task_size=u();else if(k=="--io-delay-us")c.io_delay_us=u();else if(k=="--max-wait-us")c.max_wait_us=u();else if(k=="--compute-us")c.compute_us=u();
  else if(k=="--zipf-alpha")c.zipf_alpha=d();else if(k=="--correlated")c.correlated=d();else if(k=="--shared-ratio")c.shared_ratio=d();else if(k=="--region-accuracy")c.region_accuracy=d();else if(k=="--direct")c.direct=b();else if(k=="--sharing")c.sharing=b();else throw std::runtime_error("unknown flag "+k);
 }
 require(c.regions>0 && c.nodes_per_region>c.approach_depth+c.converge_nodes+4,"nodes-per-region too small");
 require(c.threads>0&&c.contexts>0&&c.queries>0&&c.io_credit>0&&c.pending_window>0&&c.task_size>0,"positive dimensions required");
 require(c.regions<=65535&&c.nodes_per_region<=65535,"too many regions or nodes");
 require(c.shared_ratio>=0&&c.shared_ratio<=1&&c.correlated>=0&&c.correlated<=1&&c.region_accuracy>=0&&c.region_accuracy<=1,"invalid probability");
 require(c.approach_width>0&&c.converge_width>0,"width must be positive");
 require(c.engine=="openmp"||c.engine=="reactor","invalid engine");
 require(c.scheduler=="fifo"||c.scheduler=="locality"||c.scheduler=="noisy","invalid scheduler");
 require(c.workload=="zipf"||c.workload=="uniform"||c.workload=="mq","invalid workload");
 return c;
}
struct alignas(4096) Record { uint32_t magic, region, local, neighbor; uint64_t check; char pad[RECORD-24]; };
static_assert(sizeof(Record)==RECORD,"record alignment");
uint64_t index_of(uint32_t r,uint32_t l,const Config& c) { return uint64_t(r)*c.nodes_per_region+l; }
uint32_t next_local(uint32_t r,uint32_t l,const Config& c) { return (l+1+uint32_t(mix((uint64_t(r)<<32)|l)%3))%c.nodes_per_region; }
void generate(const Config& c) {
 int fd=open(c.graph.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0644); require(fd>=0,"open graph for write failed");
 Record x{}; x.magic=0x4c4d5231;
 for(uint32_t r=0;r<c.regions;r++) for(uint32_t l=0;l<c.nodes_per_region;l++) {
  x.region=r; x.local=l; x.neighbor=next_local(r,l,c); x.check=mix((uint64_t(r)<<32)|l);
  require(write(fd,&x,RECORD)==ssize_t(RECORD),"write graph failed");
 }
 require(fsync(fd)==0,"fsync graph failed"); close(fd);
 std::cout<<"generated="<<c.graph<<" bytes="<<uint64_t(c.regions)*c.nodes_per_region*RECORD<<"\n";
}
struct Query {uint32_t id, region, signature, task; uint32_t approach_start; std::vector<uint32_t> converge;};
std::vector<Query> workload(const Config& c) {
 std::mt19937_64 rng(c.seed); std::uniform_int_distribution<uint32_t> uni(0,c.regions-1); std::uniform_real_distribution<double> chance(0,1);
 std::vector<double> weights(c.regions);for(uint32_t r=0;r<c.regions;r++)weights[r]=std::pow(r+1.,-c.zipf_alpha);
 std::discrete_distribution<uint32_t> zip(weights.begin(),weights.end());
 std::vector<Query> out;out.reserve(c.queries);uint32_t task_region=0;
 uint32_t shared=std::min(c.converge_nodes,uint32_t(std::round(c.shared_ratio*c.converge_nodes)));
 for(uint32_t id=0;id<c.queries;id++) {
  uint32_t r=0;
  if(c.workload=="zipf")r=zip(rng);
  else if(c.workload=="uniform")r=uni(rng);
  else { if(id%c.task_size==0)task_region=uni(rng);r=(chance(rng)<c.correlated)?task_region:uni(rng); }
  Query q{};q.id=id;q.task=id/c.task_size;q.region=r;
  q.signature=(chance(rng)<c.region_accuracy)?r:uni(rng);
  q.approach_start=uint32_t(mix(uint64_t(id)+c.seed)%std::max(1u,c.nodes_per_region-4));
  for(uint32_t j=0;j<shared;j++)
    q.converge.push_back(uint32_t(index_of(r,(c.nodes_per_region/2+j)%c.nodes_per_region,c)));
  for(uint32_t j=shared;j<c.converge_nodes;j++) {
    auto local=(c.nodes_per_region/2+c.converge_nodes+
      uint32_t(mix(uint64_t(id)*131+j)%(c.nodes_per_region-c.converge_nodes-2)))%c.nodes_per_region;
    q.converge.push_back(uint32_t(index_of(r,local,c)));
  }
  out.push_back(std::move(q));
 }
 return out;
}
struct Stats {
 uint64_t logical=0,physical=0,shared=0,approach=0,converge=0,wasted=0,finished=0;
 double seconds=0,mean_us=0,p99_us=0,qps=0;
 std::vector<double> latency;
};
struct Context {
 const Query* q=nullptr;
 uint32_t cur=0,step=0,position=0,completed=0,pending=0;
 bool primary_issued=false,primary_done=false,done=false;
 uint64_t start=0;
};
int aio_setup(unsigned nr,aio_context_t* c) {return syscall(__NR_io_setup,nr,c);}
int aio_destroy(aio_context_t c) {return syscall(__NR_io_destroy,c);}
int aio_submit(aio_context_t c,long n,struct iocb** cb) {return syscall(__NR_io_submit,c,n,cb);}
int aio_events(aio_context_t c,long min,long max,struct io_event* ev,struct timespec* timeout) {return syscall(__NR_io_getevents,c,min,max,ev,timeout);}
struct IOOp {
 struct iocb cb{};void* buf=nullptr;uint64_t node=0;
 struct Waiter {Context* ctx;bool primary;};
 std::vector<Waiter> waiters;
};
class Backend {
 int fd_=-1;uint32_t credit_,delay_;aio_context_t ctx_=0;bool enabled_=false;
 std::unordered_map<uint64_t,std::unique_ptr<IOOp>> outstanding_;
 std::unordered_map<uint64_t,uint64_t> inflight_by_node_;
 uint64_t next_request_id_=1;
public:
 Backend(const Config& c):credit_(c.io_credit),delay_(c.io_delay_us) {
  fd_=open(c.graph.c_str(),O_RDONLY|(c.direct?O_DIRECT:0));
  require(fd_>=0,"open graph read failed");
  enabled_=(delay_==0);
  if(enabled_)require(aio_setup(credit_,&ctx_)==0,"io_setup failed");
 }
 ~Backend(){if(ctx_)aio_destroy(ctx_);if(fd_>=0)close(fd_);}
 size_t inflight() const {return outstanding_.size();}
 bool issue(uint64_t node,Context* owner,bool primary,bool sharing,Stats& s) {
  if(sharing){
   auto found=inflight_by_node_.find(node);
   if(found!=inflight_by_node_.end()){
    auto it=outstanding_.find(found->second);
    require(it!=outstanding_.end(),"invalid dedup entry");
    it->second->waiters.push_back({owner,primary});
    s.shared++;s.logical++;return true;
   }
  }
  if(outstanding_.size()>=credit_)return false;
  auto op=std::make_unique<IOOp>();op->node=node;op->waiters.push_back({owner,primary});
  require(posix_memalign(&op->buf,4096,RECORD)==0,"memalign failed");
  memset(op->buf,0,RECORD);
  op->cb.aio_fildes=fd_;op->cb.aio_lio_opcode=IOCB_CMD_PREAD;
  op->cb.aio_buf=reinterpret_cast<uint64_t>(op->buf);op->cb.aio_nbytes=RECORD;
  op->cb.aio_offset=node*RECORD;
  const uint64_t request_id=next_request_id_++;
  op->cb.aio_data=request_id;
  if(enabled_){struct iocb* ptr=&op->cb;int n=aio_submit(ctx_,1,&ptr);if(n!=1){free(op->buf);return false;}}
  outstanding_.emplace(request_id,std::move(op));
  if(sharing)inflight_by_node_.emplace(node,request_id);
  s.physical++;s.logical++;return true;
 }
 struct Completion {uint64_t node;Record record;std::vector<IOOp::Waiter> waiters;};
 std::vector<Completion> poll(bool block) {
  std::vector<Completion> out;if(outstanding_.empty())return out;
  if(delay_) {
   if(block)std::this_thread::sleep_for(std::chrono::microseconds(delay_));
   if(!block)return out;
   auto it=outstanding_.begin();auto& op=*it->second;
   require(pread(fd_,op.buf,RECORD,off_t(op.node*RECORD))==ssize_t(RECORD),"pread error");
   Completion cc{};cc.node=op.node;memcpy(&cc.record,op.buf,RECORD);
   cc.waiters=std::move(op.waiters);free(op.buf);out.push_back(std::move(cc));
   if(inflight_by_node_.count(op.node)&&inflight_by_node_.at(op.node)==it->first)
    inflight_by_node_.erase(op.node);
   outstanding_.erase(it);return out;
  }
  std::vector<struct io_event> events(std::min<size_t>(outstanding_.size(),credit_));
  struct timespec ts{0,block?100000000L:0L};
  int n=aio_events(ctx_,block?1:0,events.size(),events.data(),&ts);
  require(n>=0,"io_getevents failed");
  for(int i=0;i<n;i++) {
   uint64_t request_id=events[i].data;
   auto it=outstanding_.find(request_id);
   require(it!=outstanding_.end(),"unexpected completion");
   auto& op=*it->second;uint64_t node=op.node;
   require(events[i].res==ssize_t(RECORD),"short or failed async read");
   Completion cc{};cc.node=node;memcpy(&cc.record,op.buf,RECORD);
   cc.waiters=std::move(op.waiters);free(op.buf);out.push_back(std::move(cc));
   if(inflight_by_node_.count(node)&&inflight_by_node_.at(node)==request_id)
    inflight_by_node_.erase(node);
   outstanding_.erase(it);
  }
  return out;
 }
};
void cpu_spin(uint32_t us) {
 if(!us)return;auto until=now_ns()+uint64_t(us)*1000;
 volatile uint64_t x=1;while(now_ns()<until)x=x*1664525+1013904223;(void)x;
}
void advance(Context& ctx,const Backend::Completion& c,bool primary,const Config& cfg,Stats& s) {
 const auto& r=c.record;
 require(r.magic==0x4c4d5231&&r.region==ctx.q->region&&
   r.check==mix((uint64_t(r.region)<<32)|r.local),"record integrity failure");
 require(ctx.pending>0,"completion without pending request");
 ctx.pending--;cpu_spin(cfg.compute_us);
 if(ctx.step<cfg.approach_depth) {
  if(primary){ctx.primary_done=true;ctx.cur=r.neighbor;s.approach++;}
  else s.wasted++;
  if(ctx.pending==0&&ctx.primary_done){ctx.step++;ctx.primary_done=false;ctx.primary_issued=false;}
 }else{ctx.completed++;s.converge++;}
 if(ctx.step>=cfg.approach_depth&&ctx.completed>=ctx.q->converge.size()&&ctx.pending==0) {
  ctx.done=true;s.finished++;s.latency.push_back((now_ns()-ctx.start)/1000.);
 }
}
uint64_t approach_node(const Context& ctx,const Config& c,uint32_t slot) {
 if(slot==0)return index_of(ctx.q->region,ctx.cur,c);
 uint32_t local=(ctx.cur+17u*slot+13u)%c.nodes_per_region;
 if(local==ctx.cur)local=(local+1)%c.nodes_per_region;
 return index_of(ctx.q->region,local,c);
}
class Scheduler {
 const Config& c_;const std::vector<Query>& qs_;std::mutex mu_;
 size_t next_=0;std::deque<uint32_t> pending_;
public:
 Scheduler(const Config& c,const std::vector<Query>& qs):c_(c),qs_(qs){}
 std::optional<uint32_t> take(std::optional<uint32_t> region) {
  std::lock_guard<std::mutex>lk(mu_);
  while(pending_.size()<c_.pending_window&&next_<qs_.size())
   pending_.push_back(uint32_t(next_++));
  if(pending_.empty())return {};
  size_t pos=0;
  if(region&&c_.scheduler!="fifo")
   for(size_t i=0;i<pending_.size();i++)
    if(qs_[pending_[i]].signature==*region){pos=i;break;}
  uint32_t id=pending_[pos];pending_.erase(pending_.begin()+pos);return id;
 }
};
Stats execute(const Config& cfg,const std::vector<Query>& queries){
 std::vector<std::thread> threads;Scheduler sched(cfg,queries);
 std::atomic<uint64_t> finished{0};std::vector<Stats> per(cfg.threads);
 uint64_t start=now_ns();
 for(uint32_t tid=0;tid<cfg.threads;tid++)threads.emplace_back([&,tid]{
  Stats& s=per[tid];Backend io(cfg);std::vector<std::unique_ptr<Context>> active;
  std::optional<uint32_t> prefer;
  while(finished.load()<queries.size()) {
   uint32_t cap=(cfg.engine=="reactor")?cfg.contexts:1;
   while(active.size()<cap) {
    auto id=sched.take(prefer);if(!id)break;
    auto q=std::make_unique<Context>();q->q=&queries[*id];
    q->start=now_ns();q->cur=q->q->approach_start;prefer=q->q->signature;
    active.push_back(std::move(q));
   }
   bool submitted=false;
   for(auto& ptr:active) {
    Context& q=*ptr;if(q.done)continue;
    if(q.step<cfg.approach_depth) {
     if(q.primary_issued||q.pending>0)continue;
     for(uint32_t slot=0;slot<cfg.approach_width;slot++) {
      if(io.inflight()>=cfg.io_credit)break;
      if(io.issue(approach_node(q,cfg,slot),&q,slot==0,
                  cfg.sharing&&cfg.engine=="reactor",s)) {
       q.pending++;if(slot==0)q.primary_issued=true;submitted=true;
      }
     }
    }else{
     while(q.pending<cfg.converge_width&&q.position<q.q->converge.size()&&io.inflight()<cfg.io_credit) {
      auto node=q.q->converge[q.position];
      if(!io.issue(node,&q,true,cfg.sharing&&cfg.engine=="reactor",s))break;
      q.position++;q.pending++;submitted=true;
     }
    }
   }
   auto completions=io.poll(!submitted&&io.inflight()>0);
   for(auto& co:completions)for(auto& w:co.waiters)
    advance(*w.ctx,co,w.primary,cfg,s);
   for(auto it=active.begin();it!=active.end();)
    if((*it)->done){finished++;it=active.erase(it);}else ++it;
   if(!submitted&&completions.empty()&&io.inflight()==0)
    std::this_thread::yield();
  }
 });
 for(auto& t:threads)t.join();
 Stats s;
 for(auto& x:per) {
  s.logical+=x.logical;s.physical+=x.physical;s.shared+=x.shared;
  s.approach+=x.approach;s.converge+=x.converge;s.wasted+=x.wasted;
  s.finished+=x.finished;
  s.latency.insert(s.latency.end(),x.latency.begin(),x.latency.end());
 }
 s.seconds=(now_ns()-start)/1e9;s.qps=s.finished/s.seconds;
 std::sort(s.latency.begin(),s.latency.end());
 require(!s.latency.empty(),"no completed queries");
 s.mean_us=std::accumulate(s.latency.begin(),s.latency.end(),0.)/s.latency.size();
 s.p99_us=s.latency[std::min(s.latency.size()-1,size_t(std::ceil(s.latency.size()*.99))-1)];
 require(s.finished==queries.size(),"query count mismatch");
 require(s.logical==s.approach+s.converge+s.wasted,"logical IO accounting mismatch");
 require(s.logical==s.physical+s.shared,"physical IO accounting mismatch");
 return s;
}
void print(const Config& c,const Stats& s) {
 std::cout<<std::fixed<<std::setprecision(3)
  <<"engine="<<c.engine<<" scheduler="<<c.scheduler<<" workload="<<c.workload
  <<" queries="<<s.finished<<" qps="<<s.qps<<" mean_us="<<s.mean_us
  <<" p99_us="<<s.p99_us<<" logical_io="<<s.logical<<" physical_io="<<s.physical
  <<" inflight_hits="<<s.shared<<" speculative_unused="<<s.wasted
  <<" seconds="<<s.seconds<<"\n";
 if(c.out.empty())return;
 struct stat st{};bool exists=(stat(c.out.c_str(),&st)==0&&st.st_size>0);
 std::ofstream o(c.out,std::ios::app);require(bool(o),"cannot write CSV");
 if(!exists)
  o<<"engine,scheduler,workload,queries,threads,contexts,approach_width,converge_width,sharing,shared_ratio,alpha,accuracy,io_credit,direct,io_delay_us,seconds,qps,mean_us,p99_us,logical_io,physical_io,inflight_hits,speculative_unused\n";
 o<<c.engine<<','<<c.scheduler<<','<<c.workload<<','<<s.finished<<','<<c.threads
  <<','<<c.contexts<<','<<c.approach_width<<','<<c.converge_width
  <<','<<c.sharing<<','<<c.shared_ratio<<','<<c.zipf_alpha
  <<','<<c.region_accuracy<<','<<c.io_credit<<','<<c.direct
  <<','<<c.io_delay_us<<','<<s.seconds<<','<<s.qps<<','<<s.mean_us
  <<','<<s.p99_us<<','<<s.logical<<','<<s.physical
  <<','<<s.shared<<','<<s.wasted<<'\n';
}
}
int main(int argc,char** argv) {
 try {
  auto c=lmr::parse(argc,argv);
  if(c.command=="generate"){lmr::generate(c);return 0;}
  if(c.command=="selftest"){
   c.graph="/tmp/lmr_mb_selftest_graph.bin";c.regions=8;c.nodes_per_region=128;
   c.queries=64;c.threads=2;c.contexts=4;c.approach_depth=3;
   c.converge_nodes=8;c.io_credit=16;c.io_delay_us=0;
   lmr::generate(c);auto qs=lmr::workload(c);
   for(std::string engine:{"openmp","reactor"}){
    c.engine=engine;auto s=lmr::execute(c,qs);lmr::print(c,s);
   }
   unlink(c.graph.c_str());std::cout<<"SELFTEST PASS\n";return 0;
  }
  lmr::require(c.command=="bench","unknown command");
  auto qs=lmr::workload(c);auto s=lmr::execute(c,qs);lmr::print(c,s);
  return 0;
 }catch(const std::exception& e){
  std::cerr<<"ERROR: "<<e.what()<<"\n";return 1;
 }
}