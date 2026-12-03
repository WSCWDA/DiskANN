#include "shadow_frequency.h"
#pragma once
#include <chrono>
#include <array>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
namespace qshape {
inline uint64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct Config { bool frequency_shadow=false; bool enabled=false, trace=false, beam_trace=false; uint32_t beam_prefix_limit=16; std::string sharing="off", hash_policy="mixed"; bool shard_stats=false, breakdown=false, reuse_stats=false; uint64_t inflight_budget=67108864; std::string retention="none", frequency_mode="exact"; uint64_t frequency_budget=1048576,frequency_depth=4; uint64_t ready_budget=16777216, ready_ttl_us=5000; bool ready_stats=false, region_trace=false; uint64_t region_event_limit=4096; std::string prefix="qshape"; };
inline Config& config() { static Config c; return c; }
struct Event { uint64_t id, offset, length, time; int64_t result; const char* kind; };
struct BeamPrefixCandidate { uint32_t rank=0,node_id=0; uint64_t offset=0,length=0; float pq_distance=0; };
struct BeamNodeRead { uint32_t round=0,rank=0,node_id=0; uint64_t offset=0,length=0; };
struct ShardStats {uint64_t lookups=0,owners=0,joins=0,publishes=0,wait_ns=0,hold_ns=0;};
struct ReuseSample {uint64_t gap,offset,length,previous_query,previous_group;};
struct RegionEvent {uint64_t offset,length,time,owner,life; const char* kind;};
struct Query {
 ShadowStats shadow;
 uint32_t beam_entry_id=0;
 uint32_t entry_override=UINT32_MAX;
 bool beam_prefix_seen=false;
 std::vector<BeamPrefixCandidate> beam_prefix;
 std::vector<BeamNodeRead> beam_reads;
 uint64_t region_next=0,region_dropped=0;
 std::vector<RegionEvent> regions;
 void region(uint64_t off,uint64_t len,const char* kind,uint64_t owner,uint64_t life) noexcept {
  if(!config().region_trace)return;
  if(regions.size()>=config().region_event_limit){++region_dropped;return;}
  try{regions.push_back({off,len,now_ns(),owner,life,kind});}catch(...){++region_dropped;}
 }
 uint64_t ready_ttl_evictions=0,ready_capacity_evictions=0,ready_unused_evictions=0,ready_cross_query_hits=0,ready_same_group_hits=0,ready_cross_group_hits=0,ready_hit_age_ns=0,ready_eviction_age_ns=0,ready_retention_ns=0;
 uint64_t frequency_saturations=0,frequency_counter_bytes=0;
 uint64_t frequency_updates=0,frequency_update_failures=0,frequency_shard_entries=0,frequency_gate_checks=0,frequency_gate_accepts=0,frequency_gate_rejects=0,frequency_tracking_ns=0;
 uint64_t ready_hits=0,ready_hit_bytes=0,ready_admissions=0,ready_rejects=0,peak_ready_bytes=0,peak_inflight_bytes=0;
 uint64_t owner_io_ns=0,publish_ns=0,owner_wait_ns=0,consumer_wait_ns=0,owner_copy_ns=0,consumer_copy_ns=0,copy_bytes=0,owner_consumes=0,consumer_consumes=0,ready_before_wait_count=0,blocking_wait_count=0,reuse_lookups=0,reuse_hits=0,reuse_cross_query=0,reuse_same_group=0,reuse_evictions=0;
 std::vector<ReuseSample> reuse;
 std::array<ShardStats,64> shards{};
 uint64_t execution_id=0,group_id=0,dispatch_ns=0,scheduler_ns=0;
 uint64_t id=0,start=0,end=0,submitted=0,bytes=0,completed=0,errors=0,logical=0,hits=0,next=0;
 uint64_t reader_requests=0,reader_bytes=0,shared_hits=0,shared_bytes=0,same_query_hits=0,bypass=0,lookup_ns=0,wait_copy_ns=0,peak_shared_bytes=0;
 int thread=0;
 std::vector<Event> events;
 void event(uint64_t id_,uint64_t off,uint64_t len,const char* kind,int64_t result,uint64_t time) {
  if(config().trace) events.push_back({id_,off,len,time,result,kind});
 }
};
inline Query*& current() { static thread_local Query* q=nullptr; return q; }
struct Scope {
 Query* previous;
 explicit Scope(Query* q):previous(current()) { current()=q; if(q) q->start=now_ns(); }
 ~Scope() { if(current()) current()->end=now_ns(); current()=previous; }
};
inline void write(const std::vector<Query>& qs,const std::string& prefix,uint64_t arrival,uint64_t finish) {
 if(config().frequency_shadow){
  std::ofstream f(prefix+"_shadow.csv"), h(prefix+"_shadow_histogram.csv");
  f<<"query_id,updates,failures,invalid,entries,checks,aa,rr,fa,fr,victims,under\n";
  h<<"query_id,kind,bucket,count\n";
  for(const auto& q:qs){const auto& z=q.shadow;
   f<<q.id<<','<<z.updates<<','<<z.failures<<','<<z.invalid<<','<<z.entries<<','<<z.checks<<','<<z.aa<<','<<z.rr<<','<<z.fa<<','<<z.fr<<','<<z.victims<<','<<z.under<<'\n';
   for(unsigned i=0;i<7;++i){h<<q.id<<",candidate_error,"<<i<<','<<z.candidate_error[i]<<'\n';h<<q.id<<",victim_error,"<<i<<','<<z.victim_error[i]<<'\n';for(unsigned j=0;j<4;++j)h<<q.id<<",margin_"<<j<<','<<i<<','<<z.margin[j][i]<<'\n';}
  }
 }
 std::ofstream out(prefix+"_queries.csv"), summary(prefix+"_summary.csv");
 out<<"query_id,execution_id,group_id,thread_id,arrival_ns,search_start_ns,search_end_ns,logical_node_reads,static_cache_hits,submitted_reads,submitted_bytes,completed_reads,completion_errors,dispatch_ns,scheduler_ns,reader_requests,reader_bytes,shared_hits,shared_bytes,same_query_hits,bypass,lookup_ns,wait_copy_ns,peak_shared_bytes,ready_hits,ready_hit_bytes,ready_admissions,ready_rejects,peak_ready_bytes,peak_inflight_bytes,ready_ttl_evictions,ready_capacity_evictions,ready_unused_evictions,ready_cross_query_hits,ready_same_group_hits,ready_cross_group_hits,ready_hit_age_ns,ready_eviction_age_ns,ready_retention_ns,frequency_updates,frequency_update_failures,frequency_shard_entries,frequency_gate_checks,frequency_gate_accepts,frequency_gate_rejects,frequency_tracking_ns,frequency_saturations,frequency_counter_bytes\n";
 uint64_t reads=0,bytes=0,errors=0,logical=0,hits=0;
 for(const auto& q:qs) {
  out<<q.id<<','<<q.execution_id<<','<<q.group_id<<','<<q.thread<<','<<arrival<<','<<q.start<<','<<q.end<<','<<q.logical<<','<<q.hits<<','<<q.submitted<<','<<q.bytes<<','<<q.completed<<','<<q.errors<<','<<q.dispatch_ns<<','<<q.scheduler_ns<<','<<q.reader_requests<<','<<q.reader_bytes<<','<<q.shared_hits<<','<<q.shared_bytes<<','<<q.same_query_hits<<','<<q.bypass<<','<<q.lookup_ns<<','<<q.wait_copy_ns<<','<<q.peak_shared_bytes<<','<<q.ready_hits<<','<<q.ready_hit_bytes<<','<<q.ready_admissions<<','<<q.ready_rejects<<','<<q.peak_ready_bytes<<','<<q.peak_inflight_bytes<<','<<q.ready_ttl_evictions<<','<<q.ready_capacity_evictions<<','<<q.ready_unused_evictions<<','<<q.ready_cross_query_hits<<','<<q.ready_same_group_hits<<','<<q.ready_cross_group_hits<<','<<q.ready_hit_age_ns<<','<<q.ready_eviction_age_ns<<','<<q.ready_retention_ns<<','<<q.frequency_updates<<','<<q.frequency_update_failures<<','<<q.frequency_shard_entries<<','<<q.frequency_gate_checks<<','<<q.frequency_gate_accepts<<','<<q.frequency_gate_rejects<<','<<q.frequency_tracking_ns<<','<<q.frequency_saturations<<','<<q.frequency_counter_bytes<<'\n';
  reads+=q.submitted;bytes+=q.bytes;errors+=q.errors;logical+=q.logical;hits+=q.hits;
 }
 summary<<"queries,elapsed_ns,logical_node_reads,static_cache_hits,submitted_reads,submitted_bytes,completion_errors\n"<<qs.size()<<','<<finish-arrival<<','<<logical<<','<<hits<<','<<reads<<','<<bytes<<','<<errors<<'\n';
 if(config().breakdown||config().reuse_stats){
  std::ofstream d(prefix+"_diagnostics.csv");
  d<<"query_id,owner_io_ns,publish_ns,owner_wait_ns,consumer_wait_ns,owner_copy_ns,consumer_copy_ns,copy_bytes,owner_consumes,consumer_consumes,ready_before_wait_count,blocking_wait_count,reuse_lookups,reuse_hits,reuse_cross_query,reuse_same_group,reuse_evictions\n";
  for(const auto& q:qs)d<<q.id<<','<<q.owner_io_ns<<','<<q.publish_ns<<','<<q.owner_wait_ns<<','<<q.consumer_wait_ns<<','<<q.owner_copy_ns<<','<<q.consumer_copy_ns<<','<<q.copy_bytes<<','<<q.owner_consumes<<','<<q.consumer_consumes<<','<<q.ready_before_wait_count<<','<<q.blocking_wait_count<<','<<q.reuse_lookups<<','<<q.reuse_hits<<','<<q.reuse_cross_query<<','<<q.reuse_same_group<<','<<q.reuse_evictions<<'\n';
  if(!d)throw std::runtime_error("diagnostics output failed");
 }
 if(config().reuse_stats){
  std::ofstream f(prefix+"_reuse.csv");
  f<<"query_id,group_id,offset,length,previous_query,previous_group,gap_ns\n";
  for(const auto& q:qs)for(const auto& x:q.reuse)f<<q.id<<','<<q.group_id<<','<<x.offset<<','<<x.length<<','<<x.previous_query<<','<<x.previous_group<<','<<x.gap<<'\n';
  if(!f)throw std::runtime_error("reuse output failed");
 }
 if(config().shard_stats){
  std::ofstream shard(prefix+"_shards.csv");
  shard<<"shard_id,lookups,owners,joins,publishes,lock_wait_ns,lock_hold_ns\n";
  for(size_t i=0;i<64;++i){
   ShardStats t;
   for(const auto& q:qs){const auto& s=q.shards[i];t.lookups+=s.lookups;t.owners+=s.owners;t.joins+=s.joins;t.publishes+=s.publishes;t.wait_ns+=s.wait_ns;t.hold_ns+=s.hold_ns;}
   shard<<i<<','<<t.lookups<<','<<t.owners<<','<<t.joins<<','<<t.publishes<<','<<t.wait_ns<<','<<t.hold_ns<<'\n';
  }
  if(!shard)throw std::runtime_error("shard output failed");
 }
 if(config().region_trace){
  std::ofstream f(prefix+"_regions.csv"), m(prefix+"_region_meta.csv");
  f<<"query_id,group_id,sequence,offset,length,timestamp_ns,owner_query,lifecycle,event_type\n";
  m<<"query_id,events,dropped\n";
  for(const auto& q:qs){
   m<<q.id<<','<<q.regions.size()<<','<<q.region_dropped<<'\n';
   uint64_t seq=0;
   for(const auto& e:q.regions)f<<q.id<<','<<q.group_id<<','<<seq++<<','<<e.offset<<','<<e.length<<','<<e.time<<','<<e.owner<<','<<e.life<<','<<e.kind<<'\n';
  }
  if(!f||!m)throw std::runtime_error("region output failed");
 }
 if(config().beam_trace) {
  std::ofstream meta(prefix+"_beam_meta.csv"), pref(prefix+"_beam_prefix.csv"), reads(prefix+"_beam_reads.csv");
  meta<<"query_id,entry_id,prefix_captured,prefix_count,read_count\n";
  pref<<"query_id,entry_id,rank,node_id,offset,length,pq_distance\n";
  reads<<"query_id,round_id,rank,node_id,offset,length\n";
  for(const auto& q:qs){
   meta<<q.id<<','<<q.beam_entry_id<<','<<(q.beam_prefix_seen?1:0)<<','<<q.beam_prefix.size()<<','<<q.beam_reads.size()<<'\n';
   for(const auto& p:q.beam_prefix)pref<<q.id<<','<<q.beam_entry_id<<','<<p.rank<<','<<p.node_id<<','<<p.offset<<','<<p.length<<','<<p.pq_distance<<'\n';
   for(const auto& r:q.beam_reads)reads<<q.id<<','<<r.round<<','<<r.rank<<','<<r.node_id<<','<<r.offset<<','<<r.length<<'\n';
  }
  if(!meta||!pref||!reads)throw std::runtime_error("QShape beam trace output failed");
 }
 if(config().trace) {
  std::ofstream io(prefix+"_io.csv");
  io<<"query_id,thread_id,request_id,offset,length,event_type,timestamp_ns,result\n";
  for(const auto& q:qs) for(const auto& e:q.events) io<<q.id<<','<<q.thread<<','<<e.id<<','<<e.offset<<','<<e.length<<','<<e.kind<<','<<e.time<<','<<e.result<<'\n';
  if(!io) throw std::runtime_error("QShape IO output failed");
 }
 if(!out||!summary) throw std::runtime_error("QShape output failed");
}
}
