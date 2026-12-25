#pragma once
#include "scene.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_set>

namespace gather::detail {
// Memory of resting objects. The game stops drawing an object as soon as it
// leaves the view, and a crowded read can miss an object which is drawn.
// Neither says that the object is gone. An object stays in the scene until
// there is evidence against it: its place is in view and nothing was drawn
// there, the same mesh turned up in a place which was empty, another mesh took
// its place, the floor above was hidden, or it is far away.
// Walls stay with the read. Floors, terrain, roads and very large meshes are
// not kept out of view, but a gap in the reads never takes them away either.
//
// The game skips objects in plain view, often every other frame, so one read
// without an object proves nothing. Every rule below only gives evidence. An
// object which the scene shows leaves it in two cases: its replacement is in
// the same read, or absent() holds. No rule removes it on its own.
//
// Plain CPU code. A read changes a copy. The sampler takes the copy over when
// it publishes that read, so a read nobody saw is no evidence either.
struct View {
 Camera cam{};
 explicit View(const Camera& c={}):cam(c){}
 // Slightly narrower than the real view, so that an object which only
 // touches the border is never taken for a missing one.
 bool point(float x,float y,float z,float border=.96f)const{
  const float* m=cam.data()+20;
  const float a=x-cam[0],b=y-cam[1],c=z-cam[2];
  const float w=a*m[12]+b*m[13]+c*m[14];
  if(!(w>.3f))return false;
  return std::abs(a*m[0]+b*m[1]+c*m[2])<border*w&&std::abs(a*m[4]+b*m[5]+c*m[6])<border*w;
 }
 bool triangle(const float* p,float border=.96f)const{
  float edge=0;
  for(unsigned i=0;i<3;++i){
   const float* a=p+3*i;const float* b=p+3*((i+1)%3);
   edge=(std::max)(edge,(a[0]-b[0])*(a[0]-b[0])+(a[1]-b[1])*(a[1]-b[1])+(a[2]-b[2])*(a[2]-b[2]));
  }
  const int n=(std::clamp)(int(std::ceil(std::sqrt(edge)*4)),1,12);
  for(int i=0;i<=n;++i)for(int j=0;i+j<=n;++j){
   const float u=float(i)/n,v=float(j)/n,w=1-u-v;
   if(point(p[0]*w+p[3]*u+p[6]*v,p[1]*w+p[4]*u+p[7]*v,p[2]*w+p[5]*u+p[8]*v,border))return true;
  }
  return false;
 }
 bool any(const float* p,size_t triangles)const{
  for(size_t i=0;i<triangles;++i)if(triangle(p+9*i))return true;
  return false;
 }
};
class Memory {
public:
 // One captured draw. first and count are triangles in the array of its class.
 struct Piece {
  Kind kind{};
  unsigned vs{},ps{},n{},instances{};
  bool exact{}; // every submitted triangle is present, instance by instance
  unsigned first{},count{};
 };
 static bool keeps(Kind k){
  return k==Kind::Counter||k==Kind::Static||k==Kind::Cutout||k==Kind::Masked||k==Kind::Leaf||
         k==Kind::Ground||k==Kind::Road||k==Kind::Floor;
 }
 static constexpr float reach=56.f,extent=24.f,same=.025f;
 static constexpr unsigned objectFaces=20000,solidFaces=48000,leafFaces=24000,minAge=12;
 // Evidence which takes an object out of the scene: reads in a row without it
 // and Presents since it was last drawn. One which came back after such a gap
 // needs more reads every time, but never more than the given time.
 static constexpr unsigned gaps=2,patience=24,mostBlinks=3,past=120,calm=40;
 static constexpr double longest=.6;
 static constexpr unsigned looks=16,points=12; // per read, per object
 // The scene had room for what is in view one read ago.
 static constexpr unsigned solidView=96000,leafView=64000,landFaces=48000,passingFaces=131072;
private:
 using Id=std::array<unsigned,4>; // class, shaders, vertices of one instance
 struct Object {
  Id id{};
  unsigned instances=1,seen=1;
  bool exact=false,matched=false,dead=false,missed=false;
  bool shown=false;   // in the scene of the last read
  bool inView=false;
  bool mover=false;   // came here from another place and has not rested yet
  bool passing=false; // land or too large to stay, only covers a gap
  bool late=false;    // was drawn between two reads, but not in the last one
  bool covered=false; // stands behind something, seen from the camera
  uint64_t looked=0;  // the read which last checked that
  double seconds=0;   // when it was last drawn
  unsigned gap=0;     // reads in a row with evidence against it
  unsigned blinks=0;  // times it came back after a gap
  unsigned steady=0;  // reads with it since then
  unsigned char flags=0; // 1 screen, 2 lit, 4 slab
  std::array<float,3> lo{},hi{};
  uint64_t born=0,last=0;
  float roof=0;
  std::shared_ptr<const std::vector<float>> mesh; // shared by the copies of the memory
  const float* xyz()const{return mesh->data();}
  size_t faces()const{return mesh?mesh->size()/9:0;}
  void set(const float* p,size_t triangles){
   if(mesh&&mesh->size()==9*triangles&&!std::memcmp(mesh->data(),p,9*triangles*sizeof(float)))return;
   mesh=std::make_shared<const std::vector<float>>(p,p+9*triangles);
  }
  // Once could be a door on its way or a glass in a hand.
  bool rests()const{return seen>1&&last-born>=minAge;}
 };
 // An object which left on evidence. If it comes back, that was a blink.
 struct Past {Id id{};std::array<float,3> lo{},hi{};unsigned seen=1,blinks=0;uint64_t born=0,frame=0;};
 // The one place which says that an object is not there any more.
 static bool absent(const Object& o,const Snapshot& s){
  return o.gap>=gaps&&s.frame-o.last>=patience&&(o.gap>=gaps*(1+o.blinks)||s.seconds-o.seconds>=longest);
 }
 struct Fresh {
  Id id{};
  unsigned instances=1;
  bool exact=false,used=false,mover=false;
  unsigned char flags=0;
  std::array<float,3> lo{},hi{};
  const float* xyz=nullptr;
  unsigned count=0;
  unsigned seen=1;      // continues the count of the mesh it replaces
  uint64_t born=~0ull;
  void follows(const Object& o){seen=(std::max)(seen,o.seen+1);born=(std::min)(born,o.born);}
 };
 std::vector<Object> objects_;
 std::vector<Past> past_;
 uint64_t epoch_=0;
 // The last two reads, the newer one first.
 struct Look {bool whole=false;Camera camera{};std::map<Id,int> missed;};
 std::array<Look,2> looks_;
 #define KEEP_LOSS(o,why) ((void)0)
 static unsigned list(Kind k){
  return k==Kind::Counter?0u:k==Kind::Leaf?2u:k==Kind::Ground?3u:k==Kind::Road?4u:k==Kind::Floor?5u:1u;
 }
 template<class S> static auto& array(S& s,unsigned list){
  return list==0?s.counters:list==2?s.foliage:list==3?s.ground:list==4?s.roads:list==5?s.floors:s.statics;
 }
 // Land never replaces furniture and the other way round.
 static bool alike(const Id& a,const Id& b){return a[0]==b[0]||(a[0]<3&&b[0]<3);}
 // Is every point of the object which is in view behind something in the read?
 // Without a point in view nothing can be said, and that counts as hidden
 // unless the caller knows better.
 static bool covered(const Snapshot& s,const float* xyz,size_t faces,const View& now,bool unknown=true){
  std::array<std::array<float,4>,points> way; // from the camera to a point, and how far to test
  unsigned n=0;
  const float* eye=now.cam.data();
  std::array<float,3> lo{eye[0],eye[1],eye[2]},hi=lo;
  const size_t step=(std::max)(size_t(1),faces/points);
  // The middles first, then points next to the corners when there are few.
  for(size_t i=step/2,end=4*faces;i<end&&n<points;i+=step){
   const float* p=xyz+9*(i%faces);
   const size_t corner=i/faces;
   float c[3];
   for(unsigned k=0;k<3;++k){
    c[k]=(p[k]+p[k+3]+p[k+6])/3;
    if(corner)c[k]+=.9f*(p[3*(corner-1)+k]-c[k]);
   }
   if(!now.point(c[0],c[1],c[2]))continue;
   auto& w=way[n++];float d=0;
   for(unsigned k=0;k<3;++k){w[k]=c[k]-eye[k];d+=w[k]*w[k];lo[k]=(std::min)(lo[k],c[k]);hi[k]=(std::max)(hi[k],c[k]);}
   w[3]=1-.05f/(std::max)(.1f,std::sqrt(d));
  }
  if(!n)return unknown;
  for(const auto* list:{&s.walls,&s.statics,&s.counters,&s.floors,&s.ground,&s.roads})
   for(size_t i=0;i+9<=list->size();i+=9){
    const float* p=list->data()+i;
    bool away=false;
    for(unsigned k=0;k<3&&!away;++k)
     away=(p[k]<lo[k]&&p[k+3]<lo[k]&&p[k+6]<lo[k])||(p[k]>hi[k]&&p[k+3]>hi[k]&&p[k+6]>hi[k]);
    if(away)continue;
    const float a[3]={p[3]-p[0],p[4]-p[1],p[5]-p[2]},b[3]={p[6]-p[0],p[7]-p[1],p[8]-p[2]};
    const float q[3]={eye[0]-p[0],eye[1]-p[1],eye[2]-p[2]};
    const float r[3]={q[1]*a[2]-q[2]*a[1],q[2]*a[0]-q[0]*a[2],q[0]*a[1]-q[1]*a[0]};
    const float reachT=b[0]*r[0]+b[1]*r[1]+b[2]*r[2];
    for(unsigned j=0;j<n;){
     const auto& w=way[j];
     const float h[3]={w[1]*b[2]-w[2]*b[1],w[2]*b[0]-w[0]*b[2],w[0]*b[1]-w[1]*b[0]};
     const float det=a[0]*h[0]+a[1]*h[1]+a[2]*h[2];
     bool hit=false;
     if(std::abs(det)>1e-9f){
      const float u=(q[0]*h[0]+q[1]*h[1]+q[2]*h[2])/det,v=(w[0]*r[0]+w[1]*r[1]+w[2]*r[2])/det,t=reachT/det;
      hit=u>=0&&v>=0&&u+v<=1&&t>1e-3f&&t<w[3];
     }
     if(hit){way[j]=way[--n];if(!n)return true;}
     else ++j;
    }
   }
  return false;
 }
 // Two reads in a row could see this place and found nothing in it. The edge
 // of a door which turns half out of view is enough.
 bool empty(const Snapshot& s,const Fresh& f,bool edge)const{
  for(const auto& l:looks_){
   if(!l.whole||l.missed.contains(f.id))return false;
   const View then(l.camera);
   if(!then.any(f.xyz,f.count)||covered(s,f.xyz,f.count,then,!edge))return false;
  }
  return true;
 }
 // Takes the faces out for which the test holds.
 template<class F> static void cut(Snapshot& s,Object& o,const char* why,const F& test){
  std::vector<float> rest;rest.reserve(9*o.faces());
  for(size_t t=0;t<o.faces();++t){const float* p=o.xyz()+9*t;if(!test(p))rest.insert(rest.end(),p,p+9);}
  if(rest.size()==9*o.faces())return;
  KEEP_LOSS(o,why);
  (void)s;(void)why;
  if(rest.empty()){o.dead=true;return;}
  o.set(rest.data(),rest.size()/9);measure(o);
 }
 static Id name(Kind k,unsigned vs,unsigned ps,unsigned n,unsigned instances){
  return {list(k),vs,ps,n/(std::max)(1u,instances)};
 }
 static bool bounds(Fresh& f){
  f.lo={1e9f,1e9f,1e9f};f.hi={-1e9f,-1e9f,-1e9f};
  for(size_t i=0;i<size_t(f.count)*9;i+=3)for(unsigned k=0;k<3;++k){
   const float v=f.xyz[i+k];
   if(!std::isfinite(v))return false;
   f.lo[k]=(std::min)(f.lo[k],v);f.hi[k]=(std::max)(f.hi[k],v);
  }
  return true;
 }
 static bool close(const float* a,const float* b){
  return std::abs(a[0]-b[0])<=same&&std::abs(a[1]-b[1])<=same&&std::abs(a[2]-b[2])<=same;
 }
 static float apart(const Object& o,const Fresh& f){
  float d=0;
  for(unsigned k=0;k<3;++k){const float x=(o.lo[k]+o.hi[k]-f.lo[k]-f.hi[k])*.5f;d+=x*x;}
  return d;
 }
 static bool here(const Object& o,const Fresh& f){
  if(o.exact!=f.exact||o.instances!=f.instances)return false;
  if(!o.exact)return apart(o,f)<.25f;
  const size_t middle=size_t(f.count/2)*9;
  return o.faces()==f.count&&close(o.lo.data(),f.lo.data())&&close(o.hi.data(),f.hi.data())&&
         close(o.xyz(),f.xyz)&&close(o.xyz()+middle,f.xyz+middle);
 }
 static float shared(const Object& o,const Fresh& f,float& least){
  float both=1,a=1,b=1;least=1e9f;
  for(unsigned k=0;k<3;++k){
   const float cut=(std::min)(o.hi[k],f.hi[k])-(std::max)(o.lo[k],f.lo[k]);
   least=(std::min)(least,cut);
   both*=(std::max)(0.f,cut+.01f);a*=o.hi[k]-o.lo[k]+.01f;b*=f.hi[k]-f.lo[k]+.01f;
  }
  return least<=0?0.f:both/(a+b-both);
 }
 static float distance2(const Camera& c,const Object& o){
  float d=0;
  for(unsigned k=0;k<3;++k){const float x=(std::max)({0.f,o.lo[k]-c[k],c[k]-o.hi[k]});d+=x*x;}
  return d;
 }
 static uint64_t cell(const float* p){
  uint64_t h=0;
  for(unsigned k=0;k<3;++k){
   const float v=(p[k]+p[k+3]+p[k+6])/3;
   h=h<<21|(uint64_t(int64_t(std::floor(v*4)))&0x1fffffu);
  }
  return h;
 }
 static uint64_t beside(uint64_t h,int x,int y,int z){
  const auto part=[&](unsigned shift,int by){return ((h>>shift)+uint64_t(int64_t(by)))&0x1fffffu;};
  return part(42,x)<<42|part(21,y)<<21|part(0,z);
 }
 static void measure(Object& o){
  Fresh f;f.xyz=o.xyz();f.count=unsigned(o.faces());
  if(!bounds(f)){o.dead=true;return;}
  o.lo=f.lo;o.hi=f.hi;
 }
 static bool within(const std::vector<std::pair<unsigned,unsigned>>& ranges,unsigned first){
  auto it=std::upper_bound(ranges.begin(),ranges.end(),first,[](unsigned x,const auto& r){return x<r.first;});
  return it!=ranges.begin()&&first<(it-1)->first+(it-1)->second;
 }
public:
 void clear(){forget();}
 size_t size()const{return objects_.size();}
 // Triangles of a class in the read.
 static size_t size(const Snapshot& s,Kind k){return array(s,list(k)).size()/9;}
 // Adds what the read could not see to s.kept. s holds the new read only.
 void update(Snapshot& s,const std::vector<Piece>& pieces){
  s.kept={};
  if(!s.valid)return;
  if(epoch_!=s.epoch)forget();
  epoch_=s.epoch;
  float roof=-1e9f;
  for(size_t i=1;i<s.floors.size();i+=3)roof=(std::max)(roof,s.floors[i]);
  std::vector<Fresh> fresh;
  fresh.reserve(pieces.size()*2);
  for(const auto& p:pieces){
   if(!keeps(p.kind)||!p.count)continue;
   const auto& from=array(s,list(p.kind));
   // A floor with measured colors would come back without them.
   if(size_t(p.first+p.count)*9>from.size()||(p.kind==Kind::Floor&&!s.floorRGB.empty()))continue;
   const unsigned copies=(std::max)(1u,p.instances);
   const bool split=p.exact&&copies>1&&p.count%copies==0;
   const unsigned parts=split?copies:1,count=p.count/parts;
   for(unsigned i=0;i<parts;++i){
    Fresh f;
    f.id=name(p.kind,p.vs,p.ps,p.n,copies);f.exact=p.exact&&(split||copies==1);f.instances=split?1:copies;
    f.xyz=from.data()+size_t(p.first+i*count)*9;f.count=count;
    if(f.id[0]==1)f.flags=(unsigned char)(int(within(s.emissive,p.first))|int(within(s.lit,p.first))<<1|int(within(s.slabs,p.first))<<2);
    if(!bounds(f))continue;
    fresh.push_back(f);
   }
  }
  std::map<Id,std::vector<unsigned>> groups;
  for(unsigned i=0;i<fresh.size();++i)groups[fresh[i].id].push_back(i);
  for(auto& o:objects_){
   o.matched=o.missed=o.inView=false;
   const auto group=groups.find(o.id);
   if(group==groups.end())continue;
   Fresh* best=nullptr;
   for(auto i:group->second){
    auto& f=fresh[i];
    if(!f.used&&here(o,f)&&(!best||apart(o,f)<apart(o,*best)))best=&f;
   }
   if(!best)continue;
   if(o.gap||o.late){o.blinks=(std::min)(o.blinks+1,mostBlinks);o.steady=0;}
   else if(o.blinks&&++o.steady>=calm){--o.blinks;o.steady=0;}
   best->used=true;o.matched=true;o.mover=o.late=false;o.gap=0;++o.seen;o.last=s.frame;o.seconds=s.seconds;o.roof=roof;o.flags=best->flags;
   o.lo=best->lo;o.hi=best->hi;
   o.set(best->xyz,best->count);
  }
  // Drawn, but not in this read. The shape alone does not say which of
  // several equal objects was left out, so all candidates benefit in turn.
  // The same holds for one drawn in a Present between the last read and this one.
  std::map<Id,int> missed,between;
  for(const auto& m:s.missed)(m.between?between:missed)[name(Kind(m.kind),m.vs,m.ps,m.n,m.instances)]+=int((std::max)(1u,m.instances));
  const View now(s.camera);
  auto left=missed;
  const auto take=[](std::map<Id,int>& from,const Object& o){
   const auto m=from.find(o.id);
   if(m==from.end()||m->second<=0)return false;
   m->second-=int(o.instances);return true;
  };
  std::vector<Object*> open; // not in this read, neither far nor below a hidden storey
  for(auto& o:objects_){
   if(o.matched)continue;
   if(distance2(s.camera,o)>reach*reach){KEEP_LOSS(o,"far");o.dead=true;continue;}
   o.inView=now.any(o.xyz(),o.faces());
   open.push_back(&o);
  }
  // The ones in view use the count up first.
  std::stable_sort(open.begin(),open.end(),[](const Object* a,const Object* b){return a->inView>b->inView;});
  std::vector<Object*> unseen; // in view, and nothing says that the game drew it
  for(auto* o:open){
   const bool late=!(s.missedAll&&o->inView)&&!take(left,*o);
   o->missed=!late||take(between,*o);
   if(!o->missed){if(o->inView)unseen.push_back(o);continue;}
   if(late&&!o->blinks)++s.stats.keptDoubt;
   o->late|=late;o->last=s.frame;o->seconds=s.seconds;
  }
  // The game also skips what stands behind something else, for as long as it
  // does. Such a gap is no evidence. A few objects are looked at per read, the
  // ones which waited longest first, the others stay.
  std::stable_sort(unseen.begin(),unseen.end(),[](const Object* a,const Object* b){return a->looked<b->looked;});
  for(size_t i=0;i<unseen.size();++i){
   auto& o=*unseen[i];
   if(i>=looks){o.covered=true;continue;}
   o.looked=s.frame;o.covered=covered(s,o.xyz(),o.faces(),now);
  }
  std::map<Id,std::unordered_set<uint64_t>> cells;
  for(auto* open_:open){
   auto& o=*open_;
   const bool hidden=roof<o.roof-1.f&&o.lo[1]>roof+2.f;
   const auto group=groups.find(o.id);
   // One draw of several instances holds only those in view, a clipped mesh
   // only the part within reach. Both change their extent with the camera.
   bool batch=!o.exact&&o.instances>1;
   if(!o.exact&&group!=groups.end())for(auto i:group->second){
    float least=0;
    if(!fresh[i].used&&shared(o,fresh[i],least)>0){fresh[i].follows(o);batch=true;}
   }
   if(batch){
    // Keep what the new read has nothing beside.
    auto& taken=cells[o.id];
    if(taken.empty()&&group!=groups.end())for(auto i:group->second)
     for(unsigned t=0;t<fresh[i].count;++t)taken.insert(cell(fresh[i].xyz+size_t(t)*9));
    if(!taken.empty())cut(s,o,"batch-replaced",[&](const float* p){
     const auto h=cell(p);
     for(int k=0;k<27;++k)if(taken.contains(beside(h,k%3-1,k/3%3-1,k/9-1)))return true;
     return false;
    });
    if(o.dead)continue;
    o.inView=o.inView&&now.any(o.xyz(),o.faces());
   }
   const bool evidence=hidden||(!o.missed&&(o.inView?!o.covered:o.passing));
   if(evidence)++o.gap;
   else if(o.missed||!o.inView)o.gap=0;
   if(!o.gap)continue;
   if(!absent(o,s)){s.stats.keptDoubt+=evidence;continue;}
   // The part of a batch out of view had no chance to be drawn.
   if(batch&&!hidden)cut(s,o,"batch-not-drawn",[&](const float* p){return now.triangle(p);});
   else{
    KEEP_LOSS(o,hidden?"floor-hidden":o.inView?"not-drawn":"large-out-of-view");
    remember(o,s);o.dead=true;
   }
   if(o.dead)++s.stats.keptGone;
  }
  unsigned checks=0;
  for(auto& f:fresh){
   if(f.used)continue;
   bool replaced=false;
   std::vector<Object*> turned;
   Object* nearest=nullptr;
   for(auto& o:objects_){
    if(o.matched||!alike(o.id,f.id))continue;
    const bool equal=o.id==f.id;
    float least=0;
    const float part=shared(o,f,least);
    if(part>.6f){replaced=true;f.follows(o);}
    if(o.dead||o.missed||(!o.exact&&(o.instances>1||equal)))continue;
    // Another level of detail in the same place.
    if(part>.6f){KEEP_LOSS(o,"replaced-in-place");f.mover|=equal;o.dead=true;++s.stats.keptGone;continue;}
    if(equal&&least>.015f){turned.push_back(&o);continue;}
    if(equal&&(!nearest||apart(o,f)<apart(*nearest,f)))nearest=&o;
   }
   // An equal object in a place which was empty is a door which turned, or
   // was moved there, possibly from a place out of view. In a place nobody
   // could see before it is just another one of the same kind.
   if(turned.empty()&&(!nearest||replaced))continue;
   if(checks++>=looks||!empty(s,f,!turned.empty()))continue;
   f.mover=true;
   if(turned.empty())turned.push_back(nearest);
   for(auto* o:turned){KEEP_LOSS(*o,"moved");o->dead=true;++s.stats.keptGone;}
  }
  std::erase_if(objects_,[](const Object& o){return o.dead;});
  // What the scene of this read shows of them. One on its way or in a hand is
  // no resting object, and what is too large only covers a gap.
  const auto stays=[&](const Object& o){return !o.matched&&(o.passing?o.shown:o.rests()||!o.mover);};
  // The nearest ones stay when there are too many, those in view first.
  std::vector<std::pair<float,unsigned>> order;
  for(unsigned i=0;i<objects_.size();++i){
   const auto& o=objects_[i];
   if(stays(o))order.push_back({distance2(s.camera,o)+(o.inView&&o.shown?0.f:1e6f),i});
  }
  std::sort(order.begin(),order.end());
  size_t solid=0,leaf=0,land=0;
  for(const auto& [d,i]:order){
   auto& o=objects_[i];
   const bool view=o.inView&&o.shown;
   auto& total=o.id[0]>2?land:o.id[0]==2?leaf:solid;
   const size_t limit=o.id[0]>2?landFaces:o.id[0]==2?(view?leafView:leafFaces):(view?solidView:solidFaces);
   if(total+o.faces()>limit){KEEP_LOSS(o,"budget");o.dead=true;++s.stats.keptFar;}
   else total+=o.faces();
  }
  for(auto& o:objects_){
   if(o.matched){o.shown=true;continue;}
   if(o.dead)continue;
   o.shown=stays(o);
   if(!o.shown){if(o.passing)o.dead=true;continue;}
   auto& dst=array(s.kept,o.id[0]);
   const std::pair<unsigned,unsigned> range{unsigned(dst.size()/9),unsigned(o.faces())};
   dst.insert(dst.end(),o.mesh->begin(),o.mesh->end());
   if(o.flags&1)s.kept.emissive.push_back(range);
   if(o.flags&2)s.kept.lit.push_back(range);
   if(o.flags&4)s.kept.slabs.push_back(range);
   ++s.stats.keptObjects;s.stats.keptTriangles+=range.second;s.stats.keptMissed+=o.missed;
  }
  std::erase_if(objects_,[](const Object& o){return o.dead;});
  std::erase_if(past_,[&](const Past& p){return s.frame-p.frame>past;});
  for(const auto& f:fresh){
   if(f.used||f.count>passingFaces)continue;
   const bool wide=(f.exact||f.instances==1)&&((f.hi[0]-f.lo[0])>extent||(f.hi[1]-f.lo[1])>extent||(f.hi[2]-f.lo[2])>extent);
   Object o;
   o.id=f.id;o.instances=f.instances;o.exact=f.exact;o.flags=f.flags;o.lo=f.lo;o.hi=f.hi;o.roof=roof;
   o.seen=f.seen;o.born=(std::min)(f.born,s.frame);o.last=s.frame;o.seconds=s.seconds;o.matched=o.shown=true;
   o.mover=f.mover;o.passing=wide||f.count>objectFaces||o.id[0]>2;
   o.set(f.xyz,f.count);
   for(auto p=past_.begin();p!=past_.end();++p)
    if(p->id==o.id&&close(p->lo.data(),o.lo.data())&&close(p->hi.data(),o.hi.data())){
     o.blinks=(std::min)(p->blinks+1,mostBlinks);o.seen+=p->seen;o.born=(std::min)(o.born,p->born);
     past_.erase(p);break;
    }
   objects_.push_back(std::move(o));
  }
  looks_[1]=std::move(looks_[0]);looks_[0]={!s.missedAll,s.camera,std::move(missed)};
 }
private:
 void remember(const Object& o,const Snapshot& s){
  if(past_.size()>=64)past_.erase(past_.begin());
  past_.push_back({o.id,o.lo,o.hi,o.seen,o.blinks,o.born,s.frame});
 }
 void forget(){objects_.clear();past_.clear();looks_={};epoch_=0;}
};
} // namespace gather::detail
