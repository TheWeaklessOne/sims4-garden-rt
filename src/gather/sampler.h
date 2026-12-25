#pragma once
#include "scene.h"
#include "wall.h"
#include "programs.h"
#include "tree_bytecode.h"
#include "leaf.h"
#include "worker.h"
#include "crowd.h"
#include "keep.h"
#include "material_color.h"
#include "../dxr/dirt_pairs.h"
#include "../layers/weather.h"
#include "../actors/outdoor.h"
#include "../emission/programs.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include "../alpha/capture.h"

// ReShade integration lives in gather.h. The same implementation is exercised
// by the headless WARP test in this directory (including deferred execution).
namespace gather::detail {
using Microsoft::WRL::ComPtr;
using Key=const void*;
struct Draw {
 unsigned vs{},ps{},n{},instances{},first{};
 int base{};
 unsigned start{};
 bool indexed{};
 uint64_t vsId{};
 Key z{};
 Camera cam{};
 uint64_t cb2{};
};
struct Main {
 Camera cam{};
 Key z{};
 uint64_t cb2{};
};
struct Slot {
 bool receiver=false,leaf=false;
 ComPtr<ID3D11Buffer> buffer;
 ComPtr<ID3D11Query> query;
 UINT bytes{};
 bool evicted=false;
 uint64_t submittedOn{};
 uint64_t watch{};
 uint64_t part{}; // read in parts which waits for this slot, see Parts
 bool frozen=false;
 D3D11_QUERY_DATA_SO_STATISTICS previous{};
};
enum class Status : unsigned char {
 Metadata, Recorded, Topology, Unsupported, Overflow, Shader, Creation, Allocation, Reflected, Limited, AlphaMiss, LeafMiss, LeafBudget, MaskedMiss, HoledMiss,
 Later, // belongs to another part of a read in parts
 Distant // out of reach at the last read from this view
};
struct Row {
 Camera cam{};
 Key z{};
 uint64_t cb2{};
 unsigned vs{},ps{},n{},stride{},offset{},draw{};
 unsigned instances=1;
 unsigned capacity{},output{},leafOrder{};
 unsigned char placementSlot=0;
 bool placementSingle=true;
 bool compact{},terrainDetail{};
 unsigned scenery{}; // ts4scenery geometry shader, holed for ts4cutout
 const ts4cutout::Rule* cut{};
 uint64_t sceneryKey{},shape{};
 uint64_t mesh{}; // Parts::shapeOf, set for solid props when reads have a reach
 bool share=false; // recorded, or refused, in its own part of a read
 bool pressed=false; // no memory for it at that moment
 bool known=false,probe=false; // size seen before, reserved only to measure
 std::shared_ptr<ts4alpha::Capture> alpha;
 Kind kind{};
 Status status=Status::Metadata;
 std::shared_ptr<Slot> so;
 std::shared_ptr<Slot> placement;
 std::shared_ptr<Slot> pair;
 unsigned pairOffset{};
 MaterialSlice material;
};
using Rows=std::vector<Row>;
struct Batch {
 Rows rows;
 std::shared_ptr<Snapshot> out;
 ComPtr<ID3D11Buffer> staging;
 ComPtr<ID3D11Query> ready;
 bool unpaired=false;
 std::vector<uint64_t> unread; // meshes with a draw which this read left out
 // While set, the bytes and counts are already copied, the task owns the
 // real snapshot, and out is only a header with the capture time and camera.
 std::shared_ptr<CpuTask> job;
 uint64_t jobFrame=0;
 size_t copied=0; // spans of the job already taken from the staging buffer
 bool copying=false;
 // Last Present whose executed ballot agreed with this packet after its
 // data had arrived, 0 for none. Decoded inline, the packet would have been
 // published in that very Present.
 uint64_t confirmedOn=0;
 ComPtr<ID3D11Texture2D> colors;
};
struct Signature {
 uint64_t hash{};
 unsigned draws{};
 uint32_t counters{},floors{},ground{};
 uint64_t counterHash{},floorHash{},groundHash{},lotHash{};
 uint32_t lot{},lotDraws{};
 uint64_t roadHash{};
 uint32_t roads{},roadDraws{};
 bool malformed{};
 bool operator==(const Signature&) const = default;
 void add(const Row& r) {
  ++draws;
  malformed|=!r.n||r.n%3!=0;
  if(r.kind==Kind::Counter)counters+=r.n/3;
  else if(r.kind==Kind::Floor)floors+=r.n/3;
  else ground+=r.n/3;
  uint64_t item=14695981039346656037ull;
  // Only the geometry signature is canonical. SO uses the real vertex
  // program and the capture retains the original material and pixel program.
  const bool floor=r.kind==Kind::Floor;
  const bool outdoor=r.kind==Kind::Ground||r.kind==Kind::Road;
  const unsigned vs=floor?ts4dxr::layers::cleanFloorVertex(r.vs,r.ps):
      outdoor?ts4outdoor::cleanVertex(r.vs,r.ps):ts4dxr::cleanVertex(r.vs,r.ps);
  const unsigned ps=floor?ts4dxr::layers::cleanFloorPixel(r.vs,r.ps):
      outdoor?ts4outdoor::cleanPixel(r.vs,r.ps):ts4dxr::cleanProgram(r.vs,r.ps);
  for(unsigned n:{vs,ps,r.n})item=(item^n)*1099511628211ull;
  hash+=item; // ordering can change across submissions
  // Keep the historical aggregate in reports. When testing an individual
  // family, also distinguish draw partitions with identical totals (e.g.
  // roads 147 + 63 vs 148 + 62). Rearranging real draws remains harmless.
  item*=item^(item>>32);
  if(r.kind==Kind::Counter)counterHash+=item;
  else if(r.kind==Kind::Floor)floorHash+=item;
  else {
   groundHash+=item;
   if(r.kind==Kind::Ground&&vs==0xf991e356){
    lotHash+=item;lot+=r.n/3;++lotDraws;
   }
   if(r.kind==Kind::Road){
    roadHash+=item;roads+=r.n/3;++roadDraws;
   }
  }
 }
 bool sameCounters(const Signature& b)const{
  return counters==b.counters&&counterHash==b.counterHash;
 }
 // Counters can switch LOD on the very frame that a strip of floor and
 // terrain enters the frustum. Require two independently unchanged groups
 // of actual submitted draws, plus bounded travel at the call site. This
 // authorizes an early full read, never the reuse of old triangles in it.
 bool sameStreet(const Signature& b)const{
  auto diff=[](uint32_t a,uint32_t c){return a>c?a-c:c-a;};
  if(malformed||b.malformed||!floors||!b.floors||!counters||!b.counters||
     !roads||!b.roads||roadDraws<2||b.roadDraws<2||
     diff(counters,b.counters)>128||diff(floors,b.floors)>32||diff(draws,b.draws)>12||
     diff(ground,b.ground)>1024)return false;
  const bool sameRoads=roads==b.roads&&roadDraws==b.roadDraws&&roadHash==b.roadHash;
  const bool sameLot=lot&&lot==b.lot&&lotHash==b.lotHash&&lotDraws==b.lotDraws;
  const bool sameTerrain=ground>lot+roads&&ground-lot-roads==b.ground-b.lot-b.roads&&
       groundHash-lotHash-roadHash==b.groundHash-b.lotHash-b.roadHash;
  return sameRoads?(sameLot||sameTerrain):
      sameLot&&sameTerrain&&roads!=b.roads&&diff(roads,b.roads)<=128&&diff(roadDraws,b.roadDraws)<=2;
 }
 bool anchored(const Signature& b)const{
  if(malformed||b.malformed||!draws||!b.draws)return false;
  return (floors&&floors==b.floors&&floorHash==b.floorHash)||
         (ground&&ground==b.ground&&groundHash==b.groundHash)||
         (counters&&sameCounters(b));
 }
 // A room without counters has only two groups. One step of the camera can
 // bring floor and ground into view together and leave no unchanged group.
 // The call site requires a moving camera, and a replacement must share
 // world positions with the old packet before it inherits the scene.
 bool sameRoom(const Signature& b)const{
  auto diff=[](uint32_t a,uint32_t c){return a>c?a-c:c-a;};
  return !malformed&&!b.malformed&&!counters&&!b.counters&&ground&&b.ground&&(floors||b.floors)&&
      diff(draws,b.draws)<=12&&diff(floors,b.floors)<=32&&diff(ground,b.ground)<=1024&&
      diff(ground,b.ground)<=(std::max)(ground,b.ground)/4;
 }
 // Near a mirror the executed main view can submit up to six additional
 // floor strips (103..130 triangles). Both independent receiver groups,
 // including their draw hashes, and the camera must be unchanged. This
 // only permits the normal bounded floor debounce, never an age extension.
 bool floorStrip(const Signature& b,bool steady)const{
  auto diff=[](uint32_t a,uint32_t c){return a>c?a-c:c-a;};
  return steady&&!malformed&&!b.malformed&&floors&&b.floors&&counters&&ground&&
      sameCounters(b)&&ground==b.ground&&groundHash==b.groundHash&&
      diff(draws,b.draws)<=6&&diff(floors,b.floors)<=32;
 }
 // TS4 sometimes clips a floor quad or a section of a cabinet on alternate
 // raster jitter phases. Keep the epoch only when an independent receiver
 // class stays present, the terrain is unchanged and the difference is
 // bounded against the last committed sample (not a drifting delta).
 bool localChange(const Signature& b,bool steady=false)const{
  auto diff=[](uint32_t a,uint32_t c){return a>c?a-c:c-a;};
  if(malformed||b.malformed||!draws||!b.draws)return false;
  if(ground!=b.ground||groundHash!=b.groundHash){
   // Water alternates five LotTerrain meshes while roads and staticterrain
   // are identical. These optional lot slices cannot define a scene change.
   return ground>lot&&ground-lot==b.ground-b.lot&&groundHash-lotHash==b.groundHash-b.lotHash&&
       counterHash==b.counterHash&&floorHash==b.floorHash&&draws-lotDraws==b.draws-b.lotDraws&&
       diff(lot,b.lot)<=1024&&diff(lotDraws,b.lotDraws)<=6;
  }
  const auto span=diff(draws,b.draws);
  if(span>2){
   // Mirror can lose a three-draw strip (84/95 floor triangles). Require
   // two unchanged independent groups and an unmoved committed camera.
   return steady&&span==3&&ground&&counters&&counters==b.counters&&counterHash==b.counterHash&&
       floors&&b.floors&&diff(floors,b.floors)<=12;
  }
  if(!counters&&!b.counters&&!ground)return false;
  if(counters==b.counters&&counterHash==b.counterHash&&floors&&b.floors&&diff(floors,b.floors)<=24)return true;
  return floors&&floors==b.floors&&floorHash==b.floorHash&&counters&&b.counters&&diff(counters,b.counters)<=96;
 }
};
struct Diagnostics {
 struct Boundary {uint64_t epoch{},frame{};const char* reason{};};
 std::array<Boundary,6> boundaries{};
 uint64_t latestFrame{},editTimeout{},ageTimeout{},contention{},exceptions{};
 struct CaptureFailure {
  const char* reason{};
  uint64_t frame{},count{};
  unsigned vs{},ps{},vertices{},slots{},poolBytes{},reserved{};
  Stats stats{};
 } captureFailure;
 MaterialDiagnostics color;
 uint64_t frames{},ok{},noVote{},empty{},partial{},depth{},cut{},gap{},options{},overflow{},explicitReset{};
 uint64_t held{},heldBatch{},expired{},noSignature{},signature{},cbRescue{},cameraReject{},unknownCB{};
 uint64_t retryHeld{},retryLost{},retryRecovered{},retryPeak{};
 uint64_t slowRetries{},replayedSlots{},replayedPairs{},replayUnsafe{},replayRejected{};
 uint64_t queue{},ready{},failed{},invalid{},readError{},deadline{},warmup{};
 uint64_t diffCounter{},diffFloor{},diffGround{},otherDiff{},dormant{};
 uint64_t localFrames{},localSkip{},localCommit{},poseChanges{};
 uint64_t earlyFrames{},earlyQueued{},earlyReady{},earlyAborted{},newLot{},travelHeld{},trimmed{},counterWaits{};
 uint64_t placementQueued{},placementReady{},placementChanged{},placementRejected{},placementBytes{};
 uint64_t placementDeferred{},placementCrowded{},placementFull{};
 uint64_t partStarts{},partReads{},partFrames{},partMissing{},partCamera{},partReplay{},partTimeout{},partEdit{},partPressure{},partCopies{};
 uint32_t partsWanted=1;
 struct Mover {unsigned vs{},ps{},n{},streak{};uint64_t frame{};};
 std::array<Mover,4> movers{};
 uint64_t decodeJobs{},decodeInline{},decodeWaits{},decodeBytes{},decodeCopyUs{},decodeUs{},decodeMaxUs{},decodeUncopied{};
 uint64_t detailQueued{},detailDropped{};
 uint64_t sceneryQueued{},sceneryDropped{},sceneryKept{},scenerySized{},coreDropped{},rowsDropped{};
 uint64_t lost{};unsigned lostVS{},lostPS{},lostWant{},lostNeed{},lostWritten{};
 uint64_t poolTrims{},poolExpanded{},leafPressure{},scenePressure{},corePressure{};
 uint64_t leafSized{},leafSaved{},leafResizeMiss{},leafRetry{};
 unsigned peakPool{},peakBusy{},peakSlots{};
 uint64_t stillFrames{},stillQueued{},leafReuse{},leafDecode{},leafReuseTri{};
 uint64_t meshReuse{},meshDecode{},meshReuseTri{};
 uint64_t poseAbsent{},poseOld{},poseFresh{};
 uint64_t poseWaiting{},poseFull{},poseHigh{},poseDisplaced{},poseDrained{},poseAborted{},poseReplayed{};
 uint64_t poseReadyAge[5]{},poseShownAge[5]{};
 uint64_t crowdGroups{},crowdKept{},crowdHidden{},crowdTrimmed{},crowdSwitches{},crowdFloor{},crowdPartial{};
 uint32_t poseFlying{};
 uint64_t mismatchFrame{};
 Signature from{},to{};
 void print(FILE* f)const{
  if(!f)return;
  fprintf(f,"geometryContention resets=%llu exceptions=%llu\n",contention,exceptions);
  fprintf(f,"geometry frames=%llu valid=%llu noVote=%llu empty=%llu partial=%llu depth=%llu cut=%llu gap=%llu config=%llu overflow=%llu clear=%llu held=%llu heldBatch=%llu expired=%llu noSignature=%llu signature=%llu cbRescue=%llu cameraReject=%llu unknownCB=%llu queued=%llu ready=%llu failed=%llu invalid=%llu readError=%llu deadline=%llu warmup=%llu\n",
          frames,ok,noVote,empty,partial,depth,cut,gap,options,overflow,explicitReset,held,heldBatch,expired,
          noSignature,signature,cbRescue,cameraReject,unknownCB,queue,ready,failed,invalid,readError,deadline,warmup);
  fprintf(f,"geometryDiff counter=%llu floor=%llu ground=%llu other=%llu dormant=%llu frame=%llu C/F/G/draws/hash=%u/%u/%u/%u/%llx->%u/%u/%u/%u/%llx\n",
          diffCounter,diffFloor,diffGround,otherDiff,dormant,mismatchFrame,
          from.counters,from.floors,from.ground,from.draws,from.hash,
          to.counters,to.floors,to.ground,to.draws,to.hash);
  fprintf(f,"geometryLocal differing=%llu defer=%llu commit=%llu poses=%llu\n",
          localFrames,localSkip,localCommit,poseChanges);
  fprintf(f,"geometryRefresh frames=%llu queued=%llu complete=%llu cancelled=%llu boundary=%llu travelRetry=%llu trimmed=%llu phaseWait=%llu\n",
          earlyFrames,earlyQueued,earlyReady,earlyAborted,newLot,travelHeld,trimmed,counterWaits);
  for(const auto& e:boundaries)if(e.reason&&e.frame+120>=latestFrame)
   fprintf(f,"geometryEpoch frame=%llu epoch=%llu reason=%s editTimeout=%llu ageTimeout=%llu\n",
           e.frame,e.epoch,e.reason,editTimeout,ageTimeout);
  const auto& err=captureFailure;
  if(peakBusy)
   fprintf(f,"geometryPool peak=%u busy=%u slots=%u expanded=%llu trims=%llu leafShort=%llu sceneShort=%llu coreShort=%llu leafSized=%llu saved=%llu resizeMiss=%llu retry=%llu coreDropped=%llu rowsDropped=%llu\n",
           peakPool,peakBusy,peakSlots,poolExpanded,poolTrims,leafPressure,scenePressure,corePressure,
           leafSized,leafSaved,leafResizeMiss,leafRetry,coreDropped,rowsDropped);
  if(err.reason&&err.frame+120>=latestFrame)
   fprintf(f,"geometryReject frame=%llu count=%llu reason=%s vs=%08x ps=%08x vertices=%u slots=%u bytes=%u reserved=%u read=%u selected=%u submitted=%u limited=%u overflow=%u alloc=%u skipped=%u unsupported=%u\n",
           err.frame,err.count,err.reason,err.vs,err.ps,err.vertices,err.slots,err.poolBytes,err.reserved,
           err.stats.readBytes,err.stats.selected,err.stats.submitted,err.stats.limited,err.stats.overflow,
           err.stats.alloc,err.stats.skipped,err.stats.unsupported);
  fprintf(f,"geometryPlacement queued=%llu ready=%llu changed=%llu discarded=%llu bytes=%llu deferred=%llu\n",
          placementQueued,placementReady,placementChanged,placementRejected,placementBytes,placementDeferred);
  if(partsWanted) // zero for the sampler of moving things
   fprintf(f,"geometryParts parts=%u started=%llu complete=%llu frames=%llu waiting=%llu camera=%llu replay=%llu timeout=%llu edit=%llu pressure=%llu copies=%llu crowded=%llu full=%llu\n",
           partsWanted,partStarts,partReads,partFrames,partMissing,partCamera,partReplay,partTimeout,partEdit,partPressure,partCopies,placementCrowded,placementFull);
  for(const auto& m:movers)if(m.vs&&m.frame+600>=latestFrame)
   fprintf(f,"geometryMover vs=%08x ps=%08x vertices=%u streak=%u frame=%llu\n",m.vs,m.ps,m.n,m.streak,m.frame);
  if(decodeJobs)
   fprintf(f,"geometryDecode jobs=%llu inline=%llu waits=%llu bytes=%llu copyUs=%llu workerUs=%llu maxWorkerUs=%llu uncopied=%llu\n",
           decodeJobs,decodeInline,decodeWaits,decodeBytes,decodeCopyUs,decodeUs,decodeMaxUs,decodeUncopied);
  if(sceneryQueued||sceneryDropped)
   fprintf(f,"geometryScenery queuedTri=%llu droppedTri=%llu nearTri=%llu resized=%llu lost=%llu last=%08x/%08x want=%u need=%u written=%u\n",
    sceneryQueued,sceneryDropped,sceneryKept,scenerySized,lost,lostVS,lostPS,lostWant,lostNeed,lostWritten);
  if(detailQueued||detailDropped)
   fprintf(f,"geometryTerrain detailQueuedTri=%llu detailDroppedTri=%llu\n",detailQueued,detailDropped);
  fprintf(f,"geometryCost still=%llu stillQueued=%llu foliageReuse=%llu foliageDecode=%llu foliageReusedTri=%llu\n",
          stillFrames,stillQueued,leafReuse,leafDecode,leafReuseTri);
  fprintf(f,"geometryReuse rows=%llu decoded=%llu triangles=%llu\n",meshReuse,meshDecode,meshReuseTri);
  fprintf(f,"geometryRetry held=%llu lost=%llu recovered=%llu peakFailures=%llu\n",
          retryHeld,retryLost,retryRecovered,retryPeak);
  fprintf(f,"geometryReplay saved=%llu savedPair=%llu unsafe=%llu rejected=%llu backoff=%llu\n",
          replayedSlots,replayedPairs,replayUnsafe,replayRejected,slowRetries);
  if(color.created||color.unavailable||color.stateMiss||color.allocFail||color.shaderFail)
   fprintf(f,"geometryRadiance new=%llu reuse=%llu unsupported=%llu gs=%llu state=%llu alloc=%llu overlap=%llu copies=%llu map=%llu floor=%llu wall=%llu invalid=%llu bytes=%llu hr=%08x\n",
           color.created,color.reused,color.unavailable,color.shaderFail,color.stateMiss,color.allocFail,color.overlap,
           color.copied,color.failedMap,color.floorKnown,color.wallKnown,color.invalid,color.readBytes,
           unsigned(color.last));
 }
};

class Sampler {
 const bool motion;
 uint64_t parentEpoch=0;
 // Rows are metadata. Only those within the vertex budgets own a buffer.
 // A venue in the city submits 95k triangles besides its receivers. With room
 // for 64k the last draws of every turn of the camera found none, up to 41k
 // triangles of buildings left the scene and came back with the draw order.
 static constexpr unsigned maxRows=4096,maxVertices=3*131072;
 // Kept free for counters, floors and ground, which identify the scene.
 static constexpr unsigned firstRows=1024;
 // Recording precedes the camera ballot. Mirror's second b2 can contribute
 // ~10k static and ~11k leaf triangles before the 63k main-view statics.
 // The skyline behind a city lot is 25k more in a view of its own.
 // Reserve staging only after the actual DSV and camera have been accepted.
 static constexpr unsigned alternateVertices=3*32768,treeVertices=3*8192;
 // Extra TerrainHigh layers 1..3 use only the space remaining AFTER the
 // foreground, foliage, paired wall endpoints and the four-layer terrain.
 static constexpr unsigned detailVertices=3*16384;
 // Buildings and street props within the ray scene, after everything else.
 static constexpr unsigned sceneryVertices=3*40960,sceneryDraw=3*6144;
 static constexpr unsigned maxPoolBytes=32*1024*1024;
 // Moving geometry. A frame may record twice before Present, and up to six
 // recordings of a crowd are alive while their readbacks are in flight.
 // A Sim has two to six draws. Rows are metadata, no number of them drops the packet.
 static constexpr unsigned poseVertices=3*poseFaces*3,poseRecord=2*poseVertices;
 static constexpr unsigned posePoolBytes=256*1024*1024,poseRows=8192;
 unsigned softPool()const{return motion?3*maxPoolBytes:maxPoolBytes;}
 size_t rowLimit()const{return motion?poseRows:maxRows;}
 static bool first(Kind k){return primary(k)||k==Kind::Ground||k==Kind::Road;}
 static size_t rowLimit(Kind k){return first(k)?maxRows:maxRows-firstRows;}
 // A Mirror ballot pins up to 14 MiB. Seven simultaneous ballots require
 // ~43 MiB for solid geometry, including the wall endpoint pass. Only
 // genuinely retained lists can expand the normal 32 MiB pool.
 static constexpr unsigned staticPoolBytes=96*1024*1024,leafPoolBytes=19*1024*1024;
 static constexpr unsigned maxWaitFrames=30;
 static constexpr unsigned poseCapacity=4;
 // Render callbacks can arrive under different external D3D locks. Bound
 // the wait and discard incomplete submissions after any timed-out call.
 std::timed_mutex lock;
 std::atomic<bool> interrupted{false};
 std::atomic<uint64_t> missedLocks{0};
 auto enterRenderer(){
  std::unique_lock l(lock,std::try_to_lock);
  if(!l&&!l.try_lock_for(std::chrono::milliseconds(16))){
   missedLocks.fetch_add(1,std::memory_order_relaxed);
   interrupted.store(true,std::memory_order_release);
  }
  return l;
 }
 // Teardown runs on the game's own thread. A recorder stuck in the driver
 // keeps its resources, and the next Present empties the instance instead.
 static constexpr std::chrono::milliseconds teardownWait{100};
 std::atomic<bool> draining{false};
 auto enterTeardown(std::chrono::milliseconds wait=teardownWait){
  // After one timeout only look whether the recorder has left.
  std::unique_lock l(lock,std::try_to_lock);
  if(!l&&!draining)(void)l.try_lock_for(wait);
  return l;
 }
 // D3D objects which lose their last owner leave through this list, after the
 // renderer lock is released. A Release may wait for the runtime, and the
 // runtime may be waiting for a recorder. Only set while the lock is held.
 using Discarded=std::vector<std::shared_ptr<void>>;
 Discarded* disposal=nullptr;
 template<class T> void discard(T object)noexcept{
  try{if(disposal)disposal->push_back(std::make_shared<T>(std::move(object)));}catch(...){}
 }
 struct Dispose {
  Sampler& owner;
  Dispose(Sampler& s,Discarded& out):owner(s){owner.disposal=&out;}
  ~Dispose(){owner.disposal=nullptr;}
  Dispose(const Dispose&)=delete;
  Dispose& operator=(const Dispose&)=delete;
 };
 // What a draw is needed for, readable without the renderer lock. While
 // Present holds the lock the answer is not known yet, and a recorder has to
 // wait for it. Otherwise its draw would be missing in a capture that starts.
 enum Mode : unsigned {Off,Sample,Armed,Parted,Unknown};
 std::atomic<unsigned> mode{Off};
 void announce(){mode.store(armed?parts.on?Parted:Armed:measuring?Sample:Off,std::memory_order_release);}
 struct Announce {
  Sampler& s;
  explicit Announce(Sampler& owner):s(owner){s.mode.store(Unknown,std::memory_order_release);}
  ~Announce(){s.announce();}
  Announce(const Announce&)=delete;
  Announce& operator=(const Announce&)=delete;
 };
 // Recorders between their first look and their last D3D call.
 std::atomic<unsigned> recorders{0};
 struct Inside {
  std::atomic<unsigned>& count;
  explicit Inside(std::atomic<unsigned>& c):count(c){count.fetch_add(1,std::memory_order_acq_rel);}
  ~Inside(){count.fetch_sub(1,std::memory_order_acq_rel);}
  Inside(const Inside&)=delete;
  Inside& operator=(const Inside&)=delete;
 };
 std::atomic<bool> enabled{false};
 std::atomic<unsigned> classes{0};
 Options opt{};
 // Shader registration may run inside a native Create* callback on a
 // different thread. It must not wait on a recorder making D3D calls.
 std::mutex codeLock;
 std::map<unsigned,std::vector<unsigned char>> code;
 // One vertex program can serve pairs with different captured outputs. The
 // stream layout is fixed when its shader is created, so it is in the key.
 Programs programs;
 static constexpr unsigned holed=0x8000;
 // Vertices of a batch that were near the camera at its last capture.
 // Most of a skyline is far away and needs no space at all.
 struct Need {unsigned size=0;std::array<float,6> view{};uint64_t frame=0;};
 // Kept free for 32 slots which only measure, see place().
 static constexpr unsigned probeSlot=3*64,probeSpace=32*probeSlot;
 static constexpr unsigned sceneryMost=sceneryVertices-probeSpace;
 std::unordered_map<uint64_t,Need> sizes,olderSizes;
 uint64_t grownOn=0;
 unsigned grownRuns=0;
 using Slots=std::vector<std::shared_ptr<Slot>>;
 Slots pool;
 unsigned poolBytes=0;
 bool retiring=false;
 uint64_t lastPressure=0;
 // ReShade can finish or destroy a list while holding a driver lock. These
 // callbacks must never wait for the renderer, invoke D3D, or run a COM
 // destructor. Only the renderer inspects rows, after pinning their owner.
 // D3D11 command lists for successive views can be recorded on the same
 // side of Present, or straddle it. Spending a *single* recording allowance
 // in the first list used to silently strip the next view's furniture and
 // foliage. Bound each static recording independently. The executed ballot
 // still shares the staging, receiver and per-class limits in queue(), and
 // acquire() bounds all live slots, even for lists that never execute.
 struct Budget {
  unsigned solid{},core{},leaves{},masked{},trees{},detail{},lateLocal{},scenery{};
 };
 struct Recording {Rows rows;Budget spent;};
 using Record=std::shared_ptr<Recording>;
 std::mutex recordsMx;
 // A scene change does not reset a deferred context or destroy its list.
 // Obsolete lists retain write ownership, including radiance and placement,
 // but never contribute to a new scene, even after another execution.
 std::map<Key,Record> pending,obsolete;
 std::vector<Record> retired;
 void unlinkRecord(Key key){ // recordsMx held
  auto node=pending.extract(key);
  if(node.empty())node=obsolete.extract(key);
  if(!node.empty()&&node.mapped())retired.push_back(std::move(node.mapped()));
 }
 void quarantine(Key key){
  // Even the first draw may have timed out. Reject the remaining tail
  // until this exact recorder reaches Finish or Reset. Keep any earlier
  // SO slots pinned for the whole lifetime of the resulting list.
  std::lock_guard records(recordsMx);
  if(auto node=pending.extract(key);!node.empty())obsolete.insert(std::move(node));
  else obsolete.try_emplace(key,Record{});
 }
 Record findRecord(Key key,bool create){ // renderer lock held
  std::lock_guard records(recordsMx);
  auto it=pending.find(key);
  if(it!=pending.end())return it->second;
  if(!create||obsolete.contains(key))return {};
  if(pending.size()+obsolete.size()>=256){overflow=true;return {};}
  return pending.emplace(key,std::make_shared<Recording>()).first->second;
 }
 void clearRecords(bool all,bool shutdown=false){ // renderer lock held
  decltype(pending) previousLists,previousObsolete;
  decltype(retired) released;
  {
   std::lock_guard records(recordsMx);
   if(shutdown){
    pending.swap(previousLists);
    obsolete.swap(previousObsolete);
   }else if(all)obsolete.merge(pending);
   retired.swap(released);
  }
  // Slots go back to the pool at once. What only a list owned leaves later.
  const auto leave=[&](Record& list){
   if(!list)return;
   if(list.use_count()==1)for(auto& row:list->rows)unpin(row);
   discard(std::move(list));
  };
  for(auto& list:released)leave(list);
  for(auto* lists:{&previousLists,&previousObsolete})for(auto& entry:*lists)leave(entry.second);
 }
 // The pools keep the slots of a row, the row only marks them as busy.
 static void unpin(Row& row){
  row.so.reset();row.pair.reset();row.placement.reset();
  row.material={};
 }
 void retire(Batch& batch){
  Batch old=std::exchange(batch,{});
  for(auto& row:old.rows)unpin(row);
  old.out.reset();old.job.reset();
  discard(std::move(old));
 }
 void forget(Rows& rows){
  for(auto& row:rows)if(row.alpha.use_count()==1)discard(std::move(row.alpha));
  rows.clear();
 }
 Rows submitted;
 Result result,anchor;
 Main previous{};
 Signature signature{};
 Signature queuedSignature{},readySignature{},observedSignature{};
 bool queuedEarly=false,trimmed=false;
 unsigned editFrames=0,counterRun=0,counterWait=0;
 bool retrySafe=false;
 Signature candidate{};
 unsigned stableFrames=0;
 Diagnostics counters{};
 // A draw on the next deferred list may already be inside the driver.
 // Present's consumers only need CPU data from the completed submission.
 // Never take the renderer lock from a getter or call D3D under viewLock.
 std::mutex viewLock;
 Diagnostics completed{};
 Result completedResult;
 void complete(){
  Result keep=result;
  std::lock_guard view(viewLock);
  completedResult.swap(keep);
  completed=counters;
 }
 // A read of a resting view records its draws over several Presents, one
 // share of them at a time. The copy, the packet and the checks stay those of
 // one complete read: it is queued in a Present whose own ballot has a stream
 // for every draw, all under exactly the same camera. Cabinets and floors are
 // recorded every time, their ballots differ between raster phases.
 // Lists are often recorded one Present ahead, therefore a share is not
 // expected to arrive together. Each draw is identified by its mesh range and
 // its position among the draws of the same range.
 struct Parts {
  static constexpr unsigned most=8;
  struct Taken {Row row;unsigned of=0;};
  bool on=false,broken=false;
  unsigned count=1,now=0;
  uint64_t ticket=0,began=0,rest=0;
  Camera cam{};
  std::map<std::pair<uint64_t,unsigned>,Taken> taken;
  std::unordered_map<uint64_t,unsigned> share,total,index;
  unsigned of(uint64_t shape)const{
   const auto it=share.find(shape);
   return it!=share.end()&&it->second<count?it->second:unsigned((shape>>32^shape)%count);
  }
  static uint64_t shapeOf(const Draw& d){
   uint64_t key=14695981039346656037ull;
   for(const uint64_t x:{uint64_t(d.vs)<<32|d.ps,uint64_t(d.n)<<32|d.instances,uint64_t(d.first)<<32|unsigned(d.base),uint64_t(d.start)<<1|uint64_t(d.indexed)})
    key=(key^x)*1099511628211ull;
   return key;
  }
  // Shares of about equal work, remembered for the next read.
  void balance(const Rows& rows){
   std::unordered_map<uint64_t,uint64_t> cost;
   for(const auto& row:rows)if(row.so&&!primary(row.kind))
    cost[row.shape]+=16*1024+uint64_t(row.n)*4+uint64_t(row.capacity)*row.stride+(row.pair?uint64_t(row.n)*wallStride:0);
   std::vector<std::pair<uint64_t,uint64_t>> order;
   order.reserve(cost.size());
   for(const auto& [shape,sum]:cost)order.emplace_back(sum,shape);
   std::sort(order.rbegin(),order.rend());
   std::array<uint64_t,most> load{};
   share.clear();
   for(const auto& [sum,shape]:order){
    const auto k=unsigned(std::min_element(load.begin(),load.begin()+count)-load.begin());
    load[k]+=sum;share[shape]=k;
   }
  }
 } parts;
 static bool exactView(const Camera& a,const Camera& b){
  return !std::memcmp(a.data(),b.data(),3*sizeof(float))&&!std::memcmp(a.data()+20,b.data()+20,16*sizeof(float));
 }
 void stopParts()noexcept{
  if(!parts.on)return;
  parts.on=parts.broken=false;
  for(auto& [id,one]:parts.taken){
   unpin(one.row);
   if(one.row.alpha&&one.row.alpha.use_count()==1)discard(std::move(one.row.alpha));
  }
  parts.taken.clear();
 }
 // Only a read which begins now, of a scene which is known and at rest.
 void startParts(const Main& main,uint64_t frame){
  if(motion||parts.on||!armed||opt.parts<2||!stationary||badBatches||outdoorRefresh||trimmed||
     flights[0].batch.out||!result||!result->valid||result->epoch!=epoch||!inScene||partialFrames||frame<parts.rest||
     !observedSignature.sameCounters(readySignature))return;
  parts.count=(std::min)(opt.parts,Parts::most);
  parts.on=true;parts.broken=false;parts.now=0;++parts.ticket;parts.began=frame;parts.cam=main.cam;
  ++counters.partStarts;
 }
 // Keep the streams of this ballot. True when none is missing any more, then
 // submitted holds one recorded row per draw.
 bool collectParts(const Main& main,uint64_t frame){
  auto& p=parts;
  const auto quit=[&](uint64_t& why){++why;stopParts();return false;};
  if(p.broken)return quit(counters.partReplay);
  if(!exactView(main.cam,p.cam))return quit(counters.partCamera);
  if(frame-p.began>4*p.count)return quit(counters.partTimeout);
  ++counters.partFrames;
  p.total.clear();p.index.clear();
  const auto selected=[&](const Row& row){return row.z==main.z&&accepts(row,main);};
  bool early=false; // recorded before the read began
  for(const auto& row:submitted)if(selected(row)){
   early|=!row.shape;
   ++p.total[row.shape];
  }
  p.now=(p.now+1)%p.count;
  if(early)return false;
  unsigned missing=0;
  for(const auto& row:submitted){
   if(!selected(row))continue;
   const auto id=std::make_pair(row.shape,p.index[row.shape]++);
   const auto of=p.total[row.shape];
   if(row.share){
    // A refusal is an answer as well, the draw does not wait any longer.
    if(primary(row.kind))continue;
    // Memory may be free again for a complete read, never leave a gap.
    if(row.pressed){p.rest=frame+600;return quit(counters.partPressure);}
    if(row.so)row.so->part=p.ticket;
    auto& one=p.taken[id];
    one.row=row;one.of=of;
   }else if(row.status==Status::Later){
    const auto it=p.taken.find(id);
    missing+=it==p.taken.end()||it->second.of!=of;
   }
  }
  if(missing){++counters.partMissing;return false;}
  p.index.clear();
  for(auto& row:submitted){
   if(!selected(row))continue;
   const auto id=std::make_pair(row.shape,p.index[row.shape]++);
   if(row.status!=Status::Later)continue;
   Row known=p.taken.find(id)->second.row;
   known.cam=row.cam;known.cb2=row.cb2;known.leafOrder=row.leafOrder;
   row=std::move(known);
  }
  return true;
 }
 void queueParts(ID3D11DeviceContext* ctx,const Main& main,uint64_t frame,const Signature* early=nullptr){
  if(!collectParts(main,frame))return;
  bool fresh=parts.share.empty();
  for(const auto& row:submitted)if(!fresh&&row.so&&!primary(row.kind))fresh=!parts.share.contains(row.shape);
  if(fresh)parts.balance(submitted);
  ++counters.partReads;
  stopParts();
  queue(ctx,main,frame,flights[0],early);
 }
 unsigned partialFrames=0,badBatches=0;
 unsigned noCacheFailures=0;
 uint64_t readTicket=0;
 unsigned idleFrames=0;
 unsigned outdoorMode=0;
 uint64_t outdoorRefresh=0;
 uint64_t epoch=0,version=0,last=0,due=0;
 bool inScene=false,armed=false,overflow=false;
 bool stationary=false;
 unsigned cadence()const{return stationary?opt.stationaryPeriod:opt.period;}
 Budget direct{};
 unsigned reserved=0,attempt=0; // aggregate recorded vertices for diagnostics
 // A count cannot detect rigid motion. An unchanged first triangle can
 // also hide a different cabinet on a reused list token. Probe all small
 // cabinet sets, the leading triangle and budgeted interior samples. These
 // vertices never render, and a match never extends the full deadline.
 static constexpr unsigned placementLimit=96,placementPeriod=5,probeVertices=3*512;
 bool allCounters=false;
 static unsigned probeCount(bool all,Kind kind,unsigned n){
  return all&&kind==Kind::Counter&&n<=probeVertices?n:3;
 }

 // Always keep each primary probe. Share spare draw slots across the
 // eligible rows in a ring. The first pulse after a population change or
 // rejected recording measures demand before any surplus is assigned.
 static constexpr unsigned spotCount=8,spotLimit=2;
 static bool dispersed(unsigned n){return n>=3*48&&n!=UINT_MAX;}
 static unsigned probeFirst(unsigned n,unsigned slot){
  // Offset interior samples from common half-/quarter-mesh seams.
  constexpr unsigned parts[spotCount]={17,29,9,25,5,21,13,32};
  const auto tris=n/3;
  return 3*(slot==spotCount?tris-1:unsigned(uint64_t(parts[slot-1])*tris/32));
 }
 struct Spots {
  unsigned slot=0,count=0;
  unsigned first[spotLimit]{};
 };
 struct PlacementPlan {
  unsigned rows=0,large=0,reserve=placementLimit,cursor=0,visited=0,spent=0;
  // Draws come and go at the edge of the view. Free room for them, doubled
  // when the extra samples ran into the limit and halved after 32 good pulses.
  unsigned slack=0,calm=0;
  void publish(unsigned count,unsigned eligible){
   if(count!=rows||eligible!=large){
    rows=count;large=eligible;reserve=placementLimit;cursor=0;
   }
   visited=spent=0;
  }
  Spots select(unsigned n,const Draw& d,unsigned draws){
   Spots out;
   // Reissuing only the kth instance restarts SV_InstanceID and can
   // change the per-instance fetch with a non-unit input step rate.
   if(d.instances!=1||n!=d.n)return out;
   const unsigned id=visited++;
   if(id>=large||reserve>=placementLimit||draws>=placementLimit)return out;
   const auto cap=(std::min)(spotLimit*large,placementLimit-reserve);
   const unsigned pos=(id+large-cursor%large)%large;
   if(pos>=cap)return out;
   out.slot=1+((cursor+pos)/large)%spotCount;
   for(unsigned k=0;k<spotLimit&&pos+k*large<cap&&draws+k<placementLimit;++k){
    const auto index=probeFirst(n,1+(out.slot-1+k)%spotCount);
    if(index>UINT_MAX-d.first)break;
    out.first[k]=d.first+index;
    ++out.count;
   }
   if(!out.count)out.slot=0;
   spent+=out.count;
   return out;
  }
  void crowded(){slack=(std::min)(placementLimit,(std::max)(4u,2*slack));calm=0;}
  void finish(unsigned draws,bool rejected){
   if(!rejected&&++calm>=32){slack/=2;calm=0;}
   reserve=rejected||draws<spent?placementLimit:(std::min)(placementLimit,(std::max)(rows,draws-spent)+slack);
   if(!rejected&&large)cursor=(cursor+spent)%(large*spotCount);
   visited=spent=0;
  }
 } placementPlan;
 struct Placement {
  bool bank=false;
  unsigned slot=0,spots=0;
  float extra[9*spotLimit]{};
  unsigned vs{},ps{},n{};
  float xyz[9]{};
  std::vector<float> rest;
  template<class R> bool read(const Inverse& inv,const R& row,const float* src,unsigned vertices){
   vs=ts4dxr::cleanVertex(row.vs,row.ps);ps=ts4dxr::cleanProgram(row.vs,row.ps);n=row.n;
   Stats check{};
   if((row.stride!=28&&row.stride!=40)||vertices<3||vertices>n||vertices>probeVertices)return false;
   for(unsigned i=0;i<3;i++)if(!inv.vertex(src+i*(row.stride/4),true,xyz+3*i,check))return false;
   slot=row.placementSlot;
   if(vertices==3&&row.output==n&&row.placementSingle&&dispersed(n)){
    bank=true;
    rest.resize(9*spotCount);
    for(unsigned k=0;k<spotCount;++k){
     const unsigned first=probeFirst(n,k+1);
     for(unsigned j=0;j<3;++j)if(!inv.vertex(src+(first+j)*(row.stride/4),true,
         rest.data()+k*9+j*3,check))return false;
    }
   }else if(slot){
    if(slot>spotCount||vertices%3||vertices<6||vertices>3*(spotLimit+1))return false;
    spots=vertices/3-1;
    for(unsigned j=0;j<spots*3;++j)
     if(!inv.vertex(src+(3+j)*(row.stride/4),true,extra+3*j,check))return false;
   }else if(vertices>3){
    rest.resize((vertices-3)*3);
    for(unsigned i=3;i<vertices;++i)
     if(!inv.vertex(src+i*(row.stride/4),true,rest.data()+3*(i-3),check))return false;
   }
   return true;
  }
  bool same(const Placement& other)const{
   if(vs!=other.vs||ps!=other.ps||n!=other.n)return false;
   for(unsigned i=0;i<9;++i)if(!(std::abs(xyz[i]-other.xyz[i])<.001f))return false;
   if(other.bank){
    if(!rest.empty())return false;
    for(unsigned k=0;k<spots;++k){
     const auto* ref=other.rest.data()+9*((slot-1+k)%spotCount);
     for(unsigned i=0;i<9;++i)if(!(std::abs(extra[9*k+i]-ref[i])<.001f))return false;
    }
    return true;
   }
   if(slot||rest.size()!=other.rest.size())return false;
   for(size_t i=0;i<rest.size();++i)if(!(std::abs(rest[i]-other.rest[i])<.001f))return false;
   return true;
  }
 };
 // A placement which keeps changing belongs to an animated object, or to a
 // draw the full read cannot represent. Its first two reports still refresh
 // the scene at once. Later ones wait 15, 30, then 60 Presents, unless the
 // object came to rest at a place which was not reported yet.
 using Shape=std::array<unsigned,3>;
 using Corners=std::array<float,9>;
 struct Mover {
  Shape id{};
  unsigned streak=0;
  uint64_t last=0,until=0;
  std::vector<Corners> reported;
 };
 static constexpr unsigned moverMemory=240,maxMovers=16;
 static std::vector<Corners> corners(const std::vector<Placement>& rows,const Shape& id){
  std::vector<Corners> out;
  for(const auto& p:rows)if(p.vs==id[0]&&p.ps==id[1]&&p.n==id[2]){
   Corners c;std::copy_n(p.xyz,9,c.begin());out.push_back(c);
  }
  return out;
 }
 static bool sameCorners(const std::vector<Corners>& a,const std::vector<Corners>& b){
  if(a.size()!=b.size())return false;
  std::array<bool,placementLimit> used{};
  for(const auto& p:a){
   size_t i=0;
   for(;i<b.size();++i){
    if(used[i])continue;
    bool equal=true;
    for(unsigned k=0;k<9&&equal;++k)equal=std::abs(p[k]-b[i][k])<.001f;
    if(equal)break;
   }
   if(i==b.size())return false;
   used[i]=true;
  }
  return true;
 }
 bool reportMove(const Shape& id,const std::vector<Placement>& now,uint64_t frame){
  auto it=std::find_if(movers.begin(),movers.end(),[&](const Mover& m){return m.id==id;});
  if(it==movers.end()){
   if(movers.size()>=maxMovers)
    movers.erase(std::min_element(movers.begin(),movers.end(),[](const Mover& a,const Mover& b){return a.last<b.last;}));
   it=movers.insert(movers.end(),Mover{id,0,0,0,{}});
  }
  auto& m=*it;
  if(frame-m.last>moverMemory)m.streak=0;
  m.last=frame;
  auto at=corners(now,id);
  const bool rests=probedOn&&frame-probedOn<=4*placementPeriod&&
      sameCorners(at,corners(probed,id))&&!sameCorners(at,m.reported);
  if(m.streak>=2&&frame<m.until&&!rests)return false;
  ++m.streak;
  m.until=frame+(m.streak<2?0u:(std::min)(60u,15u<<(std::min)(m.streak-2,2u)));
  m.reported=std::move(at);
  auto& log=counters.movers[(id[0]^id[1]^id[2])%counters.movers.size()];
  log={id[0],id[1],id[2],m.streak,frame};
  return true;
 }
 static bool watchFurniture(Type t,unsigned vs,unsigned ps){
  return t.tex==3&&(t.kind==Kind::Counter||t.kind==Kind::Static||
      t.kind==Kind::Cutout)&&!ts4emit::screen(vs,ps);
 }
 std::vector<Placement> placed,probed;
 std::vector<Mover> movers;
 uint64_t placementDue=0,probedOn=0;
 unsigned placementDraws=0,probeReserved=0;
 bool measuring=false,placementMiss=false,positionEdit=false;
 ComPtr<ID3D11Device> device;
 struct Stage {
  ComPtr<ID3D11Buffer> buf;
  ComPtr<ID3D11Query> query;
  UINT bytes{};
  MaterialPage colors;
 };
 struct Flight {
  Batch batch;
  Stage reusable;
  uint64_t generation{};
  bool expired=false;
 };
 std::array<Flight,poseCapacity> flights;
 unsigned nextFlight=0;
 MaterialPool materials;
 ts4alpha::RegionCache alphaRegions;
 struct LeafCache {
  uint64_t frame=0;
  struct Part {
   unsigned vs{},ps{},vertices{};
   size_t offset{};
   unsigned first{},count{},cut{},hit{};
  };
  std::vector<Part> parts;
  std::vector<unsigned char> data;
  void clear(){frame=0;parts.clear();data.clear();}
 };
 LeafCache leaves,nextLeaves;
 std::shared_ptr<Memory> memory=std::make_shared<Memory>(); // resting objects of this scene
 uint64_t droppedBefore=0;
 // Draws of one shape in this Present, and the most in one Present since the
 // last read. Only counters, floors, terrain and roads are recorded always.
 struct Between {Kind kind{};unsigned vs{},ps{},n{},instances{},now{},most{};};
 std::vector<Between> between;
 void countBetween(const Row& row){
  for(auto& b:between)if(b.kind==row.kind&&b.vs==row.vs&&b.ps==row.ps&&b.n==row.n&&b.instances==row.instances){++b.now;return;}
  between.push_back({row.kind,row.vs,row.ps,row.n,row.instances,1,0});
 }
 // Under retained-list pressure a stationary camera can use previous GS
 // counts as a sizing hint, including draws which yielded zero triangles.
 // Ordering is never used to reuse positions, masks or query results.
 struct LeafSize {unsigned vs{},ps{},n{},output{},raw{};};
 std::vector<LeafSize> leafSizes,olderLeaves;
 unsigned leafOrder=0;
 void rememberLeaves(const Rows& rows){
  olderLeaves.swap(leafSizes);leafSizes.clear();
  for(const auto& row:rows)if(row.kind==Kind::Leaf&&row.leafOrder<maxRows){
   if(leafSizes.size()<=row.leafOrder)leafSizes.resize(row.leafOrder+1);
   leafSizes[row.leafOrder]={row.vs,row.ps,row.n,row.output,row.output};
  }
  // Equal-sized siblings can exchange order or vanish for one sample.
  // Use two raw counts for sizing only. Never reuse their geometry or alpha.
  for(auto group:{&leafSizes,&olderLeaves})for(const auto& peer:*group)if(peer.raw)
   for(auto& hint:leafSizes)if(hint.vs==peer.vs&&hint.ps==peer.ps&&hint.n==peer.n)
    hint.output=(std::max)(hint.output,peer.raw);
 }
 static bool leafDrift(const Camera& a,const Camera& b){
  // Mirror's eye keeps settling vertically for several seconds on pause.
  // Require nearly fixed projection/direction for W-based distance tests.
  for(unsigned i=0;i<3;++i)if(!(std::abs(a[i]-b[i])<=.2f))return false;
  for(unsigned i=20;i<36;++i)if(!(std::abs(a[i]-b[i])<=.001f))return false;
  return true;
 }
 void sizeLeaf(Row& row,const Camera& cam){
  row.leafOrder=leafOrder++;
  if(row.cut)return; // already sized by its own last capture
  if(poolBytes<maxPoolBytes/2||row.leafOrder>=leafSizes.size()||
     !result||!result->valid||result->epoch!=epoch||last<result->frame||
     last-result->frame>cadence()+maxWaitFrames||!leafDrift(result->camera,cam))return;
  const auto& prior=leafSizes[row.leafOrder];
  if(prior.vs!=row.vs||prior.ps!=row.ps||prior.n!=row.n||prior.output>=row.capacity)return;
  // Round up to 128 triangles and leave spare blocks for animation. For
  // small translations the +1 distance envelope across 14 archived views
  // adds up to 502 faces on instanced meshes and 1143 on the short LOD.
  unsigned spare=1;
  if(!steadyView(result->camera,cam)){
   const auto variant=leafVariant(row.ps);
   if(variant==12||variant==21)return;
   spare=variant==2||variant==26?4:2;
  }
  const unsigned budget=3*128*((prior.output+3*128-1)/(3*128)+spare);
  if(budget>=row.capacity)return;
  ++counters.leafSized;counters.leafSaved+=uint64_t(row.capacity-budget)*16;
  row.capacity=budget;
 }
 bool shortLeaf(const Row& row)const{
  // A pack plant that outgrew its space is missing once and fits next time.
  return row.kind==Kind::Leaf&&!row.cut&&row.output==UINT_MAX&&
      row.capacity<(std::min)(row.n,leafCapacity(row.ps,leafVariant(row.ps)));
 }
 // Per-class ordinal is only an index. A hit requires the source bytes,
 // camera, epoch, shader pair and output range of the last valid snapshot.
 struct MeshCache {
  struct Part {
   unsigned vs{},ps{},first{},count{};
   std::vector<unsigned char> bytes;
  };
  struct Group {size_t cursor{};std::vector<Part> entries;};
  std::array<Group,3> groups;
  uint64_t frame=0;
  void clear(){frame=0;for(auto& g:groups){g.cursor=0;g.entries.clear();}}
  // The triangles of the last prop were taken out of the snapshot again.
  void dropped(){auto& g=groups[0];if(g.cursor)g.entries[g.cursor-1]={};}
  void finish(uint64_t f) {
   frame=f;
   for(auto& g:groups){g.entries.resize(g.cursor);g.cursor=0;}
  }
  template<class R> bool appendMesh(const Snapshot* previous,Snapshot& s,const Inverse& inv,const R& row,const float* src,Diagnostics& diag) {
   const auto k=row.kind;
   auto& g=groups[k==Kind::Static?0:k==Kind::Ground?1:2];
   if(g.entries.size()<=g.cursor)g.entries.emplace_back();
   auto& saved=g.entries[g.cursor++];
   auto& dst=array(s,k);
   const size_t length=size_t(row.output)*row.stride;
   const auto first=unsigned(dst.size());
   if(previous&&frame==previous->frame&&saved.vs==row.vs&&saved.ps==row.ps&&
      saved.count==row.output*3&&saved.bytes.size()==length&&
      !std::memcmp(src,saved.bytes.data(),length)){
    const auto& old=k==Kind::Static?previous->statics:k==Kind::Ground?previous->ground:previous->roads;
    if(size_t(saved.first)+saved.count<=old.size()){
     dst.insert(dst.end(),old.begin()+saved.first,old.begin()+saved.first+saved.count);
     saved.first=first;
     ++s.stats.captured;s.stats.vertices+=row.output;
     s.stats.maxError=(std::max)(s.stats.maxError,previous->stats.maxError);
     ++diag.meshReuse;diag.meshReuseTri+=row.output/3;
     return true;
    }
   }
   ++diag.meshDecode;
   if(!append(s,inv,k,row.vs,row.ps,src,row.output,row.stride/4,row.stride==28,row.draw)){
    saved={};return false;
   }
   saved.vs=row.vs;saved.ps=row.ps;saved.first=first;saved.count=unsigned(dst.size()-first);
   const auto* bytes=reinterpret_cast<const unsigned char*>(src);
   saved.bytes.assign(bytes,bytes+length);
   return true;
  }
 } staticMeshes;
 using Clock=std::chrono::steady_clock;
 // One finished readback without any D3D object. It is decoded either in
 // place on the mapped pages, or by the worker from a private copy.
 struct Decode final : CpuTask {
  struct Item {
   Kind kind{};
   unsigned vs{},ps{},n{},output{},stride{},draw{};
   bool compact{},placementSingle{},watched{},pair{},resolved{},holed{};
   unsigned char placementSlot{};
   size_t offset{},pairOffset{};
   unsigned extra{},extraCount{}; // cutout faces or material colors in "read"
   uint64_t mesh{};
   unsigned instances=1;
  };
  static_assert(std::is_trivially_copyable_v<Item>);
  static float plantRange(unsigned vs,unsigned ps){
   const auto* rule=ts4cutout::find(vs,ps);
   return rule?ts4cutout::recipes[rule->recipe].range:0.f;
  }
  std::vector<Item> items;
  const unsigned char* bytes=nullptr;
  std::unique_ptr<unsigned char[]> storage;
  size_t capacity=0;
  std::shared_ptr<Snapshot> out;
  Result previous,reference;    // reference: the packet to compare with
  std::array<Result,2> garbage; // released on the decoding thread
  Snapshot read;                // what had to be read through the context
  Inverse inv;
  Options opt;
  bool motion=false,sameView=false,memo=false,cached=false;
  LeafCache leaves,nextLeaves;
  MeshCache meshes;
  std::vector<Placement> placed;
 std::vector<PosePart> parts;  // moving draws in out->dynamics
 std::shared_ptr<PoseStore> poses;
  std::shared_ptr<const Memory> memory; // as published, shared with later reads
  std::shared_ptr<Memory> remembered;   // with this read, takes over when it is published
  std::vector<Memory::Piece> pieces; // what each static draw left in its class
  bool havePlaced=false,allCounters=false,compared=false,same=false;
  std::vector<std::pair<uint64_t,bool>> reached; // per solid prop: any part within reach
  // Boxes of the triangles against a box around the camera, as the ray scene
  // selects them.
  static bool reaches(const Snapshot& s,size_t first,float reach){
   for(size_t i=first*9;i+9<=s.statics.size();i+=9){
    const float* p=s.statics.data()+i;
    bool in=true;
    for(unsigned k=0;k<3&&in;++k){
     const float a=(std::min)({p[k],p[k+3],p[k+6]})-s.camera[k],b=(std::max)({p[k],p[k+3],p[k+6]})-s.camera[k];
     in=!(a>reach||b<-reach);
    }
    if(in)return true;
   }
   return false;
  }
  struct Span {size_t from=0,to=0,size=0;};
  std::vector<Span> spans; // staging to storage
  Diagnostics diag;
  uint64_t elapsedUs=0;
  void run()noexcept override{
   const auto start=Clock::now();
   garbage={};
   try{decode();}
   catch(...){out->valid=false;havePlaced=compared=false;leaves.clear();nextLeaves.clear();meshes.clear();++out->stats.failedQuery;}
   elapsedUs=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
  }
  void decode(){
   auto& s=*out;
   auto& stats=s.stats;
   bool coreOK=true;
   size_t cursor=0; // floats written to dynamics
   parts.clear();
   pieces.clear();
   reached.clear();
   const Item* open=nullptr;size_t openAt=0;
   const auto taken=[&](Kind k){return Memory::size(s,k);};
   // Closes the entry of the previous draw. A draw which left nothing was
   // drawn all the same and is reported with the ones that were not read.
   const auto note=[&](const Item* next){
    if(open){
     const auto& row=*open;
     const auto count=taken(row.kind)-openAt;
     if(count)pieces.push_back({row.kind,row.vs,row.ps,row.n,row.instances,
        !row.compact&&row.kind!=Kind::Cutout&&row.kind!=Kind::Masked&&row.kind!=Kind::Leaf&&count==row.n/3,unsigned(openAt),unsigned(count)});
     else s.missed.push_back({unsigned(row.kind),row.vs,row.ps,row.n,row.instances});
    }
    open=next&&memory&&Memory::keeps(next->kind)?next:nullptr;
    if(open)openAt=taken(open->kind);
   };
   // Clipping can turn one triangle into three, so the first estimate is not a
   // bound. Every writer below asks for its own room first.
   const auto roomFor=[&](size_t floats){
    if(s.dynamics.size()-cursor<floats)s.dynamics.resize(cursor+floats+floats/8);
    return s.dynamics.data()+cursor;
   };
   if(motion){
    size_t need=0;for(const auto& row:items)need+=size_t(row.output)*3;
    s.dynamics=poses->take();
    if(s.dynamics.size()<need){
     if(s.dynamics.capacity()<need){s.dynamics.clear();s.dynamics.reserve(need+need/8);}
     s.dynamics.resize(need);
    }
   }
   if(sameView){
    s.statics.reserve(previous->statics.size());s.ground.reserve(previous->ground.size());s.roads.reserve(previous->roads.size());
    s.walls.reserve(previous->walls.size());s.floors.reserve(previous->floors.size());s.counters.reserve(previous->counters.size());
   }
   nextLeaves.clear();
   if(stats.leafRecord){
    unsigned accepted=0;
    for(const auto& row:items)if(row.kind==Kind::Leaf&&row.output!=UINT_MAX)accepted+=row.output/3;
    const auto planned=(std::min)(leafMaxOutput,accepted*6)*9;
    s.foliage.reserve(planned);
    nextLeaves.data.reserve(size_t(accepted)*48);
    nextLeaves.parts.reserve(stats.leafRecord);
   }
   for(const auto& row:items) {
    note(&row);
    const auto* src=reinterpret_cast<const float*>(bytes+row.offset);
    if(row.kind==Kind::Masked){
     const auto first=s.statics.size()/9;
     if(row.output==UINT_MAX||(row.output&&!((ts4glass::variant(row.ps)||ts4emit::cutout(row.vs,row.ps))?
        ts4glass::decode(s,inv,src,row.output,maskedMaxOutput):decodeLeaf(s,inv,src,row.output,true,row.ps))))++stats.maskedMiss;
     else if(ts4emit::cutout(row.vs,row.ps))ts4emit::note(s,first);
     continue;
    }
    if(row.kind==Kind::Leaf){
     if(row.output==UINT_MAX){++stats.leafFull;continue;}
     if(!row.output)continue;
     const auto id=nextLeaves.parts.size();
     const size_t length=size_t(row.output)*16;
     const auto* data=reinterpret_cast<const unsigned char*>(src);
     auto& next=nextLeaves.parts.emplace_back();
     next.vs=row.vs;next.ps=row.ps;next.vertices=row.output;
     next.offset=nextLeaves.data.size();next.first=unsigned(s.foliage.size()/9);
     bool reused=false;
     // Both geometry and opacity must match. Never cache by shader, SRV
     // address, instance count or draw order alone.
     if(memo&&id<leaves.parts.size()){
      const auto& prev=leaves.parts[id];
      if(prev.vs==row.vs&&prev.ps==row.ps&&prev.vertices==row.output&&
         prev.offset+length<=leaves.data.size()&&next.first+prev.count<=leafMaxOutput&&
         size_t(prev.first+prev.count)*9<=previous->foliage.size()&&
         !std::memcmp(data,leaves.data.data()+prev.offset,length)){
       auto first=previous->foliage.begin()+size_t(prev.first)*9;
       s.foliage.insert(s.foliage.end(),first,first+size_t(prev.count)*9);
       next.count=prev.count;next.cut=prev.cut;next.hit=prev.hit;
       stats.leafKept+=prev.count;stats.leafHit+=prev.hit;stats.leafCut+=prev.cut;
       stats.vertices+=row.output;++stats.captured;
       ++diag.leafReuse;diag.leafReuseTri+=prev.count;
       reused=true;
      }
     }
     if(!reused){
      ++diag.leafDecode;
      const auto cut=stats.leafCut;
      if(!decodeLeaf(s,inv,src,row.output,false,row.ps,plantRange(row.vs,row.ps))){
       ++stats.leafMiss;nextLeaves.parts.pop_back();continue;
      }
      next.count=unsigned(s.foliage.size()/9)-next.first;
      next.hit=row.output/3;next.cut=stats.leafCut-cut;
     }
     nextLeaves.data.insert(nextLeaves.data.end(),data,data+length);
     continue;
    }
    if(row.compact){
     if(row.output==UINT_MAX){++stats.treeFull;stats.treeRejected+=row.n/3;continue;}
     stats.treeRejected+=(row.n-row.output)/3;
     if(row.output==0)continue;
     if(row.holed){
      const auto first=s.statics.size()/9;
      if(!decodeLeaf(s,inv,src,row.output,true,row.ps,plantRange(row.vs,row.ps)))++stats.holedMiss;
      else if(ts4scenery::selfLit(row.ps))ts4scenery::note(s.lit,first,s.statics.size()/9);
      continue;
     }
    }else if(row.output==UINT_MAX){++stats.unreadable;continue;}
    if(row.kind==Kind::Cutout) {
     const auto first=read.statics.begin()+size_t(row.extra)*9;
     s.statics.insert(s.statics.end(),first,first+size_t(row.extraCount)*9);
     continue;
    }
    if(motion){
     const auto start=cursor;
     if(const auto cut=ts4actors::clip(row.vs,row.ps)){
      read.dynamics.clear();read.stats=stats;
      const bool ok=appendPoseCut(read,inv,src,row.output,row.stride/4,cut);
      stats=read.stats;
      if(!ok){++diag.invalid;continue;}
      const auto n=read.dynamics.size();
      if(n)std::memcpy(roomFor(n),read.dynamics.data(),n*sizeof(float));
      cursor+=n;
     }else{
      if(row.output%3||row.stride!=28||!detail::poseVertices(inv,src,row.output,7,roomFor(size_t(row.output)*3),stats)){
       ++stats.invalid;++diag.invalid;continue;
      }
      cursor+=size_t(row.output)*3;stats.vertices+=row.output;++stats.captured;
     }
     parts.push_back({start/9,(cursor-start)/9});
     continue;
    }
    const auto first=s.statics.size()/9;
    const bool mesh=cached&&!row.compact&&(row.kind==Kind::Static||row.kind==Kind::Ground||row.kind==Kind::Road);
    const bool ok=mesh?meshes.appendMesh(sameView?previous.get():nullptr,s,inv,row,src,diag):
                       append(s,inv,row.kind,row.vs,row.ps,src,row.output,row.stride/4,row.stride==28,row.draw);
    if(ok&&row.mesh){
     const bool in=reaches(s,first,opt.within);
     reached.push_back({row.mesh,in});
     if(!in){
      // Drawn, but no evidence for the memory of resting objects either.
      s.statics.resize(first*9);
      if(mesh)meshes.dropped();
      open=nullptr;
      continue;
     }
    }
    if(!ok){
     ++stats.invalid;
     ++diag.invalid;
     if(primary(row.kind))coreOK=false;
    }else if(row.kind==Kind::Static&&ts4emit::videoMaps(row.ps)&&ts4emit::screen(row.vs,row.ps))ts4emit::note(s,first);
    else if(row.compact)stats.treeKept+=row.output/3;
    else if(row.kind==Kind::Wall)
     appendWallPair(s,row.pair?reinterpret_cast<const float*>(bytes+row.pairOffset):nullptr,row.n);
    if(ok&&row.kind==Kind::Static&&ts4scenery::selfLit(row.ps))ts4scenery::note(s.lit,first,s.statics.size()/9);
    if(ok&&row.kind==Kind::Static&&ts4scenery::slab(row.vs,row.ps))ts4scenery::note(s.slabs,first,s.statics.size()/9);
    if(ok&&opt.radiance&&(row.kind==Kind::Floor||row.kind==Kind::Wall)){
     auto& dst=row.kind==Kind::Floor?s.floorRGB:s.wallRGB;
     const auto& colors=row.kind==Kind::Floor?read.floorRGB:read.wallRGB;
     dst.insert(dst.end(),colors.begin()+row.extra,colors.begin()+row.extra+row.extraCount);
    }
   }
   note(nullptr);
   if(motion)s.dynamics.resize(cursor);
   floorPlane(s);
   // A draw that found no room is missing as a whole. That is no reason to
   // take every other Sim away with it.
   s.valid=motion?!s.dynamics.empty():
      coreOK&&((s.hasFloor&&!s.counters.empty())||
      !s.walls.empty()||!s.statics.empty()||!s.ground.empty()||!s.roads.empty());
   if(s.valid&&stats.leafRecord){nextLeaves.frame=s.frame;std::swap(leaves,nextLeaves);}
   if(s.valid&&!motion&&opt.statics){
    havePlaced=true;
    allCounters=s.counters.size()<=size_t(probeVertices)*3;
    for(const auto& row:items){
     if(!row.watched)continue;
     const auto* src=reinterpret_cast<const float*>(bytes+row.offset);
     if(placed.size()>=placementLimit||row.output<3||row.output==UINT_MAX||row.compact||
        !placed.emplace_back().read(inv,row,src,probeCount(allCounters,row.kind,row.n))){
      placed.clear();break;
     }
    }
   }
   if(cached&&s.valid)meshes.finish(s.frame);
   else if(cached||meshes.frame)meshes.clear();
   if(memory&&s.valid){
    remembered=std::make_shared<Memory>(*memory);
    remembered->update(s,pieces);
   }
   if(s.valid&&reference){
    same=equivalent(s,*reference);
    compared=true;
   }
  }
 };
 CpuWorker decoder;
 std::shared_ptr<Decode> spareDecode;
 std::shared_ptr<PoseStore> poses=std::make_shared<PoseStore>();
 Crowd crowd;
 PoseFloor poseFloor;

 static uint32_t aligned(uint32_t n) {return (n+255u)&~255u;}
 void trimPool(unsigned target,Discarded* releaseAfter=nullptr){
  const auto before=poolBytes;
  std::erase_if(pool,[&](const auto& slot){
   if(poolBytes<=target||slot.use_count()!=1)return false;
   if(releaseAfter)releaseAfter->push_back(slot);
   else if(disposal)disposal->push_back(slot);
   poolBytes-=slot->bytes;return true;
  });
  if(poolBytes<before)++counters.poolTrims;
 }
 static bool fill(ID3D11Device* d,Slot& slot){
  if(slot.buffer&&slot.query)return true;
  slot.buffer.Reset();slot.query.Reset();
  D3D11_BUFFER_DESC b{};b.ByteWidth=slot.bytes;b.BindFlags=D3D11_BIND_STREAM_OUTPUT;
  const D3D11_QUERY_DESC q{D3D11_QUERY_SO_STATISTICS_STREAM0,0};
  return SUCCEEDED(d->CreateBuffer(&b,nullptr,&slot.buffer))&&SUCCEEDED(d->CreateQuery(&q,&slot.query));
 }
 std::shared_ptr<Slot> acquire(ID3D11Device* d,uint32_t bytes,bool receiver=false,bool leaf=false,bool local=false,bool spill=false,Discarded* releaseAfter=nullptr) {
  // The camera vote happens after recording. Reserve room for the late
  // cabinets and floors before any optional draw, even with multiple b2.
  const auto reserve=receiver?0u:local?1u:2u;
  const auto maxSlots=motion?poseRows*(poseCapacity+1):1536*6-reserve*128;
  // An optional late receiver must leave room for a full subsequent ballot.
   const auto limit=motion?posePoolBytes:spill?staticPoolBytes-maxPoolBytes/2:staticPoolBytes-reserve*512*1024;
  bytes=aligned(bytes);
  Slot* best=nullptr;
  std::shared_ptr<Slot>* found=nullptr;
  unsigned busy=0,used=0,foliage=0;
  for(auto& slot:pool) {
   if(slot.use_count()!=1){
    ++used;busy+=slot->bytes;
    if(leaf&&slot->leaf)foliage+=slot->bytes;
    continue;
   }
   if(slot->evicted||slot->receiver!=receiver||slot->leaf!=leaf||slot->bytes<bytes)continue;
   // A three-vertex placement probe must not pin a quarter-MiB tree slot
   // until the immutable parent list retires.
   if(!motion&&slot->bytes>(std::max)(4096u,2*bytes))continue;
   if(!best||slot->bytes<best->bytes){found=&slot;best=slot.get();}
  }
  const auto fits=[&](unsigned size){
   return busy+size<=limit&&(!leaf||foliage+size<=leafPoolBytes);
  };
  if(used>=maxSlots||!fits(bytes)){
   if(leaf)++counters.leafPressure;
   else if(receiver)++counters.corePressure;
   else ++counters.scenePressure;
   return {};
  }
  const bool reuse=found&&fits(best->bytes);
  const auto demand=busy+(reuse?best->bytes:bytes);
  counters.peakBusy=(std::max)(counters.peakBusy,demand);
  counters.peakSlots=(std::max)(counters.peakSlots,used+1);
   if(demand>softPool())lastPressure=last;
  if(reuse){(*found)->part=0;return *found;}
   const unsigned absolute=motion?posePoolBytes:staticPoolBytes;
  if(poolBytes+bytes>absolute||pool.size()>=maxSlots||
      (poolBytes<=softPool()&&poolBytes+bytes>softPool())){
   // Only idle slots are disposable. A list can be executed again after
   // the frame which created it, even when its previous query is ready.
   trimPool(0,releaseAfter);
  }
  auto slot=std::make_shared<Slot>();
  slot->bytes=bytes;slot->receiver=receiver;slot->leaf=leaf;
  // A recorder passes no device and calls fill() after the lock.
  if(d&&!fill(d,*slot)){
   if(releaseAfter)releaseAfter->push_back(std::move(slot));
   return {};
  }
   if(poolBytes<=softPool()&&poolBytes+bytes>softPool())++counters.poolExpanded;
  pool.push_back(slot);poolBytes+=bytes;
  counters.peakPool=(std::max)(counters.peakPool,poolBytes);
  return slot;
 }
 // A capture takes three steps. inspect() reads the context and creates what
 // is missing, reserve() finds space under the renderer lock without any D3D
 // call, draw() creates the buffers and records. A recorder which waits in
 // the runtime therefore never holds the lock that Present needs.
 struct Plan {
  Status state=Status::Metadata; // first check of the pipeline that failed
  unsigned stride=16;
  ComPtr<ID3D11Device> dev;
  ComPtr<ID3D11VertexShader> vs,wallVS;
  ComPtr<ID3D11GeometryShader> so,wallSO;
  ComPtr<ID3D11Buffer> recipe;
 };
 static unsigned leafProgram(const Type& type,const ts4cutout::Rule* cut,unsigned ps){
  if(type.kind!=Kind::Leaf&&type.kind!=Kind::Masked)return 0;
  return cut?leafGeneric:leafVariant(ps);
 }
 static bool compactTree(unsigned vs,unsigned n){
  return (vs==0x0fd5ef02||vs==0xfd1231df||vs==0xa5835dc3)&&n>3*8192;
 }
 Status inspect(ID3D11DeviceContext* ctx,const Draw& d,const Type& type,const ts4cutout::Rule* cut,unsigned scenery,unsigned n,Plan& plan) {
  const bool masked=type.kind==Kind::Masked;
  const bool leaf=type.kind==Kind::Leaf||masked;
  const auto variant=leafProgram(type,cut,d.ps);
  // reserve() reports these cases before it looks at the plan.
  if(variant>=leafVariantCount||(leaf&&!variant))return masked?Status::MaskedMiss:Status::LeafMiss;
  D3D11_PRIMITIVE_TOPOLOGY topology{};
  ctx->IAGetPrimitiveTopology(&topology);
  if(topology!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)return Status::Topology;
  ctx->VSGetShader(&plan.vs,nullptr,nullptr);
  if(!plan.vs||reinterpret_cast<uint64_t>(plan.vs.Get())!=d.vsId)return Status::Shader;
  ComPtr<ID3D11RasterizerState> rs;
  ctx->RSGetState(&rs);
  D3D11_RASTERIZER_DESC raster{};
  if(rs)rs->GetDesc(&raster);
  // All measured primary geometry has cull=2 or 1. Mirror may share both
  // a depth target and b2 with the main camera but uses reversed culling.
  if(!rs||raster.CullMode==D3D11_CULL_BACK)return Status::Reflected;
  ComPtr<ID3D11DepthStencilState> zs;
  UINT ref=0;
  ctx->OMGetDepthStencilState(&zs,&ref);
  if(zs){
   D3D11_DEPTH_STENCIL_DESC depth{};zs->GetDesc(&depth);
   const auto mask=type.kind==Kind::Glass?D3D11_DEPTH_WRITE_MASK_ZERO:D3D11_DEPTH_WRITE_MASK_ALL;
   if(!depth.DepthEnable||depth.DepthWriteMask!=mask)
    return Status::Unsupported;
  }else if(type.kind==Kind::Glass)return Status::Unsupported;
  if(motion||type.kind==Kind::Glass||type.kind==Kind::Cutout||masked||ts4emit::screen(d.vs,d.ps)||scenery||cut) {
   ComPtr<ID3D11BlendState> blend;
   FLOAT factors[4]{};UINT mask=0;
   ctx->OMGetBlendState(&blend,factors,&mask);
   if(blend&&!(cut&&cut->plant)) {
    D3D11_BLEND_DESC bs{};blend->GetDesc(&bs);
    if((bs.RenderTarget[0].BlendEnable!=FALSE)!=(type.kind==Kind::Glass)||bs.AlphaToCoverageEnable)
     return Status::Unsupported;
   }else if(type.kind==Kind::Glass)return Status::Unsupported;
  }
  ComPtr<ID3D11GeometryShader> old;
  ComPtr<ID3D11HullShader> hs;
  ComPtr<ID3D11DomainShader> ds;
  ctx->GSGetShader(&old,nullptr,nullptr);
  ctx->HSGetShader(&hs,nullptr,nullptr);
  ctx->DSGetShader(&ds,nullptr,nullptr);
  if(old||hs||ds)return Status::Unsupported;
  ID3D11Buffer* bound[4]{};ctx->SOGetTargets(4,bound);bool soBusy=false;
  for(auto *b:bound)if(b){b->Release();soBusy=true;}
  if(soBusy)return Status::Unsupported;
  ctx->GetDevice(&plan.dev);
  auto* dev=plan.dev.Get();
  const auto clip=motion?ts4actors::clip(d.vs,d.ps):0u;
  plan.stride=type.kind==Kind::Cutout?40:type.tex<0?16:28;
  if(clip)plan.stride=(clip&2)?36:32;
  using GS=ID3D11GeometryShader;
  const auto compact=[&](const void* code,size_t size,GS** out){
   const D3D11_SO_DECLARATION_ENTRY desc={0,"SV_Position",0,0,4,0};
   return SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(code,size,&desc,1,&plan.stride,1,
      D3D11_SO_NO_RASTERIZED_STREAM,nullptr,out));
  };
  if(cut){
   plan.so=programs.get<GS>(dev,Programs::Cut,cut->layout,[&](GS** out){return ts4cutout::createShader(dev,*cut,out);});
   plan.recipe=programs.get<ID3D11Buffer>(dev,Programs::CutRule,cut->recipe,[&](ID3D11Buffer** out){return ts4cutout::createRecipe(dev,*cut,out);});
   if(!plan.recipe)return Status::Creation;
  }else if(leaf)
   plan.so=programs.get<GS>(dev,Programs::Foliage,variant,[&](GS** out){return createLeaf(dev,variant,out);});
  else if(scenery)
   plan.so=programs.get<GS>(dev,Programs::Scenery,scenery,[&](GS** out){
    return compact(ts4scenery::blobs[scenery].data,ts4scenery::blobs[scenery].size,out);});
  else if(compactTree(d.vs,n))
   plan.so=programs.get<GS>(dev,Programs::Tree,0,[&](GS** out){return compact(treeBytecode,sizeof(treeBytecode),out);});
  else {
   const std::vector<unsigned char>* bin=nullptr;
   {
    std::lock_guard registration(codeLock);
    auto found=code.find(d.vs);
    if(found==code.end())return Status::Shader;
    bin=&found->second; // insert-only map, immutable after registration
   }
   const uint64_t layout=uint64_t(d.vs)<<32|(clip?clip&2u:uint64_t(type.kind==Kind::Cutout)<<8|(unsigned(type.tex+1)&255u));
   plan.so=programs.get<GS>(dev,clip?Programs::Clipped:Programs::Plain,layout,[&](GS** out){
    D3D11_SO_DECLARATION_ENTRY desc[]={
     {0,"SV_Position",0,0,4,0},
     {0,"TEXCOORD",UINT(type.tex<0?0:type.tex),0,3,0},
     {0,"TEXCOORD",6,0,3,0}};
    if(clip)desc[2]={0,"TEXCOORD",1,2,BYTE(clip&2?2:1),0};
    return SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(
       bin->data(),bin->size(),desc,type.kind==Kind::Cutout||clip?3:type.tex<0?1:2,&plan.stride,1,
       D3D11_SO_NO_RASTERIZED_STREAM,nullptr,out));});
  }
  if(!plan.so)return Status::Creation;
  if(type.kind==Kind::Wall){
   plan.wallVS=programs.get<ID3D11VertexShader>(dev,Programs::WallVS,0,[&](ID3D11VertexShader** out){return createWallVertex(dev,out);});
   plan.wallSO=programs.get<GS>(dev,Programs::WallSO,0,[&](GS** out){return createWallOutput(dev,out);});
  }
  return Status::Recorded;
 }
 static std::array<float,6> viewOf(const Camera& c){return {c[0],c[1],c[2],c[32],c[33],c[34]};}
 static bool movedView(const std::array<float,6>& a,const std::array<float,6>& b){
  float dot=0;
  for(unsigned i=0;i<3;++i){
   if(!(std::abs(a[i]-b[i])<=2.f))return true;
   dot+=a[i+3]*b[i+3];
  }
  return !(dot>=.97f);
 }
 void remember(const Row& row,unsigned size,uint64_t frame){
  // Two generations. Emptying the table at once would forget the whole
  // street and drop its larger pieces together.
  if(sizes.size()>=4096&&!sizes.contains(row.sceneryKey)){olderSizes=std::move(sizes);sizes.clear();}
  // Different objects may share programs, vertex count and offsets. All of
  // them have to fit, so the largest one of a capture counts.
  auto& need=sizes[row.sceneryKey];
  if(need.size&&need.frame==frame)size=(std::max)(size,need.size);
  need={size,viewOf(row.cam),frame};
 }
 // Props which the last read from this view found wholly out of reach. They
 // are tried again when the camera has moved, and now and then at rest.
 struct Far {std::array<float,6> view{};uint64_t frame=0;bool left=false;};
 std::unordered_map<uint64_t,Far> distant;
 static constexpr uint64_t distantFrames=1200;
 bool tooFar(uint64_t mesh,const Camera& cam){
  const auto it=distant.find(mesh);
  if(it==distant.end())return false;
  auto& f=it->second;
  // Not all in one read, their number would push out the near ones again.
  return f.left=last<f.frame+distantFrames+mesh%distantFrames&&!movedView(f.view,viewOf(cam));
 }
 void learnReach(const Decode& work,const Snapshot& snap,const std::vector<uint64_t>& unread){
  if(!snap.valid||opt.within<=0)return;
  std::unordered_map<uint64_t,bool> all;
  for(const auto& [mesh,in]:work.reached)all[mesh]|=in;
  // Of equal props one may be near while only the far one was read.
  for(const auto mesh:unread)if(const auto it=all.find(mesh);it!=all.end())it->second=true;
  if(distant.size()>16384)distant.clear();
  for(const auto& [mesh,in]:all)
   if(in)distant.erase(mesh);
   else distant[mesh]={viewOf(snap.camera),snap.frame,false};
 }
 // Space for a draw of which only the near part is written. It follows what
 // the draw wrote last time, with a quarter to spare. A draw which found no
 // place, or needs more than its class may ever have, keeps a small slot
 // after the view has changed. Its counter tells when it fits again.
 bool place(Row& row,const Draw& d,unsigned first,unsigned most,unsigned room){
  uint64_t key=14695981039346656037ull;
  for(const uint64_t x:{uint64_t(d.vs)<<32|d.ps,uint64_t(d.n)<<32|d.instances,uint64_t(d.first)<<32|unsigned(d.base),uint64_t(d.start)})
   key=(key^x)*1099511628211ull;
  row.sceneryKey=key;
  const Need* seen=nullptr;
  if(const auto it=sizes.find(key);it!=sizes.end())seen=&it->second;
  else if(const auto old=olderSizes.find(key);old!=olderSizes.end())seen=&old->second;
  row.known=seen!=nullptr;row.probe=false;
  if(!seen||seen->size<=most){
   const unsigned want=seen?(std::min)(seen->size+seen->size/4+3*64,most):first;
   row.capacity=(std::min)(row.n,want/3*3);
   if(row.capacity+probeSpace<=room)return true;
   if(seen&&!movedView(seen->view,viewOf(d.cam)))return false;
  }else if(!movedView(seen->view,viewOf(d.cam)))return false;
  row.probe=true;
  row.capacity=(std::min)(row.n,probeSlot);
  return row.capacity<=room;
 }
 // Renderer lock held. Touches no context and creates nothing.
 Status reserve(const Draw& d,Row& row,const Type& type,Budget& used,const Plan& plan,Discarded& releaseAfter,unsigned*& spent,bool placementOnly=false,bool later=false) {
  if(!d.n||!d.instances||d.n%3)return Status::Topology;
  if(motion&&row.n<poseFloor.size)return Status::Limited;
  if(ts4emit::screen(d.vs,d.ps)&&(d.n!=6||d.instances!=1))return Status::Unsupported;
  row.capacity=row.n;
  row.output=row.n;
  const bool masked=type.kind==Kind::Masked;
  const bool leaf=type.kind==Kind::Leaf||masked;
  const auto variant=leafProgram(type,row.cut,d.ps);
  if(variant>=leafVariantCount)return masked?Status::MaskedMiss:Status::LeafMiss;
  if(masked){
   if(!variant||row.n>maskedMaxVertices+3*1024-used.masked)return Status::MaskedMiss;
   row.compact=true;
  }else if(leaf){
   if(!variant)return Status::LeafMiss;
   row.compact=true;
   if(row.n>3*180000)return Status::LeafBudget;
   if(!row.cut)row.capacity=(std::min)(row.n,leafCapacity(d.ps,variant));
   // An autumn street has over a hundred plants. Full space for every one of
   // them pushes the last ones out of the leaf budget.
   else if(!place(row,d,leafGenericFirst,leafGenericVertices,leafMaxVertices-used.leaves))return Status::LeafBudget;
  }else if(row.scenery){
   if(row.n>3*400000)return Status::Limited;
   row.compact=true;
   if(!place(row,d,sceneryDraw,sceneryMost,sceneryVertices-used.scenery))return Status::Limited;
  }else if(compactTree(d.vs,row.n)) {
   if(row.n>3*200000||used.trees+3*4096>treeVertices)return Status::Limited;
   row.compact=true;
   row.capacity=3*4096;
  }
  if(type.kind==Kind::Cutout&&row.n>3*2048)return Status::AlphaMiss;
  if(row.mesh&&!placementOnly){
   if(row.compact)row.mesh=0;
   else if(tooFar(row.mesh,d.cam))return Status::Distant;
  }
  bool spill=false;
  if(row.terrainDetail){
   if(row.capacity>detailVertices-used.detail)return Status::Limited;
  }else if(!row.compact){
    const auto cap=motion?poseRecord:maxVertices+alternateVertices;
   // Counters and floors have their own space. The furniture of a crowded lot
   // recorded before them would otherwise leave no receiver at all.
   const bool core=!motion&&primary(type.kind);
   if(core&&row.capacity>maxVertices-used.core)return Status::Overflow;
   const bool overflow=!core&&row.capacity>cap-used.solid;
   if(overflow||(!motion&&!primary(type.kind)&&used.solid+row.capacity>cap-3*2048)){
    // Some lots submit the whole street and house in ONE list. Give late
    // walls and furniture a separate bounded chance to reach selection.
    // Neither the solid cap nor its reserved 2048 receivers are consumed.
    spill=!motion&&!placementOnly&&row.capacity<=3*16384-used.lateLocal&&
       (type.kind==Kind::Wall||type.kind==Kind::Cutout||(type.kind==Kind::Static&&type.tex==3));
    if(!spill)return overflow?Status::Overflow:Status::Limited;
   }
  }
  if(later){
   // Spends the same allowance as its recording will, and nothing else.
   if(type.kind==Kind::Leaf){
    sizeLeaf(row,d.cam);
    if(used.leaves+row.capacity>leafMaxVertices)return Status::LeafBudget;
   }
   spent=row.terrainDetail?&used.detail:masked?&used.masked:leaf?&used.leaves:row.scenery?&used.scenery:
         row.compact?&used.trees:spill?&used.lateLocal:&used.solid;
   *spent+=row.capacity;
   return Status::Later;
  }
  if(plan.state!=Status::Recorded)return plan.state;
  if(!device)device=plan.dev;
  if(plan.dev.Get()!=device.Get())return Status::Unsupported;
  row.stride=plan.stride;
  if(type.kind==Kind::Cutout&&!placementOnly) {
   row.alpha=std::make_shared<ts4alpha::Capture>();
  }
  if(type.kind==Kind::Leaf){
   sizeLeaf(row,d.cam);
   if(used.leaves+row.capacity>leafMaxVertices)return Status::LeafBudget;
  }
  const auto pressure=counters.leafPressure;
  const bool local=!placementOnly&&(type.kind==Kind::Wall||type.kind==Kind::Cutout||masked||
       type.kind==Kind::Glass||(type.kind==Kind::Static&&type.tex==3));
  auto slot=acquire(nullptr,row.capacity*row.stride,!placementOnly&&primary(type.kind),type.kind==Kind::Leaf,local,spill,&releaseAfter);
  if(!slot){row.pressed=true;return pressure!=counters.leafPressure?Status::LeafBudget:Status::Allocation;}
  spent=row.terrainDetail?&used.detail:masked?&used.masked:leaf?&used.leaves:row.scenery?&used.scenery:
        row.compact?&used.trees:spill?&used.lateLocal:!motion&&primary(type.kind)?&used.core:&used.solid;
  *spent+=row.capacity;
  if(!row.terrainDetail&&!row.compact)reserved+=row.capacity;
  row.so=std::move(slot);
  // The optional replay never replaces the game's draw or the original SO.
  if(type.kind==Kind::Wall&&plan.wallVS&&plan.wallSO)
   row.pressed=!(row.pair=acquire(nullptr,row.n*wallStride,false,false,false,false,&releaseAfter));
  if(opt.radiance&&(type.kind==Kind::Floor||type.kind==Kind::Wall))
  {
   const auto refused=counters.color.allocFail;
   materials.reserve(d,row.material,counters.color,&releaseAfter);
   row.pressed|=refused!=counters.color.allocFail;
  }
  return Status::Recorded;
 }
 struct Drawn {Status status=Status::Recorded;bool pair=true;};
 // No lock held. The row is a copy, its slots belong to this recorder.
 Drawn draw(ID3D11DeviceContext* ctx,const Draw& d,const Row& row,const Type& type,const Plan& plan,const Spots* spots=nullptr) {
  auto* dev=plan.dev.Get();
  const bool masked=type.kind==Kind::Masked;
  const bool leaf=type.kind==Kind::Leaf||masked;
  if(!fill(dev,*row.so))return {Status::Allocation};
  if(row.alpha&&!row.alpha->record(ctx))return {Status::AlphaMiss};
  LeafBindings bindings;
  ts4cutout::Bindings openings;
  if(row.cut){
   if(!openings.bind(ctx,*row.cut,plan.recipe.Get()))return {leaf?Status::LeafMiss:Status::HoledMiss};
  }else if(leaf&&!bindings.bind(ctx,leafProgram(type,nullptr,d.ps)))return {masked?Status::MaskedMiss:Status::LeafMiss};
  auto replay=[&](ID3D11GeometryShader* gsSO,Slot& out) {
   UINT offset=0;
   ctx->GSSetShader(gsSO,nullptr,0);
   ctx->SOSetTargets(1,out.buffer.GetAddressOf(),&offset);
   ctx->Begin(out.query.Get());
   if(d.indexed){
    if(d.instances==1&&!d.start)ctx->DrawIndexed(d.n,d.first,d.base);
    else ctx->DrawIndexedInstanced(d.n,d.instances,d.first,d.base,d.start);
   } else if(d.instances==1&&!d.start)ctx->Draw(d.n,d.first);
   else ctx->DrawInstanced(d.n,d.instances,d.first,d.start);
   if(spots)for(unsigned i=0;i<spots->count;++i){
    if(d.indexed){
     if(!d.start)ctx->DrawIndexed(3,spots->first[i],d.base);
     else ctx->DrawIndexedInstanced(3,1,spots->first[i],d.base,d.start);
    }else if(!d.start)ctx->Draw(3,spots->first[i]);
    else ctx->DrawInstanced(3,1,spots->first[i],d.start);
   }
   ctx->End(out.query.Get());
   ctx->SOSetTargets(0,nullptr,nullptr);
   ctx->GSSetShader(nullptr,nullptr,0);
  };
  replay(plan.so.Get(),*row.so);
  Drawn done;
  if(row.pair){
   done.pair=fill(dev,*row.pair);
   if(done.pair){
    ctx->VSSetShader(plan.wallVS.Get(),nullptr,0);
    replay(plan.wallSO.Get(),*row.pair);
    ctx->VSSetShader(plan.vs.Get(),nullptr,0);
   }
  }
  if(row.material.target)materials.record(ctx,dev,programs,d,row.material);
  return done;
 }
 bool ensureStage(Stage& reusable,unsigned bytes) {
  if(!device)return false;
  if(bytes>reusable.bytes) {
   D3D11_BUFFER_DESC b{};
    // The size of a crowd changes with every level of detail.
    b.ByteWidth=aligned(motion?bytes+bytes/4:bytes);b.Usage=D3D11_USAGE_STAGING;b.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
   ComPtr<ID3D11Buffer> buf;
   if(FAILED(device->CreateBuffer(&b,nullptr,&buf)))return false;
   if(reusable.buf)discard(std::move(reusable.buf));
   reusable.buf=buf;reusable.bytes=b.ByteWidth;
  }
  if(!reusable.query){
   const D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
   if(FAILED(device->CreateQuery(&q,&reusable.query)))return false;
  }
  return true;
 }
 static void count(Status status,Stats& s) {
  switch(status) {
   case Status::Recorded:++s.submitted;break;
   case Status::Overflow:++s.overflow;break;
   case Status::Limited:++s.limited;break;
   case Status::AlphaMiss:++s.alphaMiss;break;
   case Status::LeafMiss:++s.leafMiss;break;
   case Status::LeafBudget:++s.leafBudget;break;
   case Status::MaskedMiss:++s.maskedMiss;break;
   case Status::HoledMiss:++s.holedMiss;break;
   case Status::Shader:++s.missingVS;break;
   case Status::Creation:++s.failedSO;break;
   case Status::Allocation:++s.alloc;break;
   case Status::Topology:++s.topology;break;
   case Status::Unsupported:++s.unsupported;break;
   case Status::Reflected:++s.otherCamera;break;
   case Status::Distant:++s.distant;break;
   case Status::Metadata:case Status::Later:++s.skipped;break;
  }
 }
 static bool primary(Kind k) {return k==Kind::Counter||k==Kind::Floor;}
 // TS4 reuses the same b2 from concurrent deferred recorders. Its last CPU
 // write is NOT authoritative for a particular draw. Reconcile with the
 // executed-list vote and the two independent positions in stream output.
 static bool accepts(const Row& row,const Main& main){
  return sameCamera(row.cam,main.cam) ||
      (row.cb2&&row.cb2==main.cb2&&classify(row.vs,row.ps).tex>=0);
 }
 static bool sharedSurface(const Snapshot& a,const Snapshot& b){
  auto same=[](const auto& x,const auto& y) {
   if(x.empty()||x.size()!=y.size())return false;
   if(!std::memcmp(x.data(),y.data(),x.size()*sizeof(float)))return true;
   for(size_t i=0;i<x.size();++i)if(!(std::abs(x[i]-y[i])<=.0002f))return false;
   return true;
  };
  return same(a.floors,b.floors)||same(a.counters,b.counters)||
         same(a.ground,b.ground)||same(a.roads,b.roads);
 }
 // Without counters both groups may have grown or shrunk. Then at least half
 // of the smaller floor must exist in the other packet at the same place.
 static bool sharedFloor(const Snapshot& a,const Snapshot& b){
  const auto& few=a.floors.size()<b.floors.size()?a.floors:b.floors;
  const auto& many=a.floors.size()<b.floors.size()?b.floors:a.floors;
  const size_t n=few.size()/9,m=many.size()/9;
  if(!a.counters.empty()||!b.counters.empty()||n<2||n*m>1000000)return false;
  size_t found=0;
  for(size_t i=0;i<n;++i)for(size_t j=0;j<m;++j){
   size_t k=0;
   while(k<9&&std::abs(few[9*i+k]-many[9*j+k])<=.0005f)++k;
   if(k==9){++found;break;}
  }
  return 2*found>=n;
 }
 // A moving camera does not invalidate world coordinates. Allow a short
 // retry only for a continuous pan with tightly bounded cumulative travel.
 static bool shortTravel(const Camera& from,const Camera& to){
  float drift=0,turn=0;
  for(unsigned i=0;i<3;++i){
   const float d=from[i]-to[i],w=from[i+32]-to[i+32];
   drift+=d*d;turn+=w*w;
  }
  return drift<=.75f*.75f&&turn<=.16f*.16f&&std::abs(from[1]-to[1])<=.2f;
 }
 // An in-flight full readback can straddle a visibility/LOD change. Keep
 // its fresh world-space geometry but do not guess which of two identical
 // draw shapes survived. Remove only the ambiguous shape cohorts, including
 // all of their duplicates, and reconcile the signature and block offsets.
 // previous is the current executed ballot at each static poll/queue.
 bool restrictFurniture(Snapshot& s,Signature& sig)const{
  using Shape=std::array<unsigned,3>;
  auto shape=[](unsigned vs,unsigned ps,unsigned n){
   return Shape{ts4dxr::cleanVertex(vs,ps),ts4dxr::cleanProgram(vs,ps),n};
  };
  std::map<Shape,int> excess;
  for(const auto& block:s.counterBlocks)++excess[shape(block.vs,block.ps,block.count*3)];
  for(const auto& row:submitted)
   if(row.kind==Kind::Counter&&row.z==previous.z&&accepts(row,previous))
    --excess[shape(row.vs,row.ps,row.n)];
  // The game leaves out a cabinet in plain view every other frame, with a
  // resting camera as well. Fewer draws of a shape than in the read therefore
  // never take anything out of the ray scene. All of them stay in it until the
  // next read, which follows at once, and only the memory of resting objects
  // gives one up. The ballot is reconciled all the same.
  unsigned blocks=0,triangles=0;
  for(auto block:s.counterBlocks){
   const unsigned n=block.count*3;
   const auto id=shape(block.vs,block.ps,n);
   if(excess[id]>0){
    {
     const auto first=s.counters.begin()+ptrdiff_t(size_t(block.first)*9);
     s.kept.counters.insert(s.kept.counters.end(),first,first+ptrdiff_t(size_t(block.count)*9));
    }
    Row row{};row.kind=Kind::Counter;row.vs=block.vs;row.ps=block.ps;row.n=n;
    Signature removed{};removed.add(row);
    sig.counters-=removed.counters;sig.counterHash-=removed.counterHash;
    sig.hash-=removed.hash;--sig.draws;
    continue;
   }
   if(triangles!=block.first)std::memmove(s.counters.data()+size_t(triangles)*9,
       s.counters.data()+size_t(block.first)*9,size_t(block.count)*9*sizeof(float));
   block.first=triangles;triangles+=block.count;
   s.counterBlocks[blocks++]=block;
  }
  if(blocks==s.counterBlocks.size())return false;
  s.counters.resize(size_t(triangles)*9);s.counterBlocks.resize(blocks);
  return true;
 }
 void trimFurniture(){
  if(trimmed||!result||!result->valid||result->counters.empty())return;
  if(result->floors.empty()&&result->walls.empty()&&result->statics.empty()&&
     result->roads.empty()&&result->ground.empty())return;
  auto safe=std::make_shared<Snapshot>(*result);
  if(!restrictFurniture(*safe,readySignature))return;
  safe->version=++version;
  result=anchor=std::move(safe);trimmed=true;++counters.trimmed;
 }
 void publish(std::shared_ptr<Snapshot> snap,const Rows& captured={},const Decode* work=nullptr,bool confirmed=false) {
  bool restricted=false;
  if(snap->valid&&!motion&&!confirmed&&!queuedSignature.sameCounters(observedSignature)){
   restricted=restrictFurniture(*snap,queuedSignature);
   if(restricted&&snap->counters.empty()&&
      snap->statics.empty()&&snap->walls.empty()&&snap->ground.empty()&&snap->roads.empty())
    snap->valid=false;
  }
  if(snap->valid){
   if(!motion){
    if(badBatches)++counters.retryRecovered;
    if(queuedEarly||restricted){
     if(queuedEarly)++counters.earlyReady;
     // Signature agreement only buys time to acquire a complete replacement,
     // never authorizes retaining old triangles in it. Recheck a real group
     // of world-space positions before carrying the scene generation across.
     if(result&&result->valid&&!sharedSurface(*snap,*result)&&!sharedFloor(*snap,*result)){
      boundary("world-change");snap->epoch=epoch;++counters.newLot;
      snap->kept={};memory=std::make_shared<Memory>();
      leaves.clear();nextLeaves.clear();staticMeshes.clear();
      alphaRegions.clear();
     }
     signature=queuedSignature;
    }
    // The memory follows the reads which are shown, in their order.
    if(work&&work->remembered&&work->memory==memory){
     memory=work->remembered;
     // Something is missing without proof. A resting view must not wait for
     // its long interval to find out.
     if(snap->stats.keptDoubt)due=(std::min)(due,snap->frame+(opt.period+1)/2);
    }
    if(restricted){++counters.trimmed;placed.clear();armed=true;due=0;}
    editFrames=0;trimmed=restricted;queuedEarly=false;
    readySignature=queuedSignature;
    rememberLeaves(captured);
   }
   ++counters.ready;badBatches=noCacheFailures=0;
   // Compare to the last published version, not a series of drifting deltas.
   // The worker already compared with the same published packet.
   const bool known=work&&work->compared&&work->reference==anchor&&!restricted;
   const bool changed=!anchor||!(known?work->same:equivalent(*snap,*anchor));
   if(changed){
    ++version;
    anchor=snap;
   }
  } else {
   ++counters.failed;
   // A bad asynchronous packet must not replace a younger valid pose.
   // The age limit and scene reset below remain authoritative.
   if(motion){
    if(result&&result->valid)++counters.heldBatch;
    return;
   }
   // A bad packet never buys another full interval. Retry immediately
   // without advancing the source frame, even if the old sample was lost.
   ++badBatches;
   counters.retryPeak=(std::max)(counters.retryPeak,uint64_t(badBatches));
   armed=true;due=0;
   if(retrySafe&&result&&result->valid) {
    ++counters.heldBatch;
    if(badBatches>2)++counters.retryHeld;
    return;
   }
   if(result&&result->valid)++counters.retryLost;
   // Unsupported scenes must not run a full optional capture every frame.
   // Retained good snapshots do not spend this budget. Retry the first
   // two uncached failures immediately, then once every eight frames.
   if(++noCacheFailures>=3){
    ++counters.slowRetries;armed=false;
    due=(std::max)(last+1,snap->frame)+7;
   }
   anchor.reset();
   snap->counters.clear();snap->floors.clear();snap->walls.clear();
   snap->statics.clear();snap->emissive.clear();snap->lit.clear();snap->slabs.clear();snap->ground.clear();snap->roads.clear();snap->foliage.clear();
   snap->dynamics.clear();snap->glass.clear();snap->glassBlocks.clear();
   snap->floorRGB.clear();snap->wallRGB.clear();
   snap->counterBlocks.clear();snap->wallBlocks.clear();snap->floorBlocks.clear();
   snap->wallA.clear();snap->wallB.clear();snap->wallMix.clear();snap->wallKnown.clear();snap->wallChoice.clear();
   snap->hasFloor=false;snap->floorY=0;
   snap->kept={};
  }
  snap->version=version;
  result=std::move(snap);
 }
 void releaseEvicted(){
  if(!retiring)return;
  retiring=false;
  std::erase_if(pool,[&](const auto& slot){
   if(!slot->evicted)return false;
   if(slot.use_count()!=1){retiring=true;return false;}
   if(disposal)disposal->push_back(slot);
   poolBytes-=slot->bytes;return true;
  });
 }
 void abandon(Flight& flight){
  // No wait at a scene boundary. Retire both the event and the SO queries
  // instead of letting the pool hand them to another scene while in flight.
  if(!flight.batch.out)return;
  for(auto& row:flight.batch.rows){
   if(row.so)row.so->evicted=true;
   if(row.pair)row.pair->evicted=true;
  }
  retire(flight.batch);discard(std::move(flight.reusable));flight={};
  // The recorder may still pin this resource across a scene cut. Preserve
  // that ownership in the budget until its final release callback arrives.
  retiring=true;releaseEvicted();
 }
 void boundary(const char* reason){
  ++epoch;
  counters.boundaries[epoch%counters.boundaries.size()]={epoch,counters.latestFrame,reason};
 }
 void expire(const char* reason,bool eraseLists=false) {
  stopParts();
  outdoorMode=0;outdoorRefresh=0;
  if(inScene||eraseLists)boundary(reason);
  for(auto& flight:flights)if(flight.batch.out){
   if(motion)++counters.poseAborted;
   abandon(flight);
  }
  counters.poseFlying=0;nextFlight=0;
  result.reset();anchor.reset();previous={};signature={};due=0;attempt=0;
  readySignature={};queuedSignature={};retrySafe=false;
  editFrames=counterWait=counterRun=0;trimmed=queuedEarly=false;
  placementPlan={};placed.clear();probed.clear();movers.clear();probedOn=0;placementDue=0;placementDraws=probeReserved=0;measuring=placementMiss=positionEdit=allCounters=false;
  if(motion)crowd.reset();
  armed=opt.enabled;inScene=false;stationary=false;
  leaves.clear();nextLeaves.clear();leafSizes.clear();leafOrder=0;staticMeshes.clear();distant.clear();
  memory=std::make_shared<Memory>();between.clear();
  if(!motion)alphaRegions.clear();
  partialFrames=badBatches=stableFrames=noCacheFailures=0;candidate={};
  if(eraseLists||motion)clearRecords(true);
  if(eraseLists){
   forget(submitted);overflow=false;direct={};reserved=0;
   releaseEvicted();
   if(poolBytes>maxPoolBytes)trimPool(maxPoolBytes);
   lastPressure=0;
  }
 }
 void queue(ID3D11DeviceContext* ctx,const Main& main,uint64_t frame,Flight& flight,
            const Signature* early=nullptr) {
  auto& batch=flight.batch;
  auto& reusable=flight.reusable;
  auto snap=motion?PoseStore::snapshot(poses):std::make_shared<Snapshot>();
  snap->seconds=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  snap->camera=main.cam;snap->frame=frame;snap->epoch=motion?parentEpoch:epoch;snap->idle=false;
  auto& stats=snap->stats;
  stats.attempts=++attempt;stats.reservedBytes=poolBytes;
  Rows chosen;
  // Pool growth never changes the single staging read limit of 16 MiB.
  // Non-winning command lists do not spend the winning view's quotas.
  const unsigned maxRead=motion?poseVertices*36:maxPoolBytes/2;
  uint64_t coreBytes=0;
  unsigned coreVertices=0,solid=0,leaf=0,masked=0,tree=0;
  // The near furniture pass may occur *after* roads and distant scenery.
  // If the whole local set fits alongside the floor and cabinet receivers,
  // reserve its space before selecting optional draws. No reordering, stale
  // primitives or spending the capacity reserved for mandatory receivers.
  const auto localRow=[](const Row& row){
   return !row.compact&&(row.kind==Kind::Wall||
        (row.kind==Kind::Static&&classify(row.vs,row.ps).tex==3)||row.kind==Kind::Cutout);
  };
  const auto trimRow=[](const Row& row){
   if(row.compact||row.kind!=Kind::Static)return false;
   const auto tex=classify(row.vs,row.ps).tex;
   return tex==6||tex==7;
  };
  unsigned localVertices=0,trimVertices=0;
  uint64_t localBytes=0,trimBytes=0;
  if(!motion)for(const auto& row:submitted){
   if(!row.so||row.z!=main.z||!accepts(row,main))continue;
   if(primary(row.kind)){
    coreBytes+=row.capacity*row.stride;coreVertices+=row.capacity;
   }else if(localRow(row)){
    localBytes+=row.capacity*row.stride;localVertices+=row.capacity;
   }else if(trimRow(row)){
    trimBytes+=row.capacity*row.stride;trimVertices+=row.capacity;
   }
  }
  const bool reserveLocal=localVertices&&coreVertices+localVertices<=maxVertices&&coreBytes+localBytes<=maxRead;
  if(reserveLocal){coreVertices+=localVertices;coreBytes+=localBytes;}
  // Floor edges, foundation and near architecture may arrive after the
  // terrain. Protect this tier only if the previous tiers still fit.
  const bool reserveTrim=trimVertices&&(!localVertices||reserveLocal)&&
      coreVertices+trimVertices<=maxVertices&&coreBytes+trimBytes<=maxRead;
  if(reserveTrim){coreVertices+=trimVertices;coreBytes+=trimBytes;}
  const Row* missingCore=nullptr;
  const char* cause=nullptr;
  for(const auto& row:submitted) {
   ++stats.draws;
   if(row.z!=main.z){++stats.otherDepth;continue;}
   if(!accepts(row,main)){++stats.otherCamera;continue;}
   ++stats.selected;
   if((row.terrainDetail||row.scenery)&&row.status==Status::Metadata)continue;
   count(row.status,stats);
   if(row.status==Status::Limited)stats.limitedTriangles+=row.n/3;
   if(row.status==Status::Distant){stats.distantTriangles+=row.n/3;continue;}
   if(row.terrainDetail){
    if(!row.so)counters.detailDropped+=row.n/3;
    continue;
   }
   if(row.scenery){
    if(!row.so&&row.status!=Status::Reflected)counters.sceneryDropped+=row.n/3;
    continue;
   }
   if(!row.so) {
    // A receiver without space loses its own rays. Everything else stays.
    if(!motion&&primary(row.kind)&&row.status==Status::Overflow){++counters.coreDropped;continue;}
    if(primary(row.kind)&&row.status!=Status::Reflected&&!missingCore){
     missingCore=&row;
     switch(row.status){
      case Status::Overflow:cause="receiver-limit";break;
      case Status::Allocation:cause="receiver-pool";break;
      case Status::Metadata:cause="receiver-partial";break;
      case Status::Shader:cause="receiver-vs";break;
      case Status::Creation:cause="receiver-so";break;
      case Status::Topology:cause="receiver-topology";break;
      default:cause="receiver-state";break;
     }
    }
    continue;
   }
   if(primary(row.kind)||(reserveLocal&&localRow(row))||(reserveTrim&&trimRow(row))){
    coreBytes-=row.capacity*row.stride;coreVertices-=row.capacity;
   }
   if(!motion){
    if(row.kind==Kind::Leaf){
     if(leaf+row.capacity>leafMaxVertices){++stats.leafBudget;continue;}
     leaf+=row.capacity;
    }else if(row.kind==Kind::Masked){
     if(masked+row.capacity>maskedMaxVertices){++stats.maskedMiss;continue;}
     masked+=row.capacity;
    }else if(row.compact){
     if(tree+row.capacity>treeVertices){
      ++stats.limited;stats.limitedTriangles+=row.n/3;continue;
     }
     tree+=row.capacity;
    }else if(solid+row.capacity+coreVertices>maxVertices){
     ++stats.limited;stats.limitedTriangles+=row.n/3;
     if(primary(row.kind))++counters.coreDropped;
     continue;
    }else solid+=row.capacity;
   }
   if(row.capacity*row.stride+stats.readBytes+coreBytes>maxRead) {
    ++stats.overflow;
    if(motion&&primary(row.kind)&&!missingCore){missingCore=&row;cause="read-limit";}
    else if(primary(row.kind))++counters.coreDropped;
    continue;
   }
   chosen.push_back(row);
   chosen.back().draw=stats.draws;
   chosen.back().offset=stats.readBytes;
   stats.readBytes+=row.capacity*row.stride;
   if(row.kind==Kind::Masked){++stats.maskedRecord;stats.maskedInput+=row.n/3;}
   else if(row.kind==Kind::Leaf){++stats.leafRecord;stats.leafInput+=row.n/3;}
   else if(row.compact)stats.treeInput+=row.n/3;
   if(row.kind==Kind::Cutout){++stats.alphaRecord;stats.alphaInput+=row.n/3;}
  }
  if(stats.skipped&&attempt<4) {
   ++counters.warmup;
   // Present can interrupt deferred recording. Wait for a complete submission.
   armed=true;return;
  }
  armed=false;attempt=0;
  due=frame+cadence()-1;
  for(auto& row:chosen)if(row.pair){
   if(stats.readBytes+row.n*wallStride>maxRead) {row.pair.reset();continue;}
   row.pairOffset=stats.readBytes;
   stats.readBytes+=row.n*wallStride;
  }
  if(!motion){
   unsigned draw=0,detail=0,scenery=0;
   for(const auto& row:submitted){
    ++draw;
    if(!(row.terrainDetail||row.scenery)||!row.so||row.z!=main.z||!accepts(row,main))continue;
    const unsigned bytes=row.capacity*row.stride;
    if(row.capacity>(row.scenery?sceneryVertices-scenery:detailVertices-detail)||bytes>maxRead-stats.readBytes){
     ++stats.limited;stats.limitedTriangles+=row.n/3;
     (row.scenery?counters.sceneryDropped:counters.detailDropped)+=row.n/3;
     continue;
    }
    chosen.push_back(row);
    chosen.back().draw=draw;chosen.back().offset=stats.readBytes;
    stats.readBytes+=bytes;
    if(row.scenery){scenery+=row.capacity;counters.sceneryQueued+=row.n/3;}
    else{detail+=row.capacity;counters.detailQueued+=row.n/3;}
   }
  }
  if(!motion){
   // What the game drew and this read does not hold. It is no evidence that
   // the object is gone.
   std::vector<bool> read(submitted.size()+1);
   for(const auto& row:chosen)read[row.draw]=true;
   unsigned draw=0;
   for(const auto& row:submitted)
    if(!read[++draw]&&Memory::keeps(row.kind)&&row.status!=Status::Reflected&&row.status!=Status::Distant&&row.z==main.z&&accepts(row,main))
     snap->missed.push_back({unsigned(row.kind),row.vs,row.ps,row.n,row.instances});
   for(auto& b:between){
    for(unsigned i=b.now;i<b.most;++i)snap->missed.push_back({unsigned(b.kind),b.vs,b.ps,b.n,b.instances,true});
    b.most=b.now;
   }
   snap->missedAll=stats.skipped||counters.rowsDropped!=droppedBefore;
   droppedBefore=counters.rowsDropped;
  }
  if(chosen.empty()||missingCore||overflow||!ensureStage(reusable,stats.readBytes)) {
   if(!chosen.empty()&&!missingCore&&!overflow)++stats.alloc;
   if(overflow)++stats.overflow;
   auto& err=counters.captureFailure;
   err={cause?cause:chosen.empty()?"no-rows":overflow?"rows-limit":"stage",frame,err.count+1,
        missingCore?missingCore->vs:0,missingCore?missingCore->ps:0,missingCore?missingCore->n:0,
        unsigned(pool.size()),poolBytes,reserved,stats};
   publish(std::move(snap));
   return;
  }
  batch.unread.clear();
  if(!motion&&opt.within>0){
   std::vector<bool> read(submitted.size()+1);
   for(const auto& row:chosen)read[row.draw]=true;
   unsigned draw=0;
   for(const auto& row:submitted)
    if(!read[++draw]&&row.mesh&&row.status!=Status::Distant&&row.status!=Status::Reflected&&row.z==main.z&&accepts(row,main))
     batch.unread.push_back(row.mesh);
  }
  batch.out=std::move(snap);
  if(!motion){
   queuedEarly=early!=nullptr;
   counterWait=0;
   queuedSignature=early?*early:observedSignature;
   if(early)++counters.earlyQueued;
  }
  flight.generation=epoch;flight.expired=false;
  ++counters.queue;
  if(stationary)++counters.stillQueued;
  batch.staging=reusable.buf;batch.ready=reusable.query;batch.rows=std::move(chosen);
  if(!motion)++readTicket;
  for(auto& row:batch.rows) {
   if(!motion){
    row.so->watch=readTicket;row.so->frozen=false;
    if(row.pair){row.pair->watch=readTicket;row.pair->frozen=false;}
   }
   const D3D11_BOX src{0,0,0,row.capacity*row.stride,1,1};
   ctx->CopySubresourceRegion(batch.staging.Get(),0,row.offset,0,0,row.so->buffer.Get(),0,&src);
   if(row.pair){
    const D3D11_BOX src2{0,0,0,row.n*wallStride,1,1};
    ctx->CopySubresourceRegion(batch.staging.Get(),0,row.pairOffset,0,0,row.pair->buffer.Get(),0,&src2);
   }
  }
  if(opt.radiance&&!motion)
  {auto page=reusable.colors.texture;
   materials.copy(ctx,device.Get(),batch.rows,reusable.colors,batch.colors,readTicket,batch.out->stats,counters.color);
   if(page!=reusable.colors.texture)discard(std::move(page));}
  ctx->End(batch.ready.Get());
 }
 // ReShade reports execution before ExecuteCommandList, after recording.
 // A second execution overwrites the SO query (also the parallel wall
 // query), not the bytes already copied to the batch staging buffer.
 // Preserve a completed original count only while its ticket is current.
 // An unready result or separately mutable alpha texture is not evidence.
 void beforeReplay(const Rows& rows,ID3D11DeviceContext* ctx){
  auto& batch=flights[0].batch;
  auto& pulse=flights[1].batch;
  if(!motion&&pulse.out)for(const auto& row:rows)
   if(row.placement&&row.placement->submittedOn==pulse.out->frame){pulse.unpaired=true;break;}
  if(!motion&&parts.on)for(const auto& row:rows)
   if(row.so&&row.so->part==parts.ticket){parts.broken=true;break;}
  if(motion||!batch.out||batch.unpaired)return;
  auto save=[&](Slot& slot,bool pair)->bool{
   if(slot.watch!=readTicket||slot.frozen)return true;
   if(!ctx||ctx->GetData(slot.query.Get(),&slot.previous,sizeof(slot.previous),
                         D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)return false;
   slot.frozen=true;
   if(pair)++counters.replayedPairs;
   else ++counters.replayedSlots;
   return true;
  };
  for(const auto& row:rows)if(row.so&&row.so->watch==readTicket){
   if(row.material.target&&row.material.target->ticket==readTicket){
    row.material.target->repeated=true;++counters.color.overlap;
   }
   if(row.kind==Kind::Cutout||!save(*row.so,false)||(row.pair&&!save(*row.pair,true))){
    ++counters.replayUnsafe;batch.unpaired=true;return;
   }
  }
 }
 // Without a visible packet every Present counts, so Present decodes the
 // first one itself.
 bool workerDecodes()const{
  return !motion&&result&&result->valid;
 }
 void poll(ID3D11DeviceContext* ctx,uint64_t frame,Flight& flight) {
  auto& batch=flight.batch;
  auto failBatch=[&]{
   ++counters.readError;
   auto snap=batch.out;
   ++snap->stats.failedQuery;
   abandon(flight);
   publish(std::move(snap));
  };
  if(!batch.out||batch.out->frame>=frame)return;
  auto& stats=batch.out->stats;
  stats.age=static_cast<uint32_t>(frame-batch.out->frame);
  if(stats.age>maxWaitFrames){++counters.deadline;failBatch();return;}
  if(batch.job&&batch.copying){
   if(queuedSignature.sameCounters(observedSignature))batch.confirmedOn=frame;
   ++stats.waits;
   const auto hr=copyDecode(ctx,flight,frame);
   if(FAILED(hr)&&hr!=DXGI_ERROR_WAS_STILL_DRAWING)failBatch();
   return;
  }
  if(batch.job){
   // Never started within two Presents: decode the private copy here.
   auto& job=*batch.job;
   if(!job.done()&&frame-batch.jobFrame>=2&&job.claim()){++counters.decodeInline;job.execute();}
   if(queuedSignature.sameCounters(observedSignature))batch.confirmedOn=frame;
   if(!job.done()){++stats.waits;++counters.decodeWaits;return;}
  }
  // The ballot decides when a packet is published. A worker starts before
  // that, and both checks below use the ballot of the publishing Present.
  const bool background=!batch.job&&workerDecodes();
  // Four contradicting ballots in a row are an edit, not a raster phase.
  // An older agreement must not bring a removed object back.
  const bool confirmed=batch.confirmedOn&&frame-batch.confirmedOn<4;
  const bool settled=background||confirmed;
  // A completed copy may land on the opposite raster-jitter phase. Give
  // the executed ballot at most three presents to confirm which geometry
  // is present. No CPU/GPU wait, no age extension and no resurrected mesh.
  // This avoids repeatedly deleting both equal-sized sections on phase lock.
  if(!settled&&!motion&&retrySafe&&counterRun<4&&counterWait<3&&stats.age<maxWaitFrames&&
     queuedSignature.counters>=observedSignature.counters&&
     !queuedSignature.sameCounters(observedSignature)){
   ++counterWait;++counters.counterWaits;return;
  }
  if(!batch.job){
   BOOL done=FALSE;
   const HRESULT ready=ctx->GetData(batch.ready.Get(),&done,sizeof(done),D3D11_ASYNC_GETDATA_DONOTFLUSH);
   if(FAILED(ready)){failBatch();return;}
   if(ready!=S_OK||!done){++stats.waits;return;}
  }
  // The committed smaller set is already correct if the ballot returned
  // to it while an expansion was in flight. Publishing that stale expansion
  // would either resurrect a removed object or prune both duplicates. Keep
  // the existing timestamp and sample the next present instead. A bounded
  // source age prevents a recurring phase from starving normal captures.
  if(!settled&&!motion&&queuedEarly&&retrySafe&&!trimmed&&!positionEdit&&
     readySignature==observedSignature&&queuedSignature.counters>observedSignature.counters&&
     result&&frame-result->frame<=opt.period){
   retire(batch);queuedEarly=false;due=frame;++counters.earlyAborted;return;
  }
  if(batch.job){
   finishDecode(flight,confirmed);return;
  }
  if(batch.unpaired){
   ++counters.replayRejected;++stats.failedQuery;
   publish(std::move(batch.out));retire(batch);return;
  }
  auto readCount=[&](const Slot& slot,D3D11_QUERY_DATA_SO_STATISTICS& q)->HRESULT{
   if(!motion&&slot.watch==readTicket&&slot.frozen){q=slot.previous;return S_OK;}
   return ctx->GetData(slot.query.Get(),&q,sizeof(q),D3D11_ASYNC_GETDATA_DONOTFLUSH);
  };
  bool resizeMiss=false,grown=false;
  for(auto& row:batch.rows) {
   D3D11_QUERY_DATA_SO_STATISTICS q{};
   HRESULT hr=readCount(*row.so,q);
   if(hr==S_FALSE){++stats.waits;return;}
   if(row.compact){
    // A best-fit pooled slot may be larger than its reserved staging box.
    // Reject the whole packet on either limit. Never publish a partial tree.
    row.output=!FAILED(hr)&&q.NumPrimitivesWritten==q.PrimitivesStorageNeeded&&
       q.NumPrimitivesWritten<=row.capacity/3?unsigned(q.NumPrimitivesWritten)*3:UINT_MAX;
    if(shortLeaf(row))resizeMiss=true;
    if(row.sceneryKey&&!FAILED(hr)){
     const auto need=unsigned((std::min)(q.PrimitivesStorageNeeded*3,UINT64(3*400000)));
     remember(row,need,batch.out->frame);
     // It fits at the next capture. Do not wait for the stationary cadence.
     if(row.output==UINT_MAX&&!(row.probe&&row.known)&&
        need<=(row.scenery?sceneryMost:leafGenericVertices))grown=true;
     if(row.scenery){
      if(row.output==UINT_MAX)++counters.scenerySized;
      else counters.sceneryKept+=row.output/3;
     }
    }
    continue;
   }
   if(FAILED(hr)||q.NumPrimitivesWritten!=row.n/3||
      q.NumPrimitivesWritten!=q.PrimitivesStorageNeeded){
    // One unreadable prop is missing as a whole. Floors, counters and Sims
    // still reject the capture, everything else keeps the scene alive.
    ++counters.lost;counters.lostVS=row.vs;counters.lostPS=row.ps;counters.lostWant=row.n/3;
    counters.lostNeed=unsigned(q.PrimitivesStorageNeeded);counters.lostWritten=unsigned(q.NumPrimitivesWritten);
    if(FAILED(hr)||motion||(row.kind!=Kind::Static&&row.kind!=Kind::Ground&&row.kind!=Kind::Road)){failBatch();return;}
    row.output=UINT_MAX;row.pair.reset();
    continue;
   }
   if(row.pair){
    auto pairReady=readCount(*row.pair,q);
    if(pairReady!=S_OK||q.NumPrimitivesWritten!=row.n/3||
       q.NumPrimitivesWritten!=q.PrimitivesStorageNeeded)row.pair.reset();
   }
  }
  // While the camera moves, plants outgrow their space all the time.
  if(grown&&!stationary&&frame<grownOn+2*cadence())grown=false;
  // An object may change its size with every capture. After three repeats in
  // a row the scene is shown without it until the regular capture.
  if(grown&&grownRuns>=3&&frame<grownOn+cadence())grown=false;
  if(grown){
   grownRuns=frame<grownOn+cadence()?grownRuns+1:1;
   grownOn=frame;
  }
  if(resizeMiss||grown){
   // Never accept a truncated stream. On a stationary, unedited lot keep
   // the original source age and retry once at full capacity next frame.
   if(resizeMiss){++counters.leafResizeMiss;leafSizes.clear();}
   due=frame;
   if(!queuedEarly&&!positionEdit&&!trimmed&&retrySafe&&result&&result->valid&&
      leafDrift(result->camera,batch.out->camera)&&readySignature==observedSignature&&
      queuedSignature==observedSignature&&frame-result->frame<=cadence()+2){
    ++counters.leafRetry;retire(batch);return;
   }
  }
  Inverse inv;
  if(!inv.prepare(batch.out->camera)){failBatch();return;}
  D3D11_MAPPED_SUBRESOURCE m{};
  const HRESULT hr=ctx->Map(batch.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
  if(hr==DXGI_ERROR_WAS_STILL_DRAWING){++stats.waits;return;}
  if(FAILED(hr)){failBatch();return;}
  struct Unmap {
   ID3D11DeviceContext* ctx;
   ID3D11Buffer* buf;
   ~Unmap(){ctx->Unmap(buf,0);}
  } unmap{ctx,batch.staging.Get()};
  MaterialRead colors;
  if(batch.colors){
   auto readyColor=colors.open(ctx,batch.colors.Get());
   if(readyColor==DXGI_ERROR_WAS_STILL_DRAWING){++stats.waits;return;}
   if(FAILED(readyColor)){++counters.color.failedMap;counters.color.last=readyColor;}
  }
  auto& s=*batch.out;
  auto job=std::move(spareDecode);
  if(!job||job.use_count()!=1)job=std::make_shared<Decode>();
  auto& work=*job;
  work.state.store(CpuTask::Idle,std::memory_order_relaxed);
  work.garbage={std::move(work.previous),std::move(work.reference)};
  work.items.clear();work.placed.clear();work.diag={};
  work.havePlaced=work.compared=work.same=false;
  work.motion=motion;work.opt=opt;work.inv=inv;work.poses=poses;
  work.sameView=!motion&&result&&result->valid&&
       result->epoch==s.epoch&&!std::memcmp(result->camera.data(),s.camera.data(),3*sizeof(float))&&
       !std::memcmp(result->camera.data()+20,s.camera.data()+20,16*sizeof(float));
  work.memo=stats.leafRecord&&work.sameView&&leaves.frame==result->frame;
  work.cached=!motion&&opt.stationaryPeriod&&stationary;
  if(work.sameView)work.previous=result;
  if(!motion)work.reference=anchor;
  work.memory=motion?nullptr:memory;
  work.remembered.reset();
  auto& read=work.read;
  read.statics.clear();read.floorRGB.clear();read.wallRGB.clear();
  read.stats.rgbRejected=read.stats.rgbRead=read.stats.rgbInvalid=read.stats.rgbFloor=read.stats.rgbWall=0;
  work.items.reserve(batch.rows.size());
  // Everything which needs the context: opacity masks and probe colors.
  for(const auto& row:batch.rows) {
   auto& item=work.items.emplace_back();
   item.kind=row.kind;item.vs=row.vs;item.ps=row.ps;item.n=row.n;item.output=row.output;
   item.stride=row.stride;item.draw=row.draw;item.compact=row.compact;item.holed=row.scenery==holed;
   item.placementSingle=row.placementSingle;item.placementSlot=row.placementSlot;
   item.offset=row.offset;item.pair=bool(row.pair);item.pairOffset=row.pairOffset;
   item.instances=row.instances;item.mesh=row.mesh;
   item.watched=!motion&&opt.statics&&watchFurniture(classify(row.vs,row.ps),row.vs,row.ps);
   if(row.kind==Kind::Cutout){
    const unsigned budget=(std::min)(2048u,6000u-stats.alphaKept);
    if(!budget){++stats.alphaBudget;continue;}
    const auto* src=reinterpret_cast<const float*>(static_cast<const unsigned char*>(m.pData)+row.offset);
    std::vector<float> xyz(size_t(row.n)*3);
    bool ok=bool(row.alpha);
    for(unsigned i=0;i<row.n&&ok;++i)
     ok=inv.vertex(src+size_t(i)*10,true,xyz.data()+3*i,stats);
    if(!ok){++stats.alphaMiss;++stats.invalid;++counters.invalid;continue;}
    const size_t before=read.statics.size();
    if(!row.alpha->resolve(ctx,xyz.data(),src+7,row.n,10,read.statics,budget,&alphaRegions)||
       read.statics.size()<before||(read.statics.size()-before)%9||read.statics.size()-before>budget*9) {
     read.statics.resize(before);
     ++stats.alphaMiss;
     continue;
    }
    item.extra=unsigned(before/9);item.extraCount=unsigned((read.statics.size()-before)/9);
    stats.alphaKept+=item.extraCount;
    ++stats.alphaResolved;++stats.captured;stats.vertices+=row.n;
   }else if(opt.radiance&&(row.kind==Kind::Floor||row.kind==Kind::Wall)){
    auto& dst=row.kind==Kind::Floor?read.floorRGB:read.wallRGB;
    item.extra=unsigned(dst.size());item.extraCount=row.output/3;
    appendMaterial(read,row.kind,row.material,colors,row.output/3,readTicket,counters.color);
   }
  }
  stats.rgbRejected+=read.stats.rgbRejected;stats.rgbRead+=read.stats.rgbRead;stats.rgbInvalid+=read.stats.rgbInvalid;
  stats.rgbFloor+=read.stats.rgbFloor;stats.rgbWall+=read.stats.rgbWall;
  std::swap(work.leaves,leaves);std::swap(work.nextLeaves,nextLeaves);std::swap(work.meshes,staticMeshes);
  bool copy=background;
  auto length=[](const Decode::Item& row){
   return row.kind==Kind::Cutout||row.output==UINT_MAX?size_t(0):size_t(row.output)*row.stride;
  };
  const auto align=[](size_t n){return (n+15)&~size_t(15);};
  if(copy){
   size_t total=0;
   for(const auto& row:work.items)total+=align(row.watched&&row.kind==Kind::Cutout?size_t(row.n)*row.stride:length(row))+
      (row.pair?align(size_t(row.n)*wallStride):0);
   if(work.capacity<total){
    // Without memory for a copy, decode below from the pages still mapped.
    try{
     work.storage=std::make_unique_for_overwrite<unsigned char[]>(total+total/4);
     work.capacity=total+total/4;
    }catch(const std::bad_alloc&){copy=false;++counters.decodeUncopied;}
   }
  }
  work.spans.clear();
  if(copy){
   // The mapped pages belong to this call. Copy the written part of each
   // stream only, a compact stream usually fills a fraction of its slot.
   size_t at=0;
   const auto take=[&](size_t& offset,size_t n){
    if(n)work.spans.push_back({offset,at,n});
    offset=at;at+=align(n);
   };
   for(auto& row:work.items){
    take(row.offset,row.watched&&row.kind==Kind::Cutout?size_t(row.n)*row.stride:length(row));
    if(row.pair)take(row.pairOffset,size_t(row.n)*wallStride);
   }
   work.bytes=work.storage.get();
   counters.decodeBytes+=at;
  }else work.bytes=static_cast<const unsigned char*>(m.pData);
  auto header=std::make_shared<Snapshot>();
  header->camera=s.camera;header->frame=s.frame;header->epoch=s.epoch;header->idle=false;header->stats=stats;
  work.out=std::move(batch.out);
  batch.out=std::move(header);
  batch.job=job;batch.jobFrame=frame;
  batch.confirmedOn=background&&queuedSignature.sameCounters(observedSignature)?frame:0;
  ++counters.decodeJobs;
  batch.copied=0;
  // A resting view can wait for its packet a few Presents longer.
  batch.copying=background&&copy&&stationary&&opt.parts>1;
  if(copy)copySpans(batch,work,static_cast<const unsigned char*>(m.pData),batch.copying?copyShare(work):~size_t(0));
  if(batch.copying){
   if(batch.copied<work.spans.size())return;
   batch.copying=false;
  }
  if(!copy||!decoder.submit(job)){
   if(copy)++counters.decodeInline;
   job->execute();
  }
  if(background)return;
  while(!job->done())Sleep(0); // only the joined test build ever waits
  finishDecode(flight,false);
 }
 static size_t copyShare(const Decode& work){
  size_t total=0;for(const auto& one:work.spans)total+=one.size;
  return (std::max)(size_t(1)<<20,total/4+1);
 }
 void copySpans(Batch& batch,Decode& work,const unsigned char* source,size_t budget){
  const auto start=Clock::now();
  size_t done=0;
  while(batch.copied<work.spans.size()&&done<budget){
   const auto& one=work.spans[batch.copied++];
   std::memcpy(work.storage.get()+one.to,source+one.from,one.size);done+=one.size;
  }
  counters.decodeCopyUs+=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
 }
 HRESULT copyDecode(ID3D11DeviceContext* ctx,Flight& flight,uint64_t frame){
  auto& batch=flight.batch;
  auto& work=static_cast<Decode&>(*batch.job);
  D3D11_MAPPED_SUBRESOURCE m{};
  const HRESULT hr=ctx->Map(batch.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
  if(FAILED(hr))return hr;
  copySpans(batch,work,static_cast<const unsigned char*>(m.pData),copyShare(work));
  ctx->Unmap(batch.staging.Get(),0);
  ++counters.partCopies;
  if(batch.copied<work.spans.size())return S_OK;
  batch.copying=false;batch.jobFrame=frame;
  if(!decoder.submit(batch.job)){++counters.decodeInline;work.execute();}
  return S_OK;
 }
 // Present again: take the caches back and publish under the current ballot.
 void finishDecode(Flight& flight,bool confirmed){
  auto& batch=flight.batch;
  auto job=std::static_pointer_cast<Decode>(std::move(batch.job));
  auto& work=*job;
  auto snap=std::move(work.out);
  snap->stats.waits=batch.out->stats.waits;snap->stats.age=batch.out->stats.age;
  std::swap(work.leaves,leaves);std::swap(work.nextLeaves,nextLeaves);std::swap(work.meshes,staticMeshes);
  const auto& d=work.diag;
  counters.invalid+=d.invalid;
  counters.leafReuse+=d.leafReuse;counters.leafReuseTri+=d.leafReuseTri;counters.leafDecode+=d.leafDecode;
  counters.meshReuse+=d.meshReuse;counters.meshDecode+=d.meshDecode;counters.meshReuseTri+=d.meshReuseTri;
  counters.decodeUs+=work.elapsedUs;counters.decodeMaxUs=(std::max)(counters.decodeMaxUs,work.elapsedUs);
  if(work.havePlaced){
   positionEdit=false;
   allCounters=work.allCounters;
   placed.swap(work.placed);
   unsigned large=0;
   for(const auto& p:placed)large+=p.bank;
   placementPlan.publish(unsigned(placed.size()),large);
   placementDue=snap->frame+placementPeriod;
  }
  if(motion&&snap->valid){
   crowd.select(*snap,work.parts);
   counters.crowdGroups=crowd.groups;counters.crowdKept=crowd.kept;counters.crowdHidden=crowd.out;
   counters.crowdSwitches=crowd.switches;counters.crowdTrimmed=crowd.trimmed;
   if(snap->stats.overflow||snap->stats.alloc)++counters.crowdPartial;
  }
  if(!motion)learnReach(work,*snap,batch.unread);
  publish(std::move(snap),batch.rows,job.get(),confirmed);
  retire(batch);
  spareDecode=std::move(job);
 }
 // The static sampler uses flight 0 for full geometry. Flight 1 is reserved
 // here for at most 96*120 + 512*84 bytes of evidence. The motion sampler
 // is a separate instance and owns all four of its flights.
 enum class Check { Waiting,Unknown,Same,Moved };
 Check readPlacements(ID3D11DeviceContext* ctx,Batch& b,uint64_t frame){
  BOOL ready=FALSE;
  const HRESULT event=ctx->GetData(b.ready.Get(),&ready,sizeof(ready),D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if(FAILED(event)||b.unpaired)return Check::Unknown;
  if(event!=S_OK||!ready)return Check::Waiting;
  for(const auto& row:b.rows){
   D3D11_QUERY_DATA_SO_STATISTICS q{};
   const auto hr=ctx->GetData(row.so->query.Get(),&q,sizeof(q),D3D11_ASYNC_GETDATA_DONOTFLUSH);
   if(hr==S_FALSE)return Check::Waiting;
   if(hr!=S_OK||q.NumPrimitivesWritten!=row.capacity/3||q.PrimitivesStorageNeeded!=row.capacity/3)return Check::Unknown;
  }
  Inverse inv;
  if(!inv.prepare(b.out->camera))return Check::Unknown;
  D3D11_MAPPED_SUBRESOURCE m{};
  const auto hr=ctx->Map(b.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
  if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return Check::Waiting;
  if(FAILED(hr))return Check::Unknown;
  std::vector<Placement> now;
  bool readable=true;
  {
   struct Unmap {
    ID3D11DeviceContext* ctx;
    ID3D11Buffer* buf;
    ~Unmap(){ctx->Unmap(buf,0);}
   } unmap{ctx,b.staging.Get()};
   now.reserve(b.rows.size());
   for(const auto& row:b.rows){
    const auto* src=reinterpret_cast<const float*>(static_cast<const unsigned char*>(m.pData)+row.offset);
    if(!now.emplace_back().read(inv,row,src,row.capacity)){readable=false;break;}
   }
  }
  if(!readable)return Check::Unknown;
  std::array<bool,placementLimit> used{};
  std::vector<Shape> moved;
  auto note=[&](const Placement& p){
   const Shape id{p.vs,p.ps,p.n};
   if(std::find(moved.begin(),moved.end(),id)==moved.end())moved.push_back(id);
  };
  for(const auto& p:now){
   size_t i=0;
   while(i<placed.size()&&(used[i]||!p.same(placed[i])))++i;
   if(i==placed.size())note(p);
   else used[i]=true;
  }
  for(size_t i=0;i<placed.size();++i)if(!used[i])note(placed[i]);
  bool urgent=false;
  for(const auto& id:moved)urgent|=reportMove(id,now,frame);
  probed=std::move(now);probedOn=frame;
  if(moved.empty())return Check::Same;
  if(!urgent){++counters.placementDeferred;return Check::Same;}
  return Check::Moved;
 }
 void pumpPlacements(ID3D11DeviceContext* ctx,const Main& main,uint64_t frame,const Signature& sig){
  auto& pulse=flights[1];
  auto& b=pulse.batch;
  const bool safe=ctx&&inScene&&!overflow&&!armed&&!badBatches&&!flights[0].batch.out&&
       !editFrames&&!partialFrames&&!positionEdit&&!placed.empty()&&
       result&&result->valid&&result->epoch==epoch&&sig.sameCounters(readySignature)&&
       shortTravel(result->camera,main.cam)&&cadence()>placementPeriod+2;
  if(b.out){
   // A reused command list can already have replaced the query result.
   const bool current=safe&&b.out->epoch==epoch&&b.out->version==result->version&&
       b.out->frame>result->frame&&frame>b.out->frame&&frame-b.out->frame<=4;
   auto state=current?readPlacements(ctx,b,frame):Check::Unknown;
   if(state==Check::Unknown){abandon(pulse);++counters.placementRejected;}
   else if(state!=Check::Waiting){
    retire(b);++counters.placementReady;
    if(state==Check::Moved){
     ++counters.placementChanged;
     positionEdit=true;editFrames=1;armed=true;
    }
   }
  }
  if(safe&&measuring&&!b.out&&!armed){
   placementDue=frame+placementPeriod;
   unsigned bytes=0;
   if(!placementMiss)for(const auto& row:submitted){
    if(!row.placement||row.z!=main.z||!accepts(row,main))continue;
    if(b.rows.size()>=placementLimit){placementMiss=true;break;}
    auto& p=b.rows.emplace_back();
    p.vs=row.vs;p.ps=row.ps;p.n=row.n;p.so=row.placement;
    p.placementSlot=row.placementSlot;
    p.capacity=row.capacity;p.stride=row.stride;p.offset=bytes;bytes+=p.capacity*p.stride;
   }
   if(bytes>placementLimit*120+probeVertices*28)placementMiss=true;
   if(!placementMiss&&bytes&&ensureStage(pulse.reusable,bytes)){
    b.out=std::make_shared<Snapshot>();
    b.out->camera=main.cam;b.out->frame=frame;b.out->epoch=epoch;b.out->version=result->version;
    b.ready=pulse.reusable.query;b.staging=pulse.reusable.buf;
    for(auto& row:b.rows){
     const D3D11_BOX src{0,0,0,row.capacity*row.stride,1,1};
     row.so->submittedOn=frame;
     ctx->CopySubresourceRegion(b.staging.Get(),0,row.offset,0,0,row.so->buffer.Get(),0,&src);
    }
    ctx->End(b.ready.Get());++counters.placementQueued;counters.placementBytes+=bytes;
   }else{retire(b);++counters.placementRejected;}
  }
  // More primary draws than the preceding pulse anticipated. Never
  // exceed 96, wait on a partial test, or starve a newly appended draw.
  // Repeat the test at once without extras. It sees a new draw itself. Only
  // when the first triangles alone are too many, a full read has to tell what
  // changed, and not more often than reads follow a moving camera.
  if(measuring){
   // Without parts everything here stays as it was before them.
   if(opt.parts<2)armed|=safe&&placementMiss&&placementPlan.spent&&placementDraws>placementLimit;
   else if(safe&&placementMiss&&placementDraws>placementLimit){
    if(placementPlan.spent){++counters.placementCrowded;placementPlan.crowded();placementDue=frame;}
    else if(frame-result->frame>=opt.period){++counters.placementFull;armed=true;}
   }
   placementPlan.finish(placementDraws,placementMiss||!safe);
  }
  measuring=safe&&!armed&&!b.out&&frame+1>=placementDue&&frame+2<due;
  placementDraws=probeReserved=0;placementMiss=false;
 }
 // The event and staging buffer belong to the flight, its SO queries to the
 // captured rows. Newer draws can keep arriving while prior copies retire.
 // All copies and events use a single immediate timeline. Once a newer pose
 // was read, older events have finished and their payloads can be discarded.
 void pumpPose(ID3D11DeviceContext* ctx,const Main& main,uint64_t frame) {
  for(auto& row:submitted)if(row.so)row.so->submittedOn=frame;
  std::array<Flight*,poseCapacity> order{};
  unsigned active=0;
  for(auto& f:flights)if(f.batch.out)order[active++]=&f;
  std::sort(order.begin(),order.begin()+active,[](const Flight* a,const Flight* b){
   return a->batch.out->frame>b->batch.out->frame;
  });
  for(unsigned i=0;i<active;++i){
   auto& f=*order[i];
   auto& b=f.batch;
   const auto src=b.out->frame;
   if(f.generation!=epoch||b.out->epoch!=parentEpoch||src>=frame){
    ++counters.poseAborted;abandon(f);continue;
   }
   if(result&&result->valid&&result->frame>=src){
    if(f.expired)++counters.poseDrained;
    else ++counters.poseDisplaced;
    retire(b);f.expired=false;continue;
   }
   // A repeated immutable command list executes the same SO query again.
   // Its previous staging copy is no longer paired with a reliable count.
   if(!f.expired)for(const auto& row:b.rows)if(row.so->submittedOn!=src){
    ++counters.poseReplayed;++counters.failed;f.expired=true;break;
   }
   const auto age=frame-src;
   if(age>poseCapacity||f.expired){
    if(!f.expired){f.expired=true;++counters.deadline;++counters.failed;}
    BOOL done=FALSE;
    const auto hr=ctx->GetData(b.ready.Get(),&done,sizeof(done),D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if(hr==S_OK&&done){retire(b);f.expired=false;++counters.poseDrained;}
    else if(FAILED(hr)||age>maxWaitFrames){++counters.readError;abandon(f);}
    continue;
   }
   poll(ctx,frame,f);
   if(result&&result->valid&&result->frame==src){++counters.poseReadyAge[age];continue;}
   if(b.out){
    ++counters.poseWaiting;
    // Poll age four, inclusive. If it is still pending, retain ownership
    // until the fence signals but never publish the over-age snapshot.
    if(age==poseCapacity){++counters.deadline;++counters.failed;f.expired=true;}
   }
  }
  if(armed){
   Flight* target=nullptr;
   for(unsigned k=0;k<poseCapacity;++k){
    const unsigned j=(nextFlight+k)%poseCapacity;
    if(!flights[j].batch.out){target=&flights[j];nextFlight=(j+1)%poseCapacity;break;}
   }
   if(target)queue(ctx,main,frame,*target);
   else ++counters.poseFull;
  }
  if(frame>=due)armed=true;
  counters.poseFlying=0;
  for(const auto& f:flights)if(f.batch.out)++counters.poseFlying;
  counters.poseHigh=(std::max)(counters.poseHigh,uint64_t(counters.poseFlying));
 }
public:
 explicit Sampler(bool isMotion=false):motion(isMotion){}
 bool active() const {return enabled.load(std::memory_order_relaxed);}
 uint64_t timeouts() const {return missedLocks.load(std::memory_order_relaxed);}
 bool wants(Kind k) const {return (classes.load(std::memory_order_relaxed)&(1u<<unsigned(k)))!=0;}
 void init(unsigned vs,const void* bytes,size_t size) {
  if(!bytes||size<20||size>2000000||classify(vs,0).kind==Kind::None)return;
  std::lock_guard registration(codeLock);
  if(!code.contains(vs))code[vs].assign(static_cast<const unsigned char*>(bytes),static_cast<const unsigned char*>(bytes)+size);
 }
 void configure() {
  Estate previousSession;
  auto l=enterTeardown();
  if(!l){
   // A recorder of the previous session is still inside. Present will empty
   // the instance and accept work again once that call has returned.
   interrupted.store(true,std::memory_order_release);draining=true;
   return;
  }
  const Announce announce{*this};
  if(draining.exchange(false))empty(previousSession);
  begin();
 }
 void record(Key c,bool immediate,ID3D11DeviceContext* ctx,const Draw& d) {
  Type type=classify(d.vs,d.ps);
  if(type.kind==Kind::None||type.ps!=d.ps||!ctx||!d.z)return;
  // A deferred worker's last Release on an SO buffer or query can wait
  // for the immediate runtime. Drop those references only after unlocking.
  // Everything declared before the lock is destroyed after it is released.
  Discarded releaseAfter;
  Record pinned;
  std::optional<Row> kept;
  if(interrupted.load(std::memory_order_acquire)){
   if(!immediate)quarantine(c);
   return;
  }
  // Between two captures most draws end here, without the lock.
  const bool always=motion||primary(type.kind)||type.kind==Kind::Ground||type.kind==Kind::Road;
  if(!always&&mode.load(std::memory_order_acquire)==Off)return;
  const auto* cut=motion?nullptr:ts4cutout::find(d.vs,d.ps);
  if(cut&&type.kind!=(cut->plant?Kind::Leaf:Kind::Static))cut=nullptr;
  const unsigned scenery=motion?0u:cut?(cut->plant?0u:holed):ts4scenery::variant(d.vs,d.ps);
  const auto total=unsigned((std::min)(uint64_t(d.n)*d.instances,uint64_t(UINT_MAX)));
  const Inside active(recorders);
  const bool watched=watchFurniture(type,d.vs,d.ps);
  Plan plan;
  unsigned planned=Off;
  const auto prepare=[&](unsigned want){
   plan={};
   plan.state=want==Armed?inspect(ctx,d,type,cut,scenery==holed?0u:scenery,total,plan):inspect(ctx,d,type,nullptr,0,0,plan);
   planned=want;
  };
  // The other shares of a read in parts only need to know their pass.
  bool looked=false,mirrored=false;
  const auto look=[&]{
   ComPtr<ID3D11RasterizerState> rs;ctx->RSGetState(&rs);
   D3D11_RASTERIZER_DESC raster{};if(rs)rs->GetDesc(&raster);
   mirrored=!rs||raster.CullMode==D3D11_CULL_BACK;looked=true;
  };
  const uint64_t shape=motion?0:Parts::shapeOf(d);
  bool later=false;
  if(const auto want=mode.load(std::memory_order_acquire);want==Armed||(want==Sample&&watched))prepare(want);
  else if(want==Parted)look();
  std::unique_lock<std::timed_mutex> l;
  bool sample=false;
  for(;;){
   l=enterRenderer();
   if(!l||interrupted.load(std::memory_order_acquire)){
    if(!immediate)quarantine(c);
    return;
   }
   if(!select(type,d.ps,opt))return;
   sample=measuring&&!armed&&!placementMiss&&watched;
   // Such a prop has no place in the last read to compare with.
   if(sample&&opt.within>0)if(const auto it=distant.find(shape);it!=distant.end()&&it->second.left)sample=false;
   if(!armed&&!sample&&!always)return;
   later=armed&&parts.on&&!primary(type.kind)&&parts.of(shape)!=parts.now;
   if(later&&!looked){l.unlock();look();continue;}
   const unsigned want=later?Off:armed?Armed:sample?Sample:Off;
   if(want==Off||want==planned)break;
   // Present started a capture between the two looks.
   l.unlock();prepare(want);
  }
  if(!immediate)pinned=findRecord(c,true);
  if(!immediate&&!pinned)return;
  auto& rows=immediate?submitted:pinned->rows;
  auto& used=immediate||motion?direct:pinned->spent;
  if(!motion&&rows.size()>=rowLimit(type.kind)){
   if(first(type.kind))overflow=true;else ++counters.rowsDropped;
   return;
  }
  if(rows.size()>=rowLimit())return;
  Row row{};
  row.placementSingle=d.instances==1;
  row.cam=d.cam;row.z=d.z;row.vs=d.vs;row.ps=d.ps;row.kind=type.kind;row.cb2=d.cb2;
  row.scenery=scenery;row.cut=cut;
  row.terrainDetail=type.kind==Kind::Ground&&ts4outdoor::detailTerrain(d.vs,d.ps);
  row.n=total;
  row.instances=d.instances;
  if(!motion&&opt.within>0&&type.kind==Kind::Static&&!scenery&&!cut&&!row.terrainDetail)row.mesh=shape;
  unsigned* spent=nullptr;
  if(armed&&parts.on){row.shape=shape;row.share=!later;}
  if(later){
   row.status=mirrored?Status::Reflected:reserve(d,row,type,used,plan,releaseAfter,spent,false,true);
   rows.push_back(std::move(row));
   return;
  }
  if(armed){
   row.status=reserve(d,row,type,used,plan,releaseAfter,spent);
   const Row& mine=kept.emplace(row);
   rows.push_back(std::move(row));
   if(mine.status!=Status::Recorded)return;
   // Nobody reads the rows of a recorder before it has finished its list.
   l.unlock();
   const auto done=draw(ctx,d,mine,type,plan);
   if(done.status==Status::Recorded&&done.pair)return;
   l=enterRenderer();
   if(!l){if(!immediate)quarantine(c);return;}
   if(done.status==Status::Allocation)mine.so->evicted=retiring=true;
   if(!done.pair)mine.pair->evicted=retiring=true;
   if(rows.empty()||rows.back().so!=mine.so)return;
   auto& last=rows.back();
   last.pair.reset();last.pressed=true;
   if(done.status==Status::Recorded)return;
   last.status=done.status;last.so.reset();
   last.alpha.reset();
   last.material={};
   *spent-=(std::min)(*spent,mine.capacity);
   if(!mine.terrainDetail&&!mine.compact)reserved-=(std::min)(reserved,mine.capacity);
   return;
  }
  if(sample&&!placementMiss){
   if(++placementDraws>placementLimit||d.n<3||d.n%3||!d.instances)placementMiss=true;
   else {
    Draw one=d;
    Row& probe=kept.emplace();probe.n=probeCount(allCounters,type.kind,row.n);
    Spots spots;
    if(probe.n==3){
     one.n=3;one.instances=1;
     if(row.placementSingle&&dispersed(row.n)){
      spots=placementPlan.select(row.n,d,placementDraws);
      row.placementSlot=static_cast<unsigned char>(spots.slot);
      probe.n+=3*spots.count;placementDraws+=spots.count;
     }
    }else if(probeReserved+probe.n>probeVertices){placementMiss=true;rows.push_back(std::move(row));return;}
    const auto status=reserve(one,probe,type,used,plan,releaseAfter,spent,true);
    if(status==Status::Recorded&&(probe.stride==28||probe.stride==40)){
     if(!spots.count&&probe.n>3)probeReserved+=probe.n;
     row.capacity=probe.n;row.stride=probe.stride;row.placement=probe.so;
     rows.push_back(std::move(row));
     l.unlock();
     if(draw(ctx,one,probe,type,plan,&spots).status==Status::Recorded)return;
     l=enterRenderer();
     if(!l){if(!immediate)quarantine(c);return;}
     probe.so->evicted=retiring=true;placementMiss=true;
     if(!rows.empty()&&rows.back().placement==probe.so)rows.back().placement.reset();
     return;
    }
    if(status!=Status::Reflected)placementMiss=true;
   }
  }
  rows.push_back(std::move(row));
 }
 void transfer(Key c,Key from,bool immediate,ID3D11DeviceContext* beforeExecute=nullptr) {
  if(c==from)return;
  if(!immediate) {
   // FinishCommandList. c is the finished immutable list, from is the recorder.
   std::lock_guard records(recordsMx);
   unlinkRecord(c);
   if(auto node=pending.extract(from);!node.empty()){
    node.key()=c;pending.insert(std::move(node));
   }else if(auto old=obsolete.extract(from);!old.empty()){
    // An empty rejected recorder has no GPU writes to retain.
    if(old.mapped()){old.key()=c;obsolete.insert(std::move(old));}
   }
   return;
  }
  if(interrupted.load(std::memory_order_acquire))return;
  Record pinned; // outlives the lock
  auto l=enterRenderer();
  if(!l||interrupted.load(std::memory_order_acquire))return;
  if(pinned=findRecord(from,false);pinned) {
   // ExecuteCommandList may be repeated. Keep its ownership of SO slots until
   // the ReShade destroy/reset event for the immutable list.
   const auto& rows=pinned->rows;
   beforeReplay(rows,beforeExecute);
   auto count=rows.size();
   if(submitted.size()+count>rowLimit()){
    // The furniture beyond the limit is left out, never the whole scene.
    if(!motion){
     for(const auto& row:rows)
      if(submitted.size()<rowLimit(row.kind))submitted.push_back(row);
      else if(first(row.kind))overflow=true;
      else ++counters.rowsDropped;
     return;
    }
    count=rowLimit()-submitted.size();
   }
   submitted.insert(submitted.end(),rows.begin(),rows.begin()+ptrdiff_t(count));
  }
 }
 void reset(Key c) { std::lock_guard records(recordsMx);unlinkRecord(c); }
 // Nothing may escape into the ReShade callback. A failure outside of the
 // guarded capture code is recovered like a missed callback: the next
 // Present drops all captured state before it accepts new requests.
 Result present(ID3D11DeviceContext* ctx,const Main& main,uint64_t frame,Options options,
                uint64_t sourceEpoch=0)noexcept {
  try{return advance(ctx,main,frame,options,sourceEpoch);}
  catch(...){interrupted.store(true,std::memory_order_release);return {};}
 }
private:
 // Give up the readbacks in flight and keep the packet already published.
 void dropReads(uint64_t frame)noexcept{
  stopParts();
  for(auto& flight:flights){
   // The queries may still be in use, so their slots leave the pool.
   for(auto& row:flight.batch.rows){
    if(row.so)row.so->evicted=true;
    if(row.pair)row.pair->evicted=true;
   }
   retire(flight.batch);discard(std::move(flight.reusable));flight={};
  }
  retiring=true;releaseEvicted();
  // Caches and probes describe the packet which was lost.
  leaves.clear();nextLeaves.clear();staticMeshes.clear();
  placed.clear();probed.clear();probedOn=0;
  measuring=placementMiss=positionEdit=queuedEarly=false;
  counters.poseFlying=0;nextFlight=0;
  armed=false;due=frame+8;
 }
 Result advance(ID3D11DeviceContext* ctx,const Main& main,uint64_t frame,Options options,
                uint64_t sourceEpoch) {
  Discarded released;
  std::optional<Estate> previousSession;
  auto l=draining?enterTeardown():enterRenderer();
  if(!l)return {};
  Dispose afterUnlock(*this,released);
  const Announce announce{*this};
  if(draining.exchange(false)){
   empty(previousSession.emplace());begin();
  }
  if(interrupted.load(std::memory_order_acquire)){
   // Clear the last visible pose before accepting requests again. An
   // interruption during expire must remain set for the next Present.
   {
    std::lock_guard view(viewLock);
    completedResult.reset();
    interrupted.store(false,std::memory_order_release);
   }
   counters.latestFrame=frame;
   ++counters.contention;
   expire("callback-contention",true);
   complete();
  }
  // Only frees memory of finished lists, the next Present can do it as well.
  try{clearRecords(false);}catch(...){++counters.exceptions;}
  auto& batch=flights[0].batch;
  counters.latestFrame=frame;
  options.period=std::clamp(options.period,1u,600u);
  if(!motion&&options.stationaryPeriod)
   options.stationaryPeriod=std::clamp(options.stationaryPeriod,options.period,600u);
  else options.stationaryPeriod=0;
  if(options.parts!=opt.parts){
   // Only the way of reading changes. The packet on the screen stays valid,
   // so this is no reason to begin a new scene.
   stopParts();parts.rest=0;parts.share.clear();
   placementPlan.slack=placementPlan.calm=0;
   opt.parts=options.parts;
  }
  counters.partsWanted=motion?0:opt.parts;
  if(options!=opt||(motion&&parentEpoch!=sourceEpoch)){
   parentEpoch=sourceEpoch;
   ++counters.options;
   opt=options;
   unsigned mask=0;
   for(unsigned i=1;i<=unsigned(Kind::Leaf);i++){
    const Kind kind=Kind(i);
    if((kind==Kind::Dynamic)==motion&&select({kind,-1,0},0,opt))mask|=1u<<i;
   }
   classes.store(mask,std::memory_order_relaxed);
   enabled.store(opt.enabled,std::memory_order_relaxed);
   expire("options",true);
  }
  Signature sig{};
  unsigned conditions=0;
  if(motion){
   poseFloor.update(submitted,[&](const Row& row){return row.z==main.z&&accepts(row,main);},poseVertices);
   counters.crowdFloor=poseFloor.size;
  }
  const bool wasArmed=armed;
  const Result shown=result;
  const auto shownSignature=signature,shownReady=readySignature;
  const bool shownTrimmed=trimmed;
  if(opt.enabled)++counters.frames;
  try{
  for(auto& b:between)b.now=0;
  for(const auto& row:submitted) {
   if(row.z!=main.z)continue;
   if(!sameCamera(row.cam,main.cam)){
    if(!row.cam[32]&&!row.cam[33]&&!row.cam[34])++counters.unknownCB;
    if(!accepts(row,main)){++counters.cameraReject;continue;}
    ++counters.cbRescue;
   }
   if(primary(row.kind)||row.kind==Kind::Ground||row.kind==Kind::Road||motion)sig.add(row);
   if(!motion&&(primary(row.kind)||row.kind==Kind::Ground||row.kind==Kind::Road))countBetween(row);
   if(!motion&&(row.kind==Kind::Ground||row.kind==Kind::Road))
    conditions|=ts4outdoor::surfaceMode(row.vs,row.ps);
  }
  std::erase_if(between,[](Between& b){b.most=(std::max)(b.most,b.now);return !b.most;});
  if(!ctx||!opt.enabled||!main.z||!ts4_valid(main.cam.data())){
   if(opt.enabled)++counters.noVote;
   if(inScene||!result)expire("no-vote");
  } else {
   if(inScene) {
    if(frame!=last+1){++counters.gap;expire("gap");}
    else if(main.z!=previous.z){++counters.depth;expire("depth");}
    else if(cameraCut(main.cam,previous.cam)){++counters.cut;expire("camera-cut");}
   }
   const bool lost=!sig.draws||overflow;
   // Keep the dry geometry identity for the common receivers. On a
   // unanimous change request a new world-space packet on the next draw,
   // rather than waiting for the stationary cadence (up to 76 Presents).
   if(!lost&&conditions&&!(conditions&(conditions-1))){
    if(outdoorMode&&outdoorMode!=conditions){outdoorRefresh=frame;memory=std::make_shared<Memory>();}
    outdoorMode=conditions;
   }
   const bool fixed=!motion&&result&&result->valid&&steadyView(main.cam,result->camera);
   // A previous packet can complete while the floor debounce is tracking
   // another candidate. Returning to the actual published signature cannot
   // invalidate that very snapshot.
   if(!motion&&inScene&&!lost&&result&&result->valid&&sig==readySignature)signature=readySignature;
   const bool changed=inScene&&sig!=signature;
   const bool stillCapture=fixed||(!motion&&(!result||!result->valid)&&inScene&&
       steadyView(main.cam,batch.out?batch.out->camera:previous.cam));
   const bool local=changed&&!lost&&!motion&&(signature.localChange(sig,fixed)||
       signature.floorStrip(sig,stillCapture));
   // Start an asynchronous replacement before the old three-frame grace
   // runs out. An independent unchanged group is mandatory. A lone shared
   // shader/count is never used to identify a specific item of furniture.
   const bool priorReady=!motion&&!lost&&inScene&&result&&result->valid&&result->epoch==epoch;
   const auto consistentStreet=[&](const Signature& base,const Camera& cam){
    return priorReady&&frame-result->frame<=opt.period+maxWaitFrames&&
        shortTravel(previous.cam,main.cam)&&shortTravel(cam,main.cam)&&base.sameStreet(sig);
   };
   // A packet of a resting camera may be older when the motion begins.
   const auto consistentRoom=[&](const Signature& base,const Camera& cam){
    return priorReady&&frame-result->frame<=(std::max)(opt.period,opt.stationaryPeriod)+maxWaitFrames&&
        !steadyView(cam,main.cam)&&shortTravel(previous.cam,main.cam)&&shortTravel(cam,main.cam)&&
        base.sameRoom(sig);
   };
   const bool early=priorReady&&
       (readySignature.anchored(sig)||consistentStreet(readySignature,result->camera)||
        consistentRoom(readySignature,result->camera))&&
       (trimmed||positionEdit||!readySignature.sameCounters(sig)||
       (changed&&!local&&sig!=readySignature));
   if(!early)editFrames=0;
   const bool still=opt.stationaryPeriod>opt.period&&fixed;
   if(still)++counters.stillFrames;
   if(stationary!=still){
    stationary=still;
    if(result&&result->valid&&!armed)
     due=result->frame+cadence()-1;
   }
   if(!motion){
    counterRun=observedSignature.sameCounters(sig)?(std::min)(4u,counterRun+1):1;
    observedSignature=sig;
    // A held packet keeps its original deadline. Only known local raster
    // jitter is tolerated alongside the exact committed signature.
    const unsigned grace=(std::min)(cadence()/2u,maxWaitFrames);
    const bool travel=!fixed&&result&&result->valid&&frame-result->frame<=opt.period+grace&&
        shortTravel(result->camera,main.cam)&&shortTravel(previous.cam,main.cam);
    retrySafe=!lost&&inScene&&result&&result->valid&&result->epoch==epoch&&
       frame-result->frame<=cadence()+grace&&(fixed||travel)&&
       (sig==readySignature||readySignature.localChange(sig,fixed)||readySignature.floorStrip(sig,fixed)||early);
    if(badBatches&&retrySafe&&travel)++counters.travelHeld;
    if(batch.out&&!lost&&(queuedEarly||early)&&queuedSignature!=sig&&!queuedSignature.anchored(sig)&&
       !consistentStreet(queuedSignature,batch.out->camera)&&
       !consistentRoom(queuedSignature,batch.out->camera)){
     // Never adopt a packet from a different scene. A delayed packet with
     // a stable anchor is validated by position and filtered at publish.
     abandon(flights[0]);queuedEarly=false;++counters.earlyAborted;
    }
    if(badBatches&&result&&result->valid&&!retrySafe){
     ++counters.retryLost;
     result.reset();anchor.reset();due=0;armed=true;
     if(batch.out&&!steadyView(main.cam,batch.out->camera))abandon(flights[0]);
    }
   }
   if(!sig.draws)++counters.empty;
   if(overflow)++counters.overflow;
   if(changed){
    ++counters.partial;
    if(signature.counters!=sig.counters)++counters.diffCounter;
    if(signature.floors!=sig.floors)++counters.diffFloor;
    if(signature.ground!=sig.ground)++counters.diffGround;
    if(signature.counters==sig.counters&&signature.floors==sig.floors&&signature.ground==sig.ground)++counters.otherDiff;
    counters.from=signature;counters.to=sig;counters.mismatchFrame=frame;
   }
   if(parts.on&&(lost||!readySignature.sameCounters(sig)||badBatches||outdoorRefresh)){++counters.partEdit;stopParts();}
   if(early&&result&&result->valid){
    ++editFrames;++counters.earlyFrames;
    previous=main;partialFrames=stableFrames=0;candidate={};
    // Ignore a one-present gap. Confirmed edits trigger a complete packet
    // even during the much longer stationary interval.
    if(batch.out)poll(ctx,frame,flights[0]);
    if(!batch.out&&(editFrames>=2||(editFrames&&armed&&frame>=due))){
     if(armed&&parts.on)queueParts(ctx,main,frame,&sig);
     else if(armed)queue(ctx,main,frame,flights[0],&sig);
     else armed=true;
    }
    // A replacement which already reached the CPU is published within a few
    // Presents. Do not drop furniture for the time of its decoding.
    const bool arriving=batch.out&&queuedSignature.sameCounters(sig)&&(frame-batch.out->frame<4||batch.job);
    if(editFrames>=4&&counterRun>=4&&!arriving&&!readySignature.sameCounters(sig))trimFurniture();
    // Recording may span several deferred-list warmup frames. Keep the
    // original deadline authoritative instead of expiring a valid room just
    // because several local edits arrived while its SO copy was pending.
    if(editFrames>=8&&!retrySafe){
     ++counters.editTimeout;++counters.expired;expire("edit-timeout");
    }
   }else if(!motion&&inScene&&(lost||(changed&&!local))&&partialFrames<3&&
      ((result&&result->valid)||batch.out)){
    // At most three presents of grace with an uninterrupted, valid vote
    // for the same depth and camera. Never replace a complete packet with
    // a fragment merely because one producer missed the submission window.
    ++partialFrames;++counters.held;
    if(!batch.out&&partialFrames==3)armed=true;
   }else if(lost){
    if(inScene){++counters.noSignature;expire(overflow?"overflow":"empty");}
   }else{
    if(changed&&!local&&!motion){++counters.signature;expire("signature");}
    if(changed&&motion)++counters.poseChanges;
    bool defer=false;
    if(local){
     ++counters.localFrames;
     if(candidate==sig)++stableFrames;
     else {candidate=sig;stableFrames=1;}
     // Never drop a completed packet just because this present is one of
     // the phases missing a quad. A real, persistent edit wins in 12 frames,
     // even if the camera never moves. Force a refresh before the age limit.
     // On a long stationary interval leave room to retry a broken packet
     // and wait for its copy. Floor jitter must not consume the full grace
     // period (e.g. 76+30) before even attempting a fresh capture.
     const unsigned drift=stationary&&cadence()>=2*maxWaitFrames?12u:maxWaitFrames;
     defer=!outdoorRefresh&&stableFrames<12&&result&&result->valid&&
           frame-result->frame<(std::max)(opt.period,opt.stationaryPeriod)+drift&&
           steadyView(main.cam,result->camera);
     if(!defer){
      ++counters.localCommit;signature=sig;
      if(stationary)due=frame;
     }
    }else{
     stableFrames=0;candidate={};signature=sig;
    }
    previous=main;inScene=true;partialFrames=0;
    if(motion)pumpPose(ctx,main,frame);
    else if(result&&result->valid&&frame-result->frame>(std::max)(opt.period,opt.stationaryPeriod)+maxWaitFrames+10) {
     ++counters.ageTimeout;++counters.expired;expire("source-age");
    }else{
     if(batch.out)poll(ctx,frame,flights[0]);
     if(!batch.out&&armed){
      // A ballot which misses a floor strip is not the one to publish. The
      // shares collected so far stay valid.
      if(parts.on){if(!defer)queueParts(ctx,main,frame);else (void)collectParts(main,frame);}
      else if(defer&&!badBatches){++counters.localSkip;armed=false;due=frame+1;}
      else queue(ctx,main,frame,flights[0]);
     }
     if(!batch.out&&frame>=due)armed=true;
    }
   }
  }
  if(!motion&&opt.statics)pumpPlacements(ctx,main,frame,sig);
  }catch(...){
   ++counters.exceptions;
   dropReads(frame);
   if(result==shown){signature=shownSignature;readySignature=shownReady;trimmed=shownTrimmed;}
   if(!motion&&result&&result->epoch!=epoch){result.reset();anchor.reset();}
  }
  if(outdoorRefresh&&inScene){
   if((result&&result->valid&&result->frame>=outdoorRefresh)||
      (batch.out&&batch.out->frame>=outdoorRefresh))outdoorRefresh=0;
   else if(!batch.out&&!badBatches){due=frame;armed=true;}
  }
  if(parts.on&&(!armed||frame-parts.began>4*parts.count+4))stopParts();
  if(!wasArmed)startParts(main,frame);
  // Avoid full optional SO on every frame in menus and outside when only
  // interior receivers are requested. Metadata continues to detect return.
  if(!inScene&&opt.enabled) {
   if(++idleFrames>2){armed=false;++counters.dormant;}
  }else idleFrames=0;
  if(motion&&result&&result->valid&&frame-result->frame>poseCapacity){
   ++counters.poseOld;result.reset();
  }
  if(!result||result->idle==inScene) {
   auto s=std::make_shared<Snapshot>();
   s->epoch=motion?parentEpoch:epoch;s->idle=!inScene;s->version=version;
   s->stats.outstanding=motion?counters.poseFlying:(batch.out?1:0);
   s->stats.overflow=overflow?1:0;
   result=std::move(s);
  }
  last=frame;forget(submitted);direct={};reserved=leafOrder=0;overflow=false;
  releaseEvicted();
  if(poolBytes>softPool()&&(frame<lastPressure||frame-lastPressure>=maxWaitFrames)){
   trimPool(maxPoolBytes);lastPressure=frame;
  }
  if(result->valid)++counters.ok;
  if(motion&&opt.enabled){
   if(!result->valid&&sig.draws)++counters.poseAbsent;
   if(result->valid&&frame-result->frame<=poseCapacity){
    ++counters.poseFresh;++counters.poseShownAge[frame-result->frame];
   }
  }
  if(interrupted.load(std::memory_order_acquire))return {};
  complete();
  return result;
 }
public:
 Diagnostics diagnostics(){
  // Direct tooling may ask for counters before the first Present.
  std::unique_lock active(lock,std::try_to_lock);
  if(active)return counters;
  std::lock_guard view(viewLock);return completed;
 }
 Result latest(){
  std::lock_guard view(viewLock);
  return interrupted.load(std::memory_order_acquire)?Result{}:completedResult;
 }
 void shutdown() {
  // Stop issuing work and invalidate the public snapshot before waiting
  // for the active recorder. Its resources stay owned until it returns.
  const bool running=enabled.exchange(false);
  classes=0;interrupted=true;
  {
   Result discard;
   std::lock_guard view(viewLock);
   completedResult.swap(discard);
  }
  // A recorder may be inside a D3D call without the lock. It owns everything
  // it touches, so this only gives it a moment to leave the add-on.
  if(running)for(const auto until=GetTickCount64()+teardownWait.count();recorders.load(std::memory_order_acquire)&&GetTickCount64()<until;)Sleep(1);
  {
   Estate previousSession; // released after the lock
   auto l=enterTeardown();
   if(l){const Announce announce{*this};empty(previousSession);draining=false;}
   else {missedLocks.fetch_add(1,std::memory_order_relaxed);draining=true;}
  }
  // Bytecode is immutable, bounded by the fixed whitelist. Runtime destruction
  // may only be a resize, with all original shaders still alive.
  // CPU only, never takes the renderer lock. The wait is bounded to 200 ms.
  decoder.close(true);
 }
private:
 // Everything of one session which owns D3D objects.
 struct Estate {
  Slots slots;
  Discarded rest;
  decltype(flights) reads{};
  Programs::Set made;
  MaterialPool::Targets colors;
  ComPtr<ID3D11Device> dev;
 };
 void begin(){ // renderer lock held
  counters={};missedLocks.store(0,std::memory_order_relaxed);
 }
 void empty(Estate& out){ // renderer lock held
  enabled=false;classes=0;opt={};
  out.slots=pool; // pin, so that no path below drops a final reference
  auto* const outer=std::exchange(disposal,&out.rest);
  expire("shutdown",true);clearRecords(true,true);
  std::swap(flights,out.reads);
  pool.clear();poolBytes=0;retiring=false;
  programs.take(out.made);
  sizes.clear();olderSizes.clear();distant.clear();grownOn=0;grownRuns=0;
  materials.take(out.colors);
  device.Swap(out.dev);
  leaves={};nextLeaves={};spareDecode.reset();observedSignature={};
  complete();interrupted=false;
  disposal=outer;
 }
};
} // namespace gather::detail
