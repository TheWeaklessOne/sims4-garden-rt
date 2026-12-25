#pragma once
// Luminous shapes of the static scene as a short list of area lights. The
// triangles of neon, signs, lit panels and running screens are already tagged
// by scene/screen_scene.h. This file joins them into boxes, keeps the 32 that
// matter for the camera and gives each a lasting place for its colour, which
// the graphics card measures in the picture. No Direct3D in here.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <coroutine>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>
#include "../lamps/packet.h"

namespace ts4glow {
using U32=std::uint32_t;
using Vec=std::array<float,3>;
// The processor offers up to Lights candidates. The graphics card keeps the
// first of them that have a colour, so a hidden billboard takes no place. The
// last Leaving places are for shapes that have just left the list. They shine
// on for a moment, half a second is enough for the card to fade them out.
inline constexpr U32 Lights=96,Used=40,Points=32,Slots=256,Leaving=40,LeaveFrames=32;
inline constexpr U32 Flames=4;
inline constexpr U32 litTag=0x204u,screenTag=0x104u,lampTag=1u,fireTag=2u;
// The picture cuts every light off at white. A tube that lights its wall is
// several times brighter than a white sheet beside it, a wide panel or a
// screen is less so.
inline constexpr float brightness=6.f,panelShare=.4f,screenShare=.33f;
// A coloured lamp of the game with a reach of 5 m: strength 1 adds its power at 1 m.
inline constexpr float lampArea=.9f;
// Fire at strength 1. A hearth lights the floor and the chairs before it.
inline constexpr float hearthArea=3.f,candleArea=1.8f;
inline float bulbPower(const ts4lamps::Emitter& e) noexcept {return std::clamp(e.reach/5,.25f,1.25f);}
inline float ballReach(const ts4lamps::Emitter& e) noexcept {return std::clamp(1.5f*e.reach,3.f,8.f);}
// Light of a coloured bulb, 0 for white and warm ones. Their picture stays as it is.
inline float tint(const ts4lamps::Emitter& e) noexcept {
    const float most=std::max({e.r,e.g,e.b}),least=std::min({e.r,e.g,e.b});
    if (!(most>.05f)||e.cosOuter>=0) return 0; // the light of a spot is a cone already
    const float t=std::clamp((1-least/most-.40f)/.25f,0.f,1.f);return t*t*(3-2*t);
}

// A flame is weak and restless. Three slow waves of its own phase, together at
// most 7 %, never let a frame of 16 ms differ by more than a hundredth. All of
// them have a whole number of periods in the 1000 s of the clock.
inline float flicker(const ts4lamps::Emitter& e,float clock) noexcept {
    const float own=e.x*1.7f+e.z*2.9f+e.y*.7f,turn=6.2831853f;
    const auto wave=[&](float rate,float shift) {return std::sin(turn*(std::fmod(clock*rate,1.f)+shift*own));};
    return 1+.032f*wave(.611f,.37f)+.024f*wave(1.373f,.59f)+.014f*wave(2.291f,.83f);
}

// Matches GlowLight of glow.hlsli.
struct alignas(16) Light {
    float centre[3],hu;       // box, longest side first
    float u[3],hv;
    float v[3],hw;
    float area[3],weight;     // silhouette along u, v and their cross product
    float stop;               // a ray ends this far before the shape
    U32 slot;                 // colour memory
    float follow;             // share of a new colour per frame, below 0 a lamp of the game with a given colour, -2 a flame
    U32 fresh;                // the slot belonged to another shape
};
struct alignas(16) Packet {
    U32 count;float strength;U32 flames,pad;
    Light light[Lights];
    float flame[Flames][4]; // middle of the flames in the picture, see glowVeil
};
struct Point {float xyz[3];U32 normal;};
static_assert(sizeof(Light)==80 && sizeof(Packet)==16+80*Lights+16*Flames && sizeof(Point)==16);
static_assert(std::is_trivially_copyable_v<Packet>);

inline float dot(const Vec& a,const Vec& b) noexcept {return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
inline Vec cross(const Vec& a,const Vec& b) noexcept {return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
inline Vec sub(const Vec& a,const Vec& b) noexcept {return {a[0]-b[0],a[1]-b[1],a[2]-b[2]};}
inline float length(const Vec& a) noexcept {return std::sqrt(dot(a,a));}
inline Vec unit(const Vec& a) noexcept {const float n=length(a);return n>1.e-12f?Vec{a[0]/n,a[1]/n,a[2]/n}:Vec{1,0,0};}
inline float ramp(float a,float b,float x) noexcept {const float t=std::clamp((x-a)/(b-a),0.f,1.f);return t*t*(3-2*t);}

// Work that stops by itself when its time for the frame is over.
class Work {
public:
    struct promise_type;
    using Handle=std::coroutine_handle<promise_type>;
    struct promise_type {
        Work get_return_object() {return Work{Handle::from_promise(*this)};}
        std::suspend_always initial_suspend() const noexcept {return {};}
        std::suspend_always final_suspend() const noexcept {return {};}
        void return_void() const noexcept {}
        void unhandled_exception() {throw;}
    };
    Work() noexcept=default;
    explicit Work(Handle h) noexcept:h_(h) {}
    Work(Work&& o) noexcept:h_(std::exchange(o.h_,{})) {}
    Work& operator=(Work&& o) noexcept {std::swap(h_,o.h_);return *this;}
    ~Work() {if (h_) h_.destroy();}
    explicit operator bool() const noexcept {return bool(h_);}
    bool step() {h_.resume();return h_.done();} // true when finished
private:
    Handle h_{};
};

// Whole numbers by key. Emptying it is free, and so is giving the memory back
// because it never does.
class Table {
    struct Cell {std::uint64_t key;U32 value,stamp;};
    struct Free {void operator()(Cell* p) const noexcept {std::free(p);}};
    std::unique_ptr<Cell[],Free> cells;
    size_t mask=0;U32 stamp=0;
public:
    void start(size_t most) {
        size_t n=256;while (n<most+most/3+1) n*=2;
        if (!cells||n>mask+1) {
            // Zero pages come from the system one by one, when they are used.
            cells.reset(static_cast<Cell*>(std::calloc(n,sizeof(Cell))));mask=n-1;stamp=0;
            if (!cells) throw std::bad_alloc();
        }
        if (!++stamp) {std::memset(cells.get(),0,(mask+1)*sizeof(Cell));stamp=1;}
    }
    // The value kept under this key, or null.
    const U32* find(std::uint64_t key) const noexcept {
        for (size_t i=spread(key)&mask;cells[i].stamp==stamp;i=(i+1)&mask) if (cells[i].key==key) return &cells[i].value;
        return nullptr;
    }
    // The first value offered for a key stays.
    U32 keep(std::uint64_t key,U32 value) noexcept {
        size_t i=spread(key)&mask;
        for (;cells[i].stamp==stamp;i=(i+1)&mask) if (cells[i].key==key) return cells[i].value;
        cells[i]={key,value,stamp};return value;
    }
private:
    static size_t spread(std::uint64_t h) noexcept {h=(h^(h>>30))*0xbf58476d1ce4e5b9ull;h=(h^(h>>27))*0x94d049bb133111ebull;return size_t(h^(h>>31));}
};

class List {
public:
    using Clock=std::chrono::steady_clock;
    // For the report. Times are microseconds of the render thread.
    struct Counts {
        U32 faces=0,shapes=0;           // of the list in use
        U32 buildUs=0,buildFrames=0;    // the last finished list
        std::uint64_t builds=0,restarts=0;
        bool pending=false;
    };
private:
    struct Face {Vec a,b,c,normal,middle;float area;std::uint64_t key;U32 tag;};
    struct Node {U32 parent,next,tail;Vec lo,hi;};
    using Dots=std::array<Point,Points>;
    struct Shape {Light light{};U32 tag=0;float area=0,mute=1;int slot=-1;};
    struct Slot {bool used=false,fresh=true;Vec centre{};float area=0,mute=1;U32 tag=0;std::uint64_t last=0;
        Light shown{};float score=0,rgb[3]{};std::uint64_t lit=0;}; // as it was last seen with a weight, for the fade
    // Shapes of one object. A change of the scene rarely touches a sign, so the
    // next list takes nearly all of them from here.
    struct Group {std::uint64_t sum;U32 first,count;};
    // The places of a shape are apart, choosing the best 32 does not read them.
    struct Set {std::vector<Shape> shapes;std::vector<Dots> dots;std::vector<Group> groups;U32 faces=0;};
    static constexpr U32 none=~0u;
    Set now,next;
    std::array<Slot,Slots> slots{};
    std::vector<U32> flames; // rows of the list of this frame
    std::vector<Vec> bulbs; // lamps whose light the game has already added
    std::vector<Vec> hearths; // places of a fire, also after it went out
    // After a loading screen nobody knows yet which shapes are firewood or a
    // lamp shade. They wait for the first lamps of the lot, or for so many
    // frames where there are none.
    static constexpr U32 Patience=240;
    U32 waits=0;
    // Of the list in the making.
    std::vector<Face> faces;
    std::vector<Node> nodes;
    Table table;
    Work job;
    bool wanted=true,collecting=false;
    const float* xyz=nullptr;const U32* tags=nullptr; // valid within one step
    Clock::time_point until{};
    float spent=0;U32 steps=0;
    Counts counts_;

    bool over() const noexcept {return Clock::now()>=until;}
    static Vec corner(const float* p) noexcept {return {p[0],p[1],p[2]};}
    static std::uint64_t mark(const Face& f) noexcept {
        std::uint64_t h=0x9e3779b97f4a7c15ull+f.tag;
        for (const Vec* p:{&f.a,&f.b,&f.c}) for (float x:*p) {U32 bits;std::memcpy(&bits,&x,4);h=(h^bits)*0xff51afd7ed558ccdull;h^=h>>32;}
        return h;
    }
    U32 root(U32 x) noexcept {while (nodes[x].parent!=x) x=nodes[x].parent=nodes[nodes[x].parent].parent;return x;}
    void join(U32 a,U32 b) noexcept {a=root(a);b=root(b);if (a!=b) nodes[std::max(a,b)].parent=std::min(a,b);}
    static std::uint64_t place(const Vec& p,float step,U32 tag) noexcept {
        auto q=[&](float x){return std::uint64_t(std::int64_t(std::floor(x/step+.5f))&0xfffff);};
        return q(p[0])|(q(p[1])<<20)|(q(p[2])<<40)|(std::uint64_t(tag==screenTag)<<60);
    }

    // Smallest box of these faces. The normal side comes from the area, the
    // other two from the edge direction that gives the tightest rectangle.
    Work box(const std::vector<U32>& ids,Light& best,float& total) {
        U32 n=0;
        double m[6]{};
        std::array<Vec,8> edge{};std::array<float,8> size{};
        // Candidates for the long axis are the longest edges of the shape.
        auto offer=[&](const Vec& d) {
            const float len=length(d);if (len<1.e-5f) return;
            const Vec e=unit(d);
            for (size_t k=0;k<edge.size();++k) if (size[k]>0&&std::abs(dot(edge[k],e))>.995f) {
                if (len>size[k]) {size[k]=len;edge[k]=e;}
                return;
            }
            const auto worst=size_t(std::min_element(size.begin(),size.end())-size.begin());
            if (len>size[worst]) {size[worst]=len;edge[worst]=e;}
        };
        total=0;best={};
        for (U32 i:ids) {
            const auto& f=faces[i];const auto& a=f.normal;
            m[0]+=f.area*a[0]*a[0];m[1]+=f.area*a[1]*a[1];m[2]+=f.area*a[2]*a[2];
            m[3]+=f.area*a[0]*a[1];m[4]+=f.area*a[0]*a[2];m[5]+=f.area*a[1]*a[2];
            total+=f.area;
            offer(sub(f.b,f.a));offer(sub(f.c,f.b));offer(sub(f.a,f.c));
            if (!(++n&15)&&over()) co_await std::suspend_always{};
        }
        auto along=[&](const Vec& d) {return float(m[0]*d[0]*d[0]+m[1]*d[1]*d[1]+m[2]*d[2]*d[2]+2*(m[3]*d[0]*d[1]+m[4]*d[0]*d[2]+m[5]*d[1]*d[2]));};
        float volume=1.e30f;Vec side0{},side1{},side2{};
        // Second axis: another long edge, or the direction which the faces turn to least.
        for (size_t k=0;k<edge.size();++k) for (size_t j=0;size[k]>0&&j<=edge.size();++j) {
            const Vec u=edge[k];Vec v{};
            if (j<edge.size()) {if (j==k||!(size[j]>0)) continue;v=edge[j];}
            else {
                const Vec help=std::abs(u[1])<.9f?Vec{0,1,0}:Vec{1,0,0},s=unit(cross(u,help)),t=cross(u,s);
                v=along(s)<along(t)?s:t;
            }
            const float slip=dot(u,v);for (int i=0;i<3;++i) v[size_t(i)]-=slip*u[size_t(i)];
            if (length(v)<.05f) continue;
            v=unit(v);const Vec axis[]={u,v,cross(u,v)};
            float lo[3]={1.e30f,1.e30f,1.e30f},hi[3]={-1.e30f,-1.e30f,-1.e30f};
            for (U32 i:ids) {
                for (const Vec* p:{&faces[i].a,&faces[i].b,&faces[i].c}) for (int a=0;a<3;++a) {
                    const float x=dot(*p,axis[a]);lo[a]=std::min(lo[a],x);hi[a]=std::max(hi[a],x);
                }
                if (!(++n&63)&&over()) co_await std::suspend_always{};
            }
            float h[3];for (int a=0;a<3;++a) h[a]=std::max(.0025f,.5f*(hi[a]-lo[a]));
            const float score=h[0]*h[1]+h[0]*h[2]+h[1]*h[2];
            if (!(score<volume)) continue;
            volume=score;int o[]={0,1,2};std::sort(o,o+3,[&](int a,int b){return h[a]>h[b];});
            Vec c{};for (int a=0;a<3;++a) for (size_t i=0;i<3;++i) c[i]+=.5f*(lo[a]+hi[a])*axis[a][i];
            side0=axis[o[0]];side1=axis[o[1]];side2=cross(side0,side1);
            best.hu=h[o[0]];best.hv=h[o[1]];best.hw=h[o[2]];
            for (size_t i=0;i<3;++i) {best.centre[i]=c[i];best.u[i]=side0[i];best.v[i]=side1[i];}
        }
        // Both walls of a tube point at the viewer once. A silhouette is never
        // larger than the side of the box.
        float area[3]{};
        for (U32 i:ids) {
            const auto& f=faces[i];
            area[0]+=f.area*std::abs(dot(f.normal,side0));area[1]+=f.area*std::abs(dot(f.normal,side1));area[2]+=f.area*std::abs(dot(f.normal,side2));
            if (!(++n&63)&&over()) co_await std::suspend_always{};
        }
        best.area[0]=std::min(area[0],4*best.hv*best.hw);
        best.area[1]=std::min(area[1],4*best.hu*best.hw);
        best.area[2]=std::min(area[2],4*best.hu*best.hv);
    }
    static U32 packNormal(const Vec& n) noexcept {
        auto q=[](float x){return U32(std::lround((std::clamp(x,-1.f,1.f)*.5f+.5f)*1023.f));};
        return q(n[0])|(q(n[1])<<10)|(q(n[2])<<20);
    }
    // One object, whole or cut into parts.
    Work add(std::vector<U32> all) {
        struct Part {std::vector<U32> ids;int depth;};
        std::vector<Part> parts;parts.push_back({std::move(all),0});
        U32 n=0;
        while (!parts.empty()) {
            const Part part=std::move(parts.back());parts.pop_back();
            const auto& ids=part.ids;const U32 tag=faces[ids[0]].tag;
            float total=0;Light e{};
            for (auto measure=box(ids,e,total);!measure.step();) co_await std::suspend_always{};
            if (!(e.hu>0)||total<.0015f) continue;
            // A frame, a letter or a bent tube fills little of its box. Cut it, a
            // strip of any length stays whole.
            const float silhouette=std::max(e.area[2],std::max(e.area[1],e.area[0]));
            const float sheet=4*e.hu*e.hv;
            const bool hollow=e.hv>.12f&&silhouette<.5f*sheet,fat=e.hw>.25f&&e.hu>.5f;
            if (part.depth<4&&ids.size()>3&&(hollow||fat)) {
                const Vec u{e.u[0],e.u[1],e.u[2]},c{e.centre[0],e.centre[1],e.centre[2]};const float mid=dot(u,c);
                std::vector<U32> left,right;left.reserve(ids.size());right.reserve(ids.size());
                for (U32 i:ids) {
                    (dot(faces[i].middle,u)<mid?left:right).push_back(i);
                    if (!(++n&63)&&over()) co_await std::suspend_always{};
                }
                if (!left.empty()&&!right.empty()) {
                    parts.push_back({std::move(right),part.depth+1});parts.push_back({std::move(left),part.depth+1});
                    continue;
                }
            }
            Dots dots;Shape s;s.light=e;s.tag=tag;s.area=total;
            s.light.stop=std::max(.012f,(e.hv<.3f?e.hv:e.hw)+.01f);
            // Evenly spread places where the colour is measured.
            std::vector<float> sum;sum.reserve(ids.size());float run=0;
            for (U32 i:ids) {
                sum.push_back(run+=faces[i].area);
                if (!(++n&63)&&over()) co_await std::suspend_always{};
            }
            for (U32 k=0;k<Points;++k) {
                const float at=(float(k)+.5f)/float(Points)*run;
                const auto& f=faces[ids[size_t(std::min<std::ptrdiff_t>(std::lower_bound(sum.begin(),sum.end(),at)-sum.begin(),std::ptrdiff_t(ids.size())-1))]];
                float a=std::fmod(.5f+float(k)*.7548777f,1.f),b=std::fmod(.5f+float(k)*.5698403f,1.f);
                if (a+b>1) {a=1-a;b=1-b;}
                a=.05f+.85f*a;b=.05f+.85f*b;
                for (size_t j=0;j<3;++j) dots[k].xyz[j]=f.a[j]+a*(f.b[j]-f.a[j])+b*(f.c[j]-f.a[j]);
                dots[k].normal=packNormal(f.normal);
            }
            next.shapes.push_back(s);next.dots.push_back(dots);
        }
    }
    Work make(const U32 count) {
        // The arrays of the scene belong to the caller. Copy what shines first,
        // everything after that needs only the copy.
        next.shapes.clear();next.dots.clear();next.groups.clear();faces.clear();nodes.clear();
        size_t found=0;
        for (U32 i=0;i<count;) {
            for (const U32 e=std::min(count,i+8192);i<e;++i) found+=(tags[i]==litTag)|(tags[i]==screenTag);
            if (over()) co_await std::suspend_always{};
        }
        faces.reserve(found);nodes.reserve(found);
        U32 n=0;
        for (U32 i=0;found&&i<count;++i) {
            if (tags[i]==litTag||tags[i]==screenTag) {
                const float* p=xyz+9ull*i;
                Face f{corner(p),corner(p+3),corner(p+6)};f.tag=tags[i];faces.push_back(f);
                if (!(++n&63)&&over()) co_await std::suspend_always{};
            } else if (!(i&8191)&&over()) co_await std::suspend_always{};
        }
        collecting=false;
        U32 good=0;
        for (U32 i=0;i<faces.size();++i) {
            Face f=faces[i];
            const Vec a=cross(sub(f.b,f.a),sub(f.c,f.a));const float twice=length(a);
            if (twice>1.e-7f&&twice<1.e4f) {
                f.area=.5f*twice;f.normal=unit(a);f.key=mark(f);
                for (size_t k=0;k<3;++k) f.middle[k]=(f.a[k]+f.b[k]+f.c[k])/3;
                faces[good]=f;nodes.push_back({good,none,good,{1.e30f,1.e30f,1.e30f},{-1.e30f,-1.e30f,-1.e30f}});++good;
            }
            if (!(i&7)&&over()) co_await std::suspend_always{};
        }
        faces.resize(good);next.faces=good;
        // Faces that share a corner are one object.
        table.start(3*size_t(good));
        for (U32 i=0;i<good;++i) {
            for (const Vec* p:{&faces[i].a,&faces[i].b,&faces[i].c}) if (const U32 at=table.keep(place(*p,.004f,faces[i].tag),i);at!=i) join(i,at);
            if (!(i&7)&&over()) co_await std::suspend_always{};
        }
        // Small neighbours, such as the bulbs of one sign, share one light.
        for (U32 i=0;i<good;++i) {
            auto& r=nodes[root(i)];
            for (const Vec* p:{&faces[i].a,&faces[i].b,&faces[i].c}) for (size_t k=0;k<3;++k) {r.lo[k]=std::min(r.lo[k],(*p)[k]);r.hi[k]=std::max(r.hi[k],(*p)[k]);}
            if (!(i&7)&&over()) co_await std::suspend_always{};
        }
        table.start(good);
        for (U32 i=0;i<good;++i) {
            if (!(i&7)&&over()) co_await std::suspend_always{};
            if (nodes[i].parent!=i) continue;
            const Vec lo=nodes[i].lo,hi=nodes[i].hi,d=sub(hi,lo);
            if (std::max({d[0],d[1],d[2]})>.35f) continue;
            const Vec c{.5f*(lo[0]+hi[0]),.5f*(lo[1]+hi[1]),.5f*(lo[2]+hi[2])};
            if (const U32 at=table.keep(place(c,.6f,faces[i].tag),i);at!=i) join(i,at);
        }
        // The first face of an object is its root, so a chain keeps the order.
        U32 objects=0;
        for (U32 i=0;i<good;++i) {
            const U32 r=root(i);
            if (r==i) ++objects;
            else {nodes[nodes[r].tail].next=i;nodes[r].tail=i;}
            if (!(i&7)&&over()) co_await std::suspend_always{};
        }
        next.groups.reserve(objects);const auto most=std::max<size_t>(objects+objects/4,now.shapes.size());next.shapes.reserve(most);next.dots.reserve(most);
        table.start(now.groups.size());
        for (U32 i=0;i<now.groups.size();++i) {
            table.keep(now.groups[i].sum,i);
            if (!(i&7)&&over()) co_await std::suspend_always{};
        }
        for (U32 i=0;i<good;++i) {
            if (!(i&7)&&over()) co_await std::suspend_always{};
            if (nodes[i].parent!=i) continue;
            std::uint64_t sum=0;
            for (U32 k=i;k!=none;k=nodes[k].next) {sum+=faces[k].key+1;if (!(++n&63)&&over()) co_await std::suspend_always{};}
            const auto first=U32(next.shapes.size());
            if (const U32* old=table.find(sum)) {
                const Group g=now.groups[*old];
                for (U32 k=0;k<g.count;++k) {next.shapes.push_back(now.shapes[g.first+k]);next.dots.push_back(now.dots[g.first+k]);}
            } else {
                std::vector<U32> ids;
                for (U32 k=i;k!=none;k=nodes[k].next) {ids.push_back(k);if (!(++n&63)&&over()) co_await std::suspend_always{};}
                for (auto part=add(std::move(ids));!part.step();) co_await std::suspend_always{};
            }
            next.groups.push_back({sum,first,U32(next.shapes.size())-first});
        }
    }
public:
    List()=default;
    List(const List&)=delete;
    List& operator=(const List&)=delete;
    size_t size() const noexcept {return now.shapes.size();}
    const Light& light(size_t i) const noexcept {return now.shapes[i].light;}
    Counts counts() const noexcept {auto c=counts_;c.faces=now.faces;c.shapes=U32(now.shapes.size());c.pending=wanted||job;return c;}
    // A jump of the camera starts a new scene of the same lot. Its lamps and
    // hearths stay where they are.
    void forget(bool world=true) noexcept {
        job={};collecting=false;wanted=true;
        if (world) {bulbs.clear();hearths.clear();waits=Patience;}
        slots.fill({});now.shapes.clear();now.dots.clear();now.groups.clear();now.faces=0;
    }

    // Once per frame. A new scene starts a new list, which grows until the
    // given time and takes over when it is complete. The former one shines
    // meanwhile. The arrays are only read during the call. A list that has its
    // copy of the scene is finished first, so constant changes cannot stop it.
    void advance(const float* p,const U32* t,U32 count,bool changed,Clock::time_point end) {
        wanted|=changed;
        if (collecting&&changed) {job={};collecting=false;++counts_.restarts;}
        if (!job) {
            if (!wanted) return;
            job=make(count);wanted=false;collecting=true;spent=0;steps=0;
        }
        const auto start=Clock::now();
        xyz=p;tags=t;until=end;
        bool done=false;
        try {done=job.step();} catch (...) {job={};collecting=false;wanted=true;throw;}
        spent+=std::chrono::duration<float,std::micro>(Clock::now()-start).count();++steps;
        if (!done) return;
        job={};std::swap(now,next);
        ++counts_.builds;counts_.buildUs=U32(spent);counts_.buildFrames=steps;
    }
    // The whole list at once, for tests.
    void build(const float* p,const U32* t,U32 count) {
        const auto before=counts_.builds;bool changed=true;
        while (counts_.builds==before||wanted||job) {advance(p,t,count,changed,Clock::time_point::max());changed=false;}
    }

    // Fills one frame. lit scales neon and lit panels, a running screen keeps
    // its light by day. Returns the number of lights with any weight.
    // view holds the camera rows (x, y, z, w of clip space), or null. bulb and
    // bulbCount are all lamps of the lot, or null for those of the packet.
    U32 pack(const float* eye,const ts4lamps::Packet* lamps,std::uint64_t frame,float strength,float lit,Packet& out,Point* points,
             const float* view=nullptr,const ts4lamps::Emitter* bulb=nullptr,U32 bulbCount=0,float fire=0,float clock=0) {
        // Fire does not depend on the strength of neon. Alone it has the scale of strength 1.
        const bool neon=strength>0;const float scale=neon?strength:1;
        out.count=0;out.strength=scale*brightness;out.flames=out.pad=0;std::memset(out.flame,0,sizeof(out.flame));
        if (!bulb||!bulbCount) {bulb=lamps?lamps->emitters:nullptr;bulbCount=lamps?std::min(lamps->count,ts4lamps::Capacity):0;}
        if (bulbCount) waits=0;else if (waits) --waits;
        if (!neon&&!(fire>0)) return 0;
        for (U32 i=0;i<bulbCount;++i) {
            const auto& e=bulb[i];const Vec p{e.x,e.y,e.z};
            const bool fires=ts4lamps::burns(e);
            if (!fires&&(e.inner<0||e.cosOuter<-2.5f)) continue; // windows
            auto& known=fires&&e.dx>0?hearths:bulbs;
            bool old=false;for (const auto& b:known) {const Vec d=sub(b,p);old|=dot(d,d)<.01f;}
            if (!old&&known.size()<1024) known.push_back(p);
        }
        struct Rank {float score;U32 id;};
        std::vector<Rank> rank;rank.reserve(now.shapes.size()+bulbCount);
        // How far outside of the picture a ball is, in metres. Its light reaches
        // the things in the picture only from nearby.
        const auto outside=[&](const Vec& c,float radius) {
            if (!view) return 0.f;
            const Vec d{c[0]-eye[0],c[1]-eye[1],c[2]-eye[2]};float most=0;
            const Vec x{view[0],view[1],view[2]},y{view[4],view[5],view[6]},w{view[12],view[13],view[14]};
            for (int k=0;k<5;++k) {
                Vec n=w;const Vec& s=k<2?x:y;
                if (k<4) for (size_t i=0;i<3;++i) n[i]+=k&1?s[i]:-s[i];
                const float size=length(n);if (size>1.e-6f) most=std::max(most,-dot(d,n)/size-radius);
            }
            return most;
        };
        const auto within=[&](float out) {return 1-.98f*ramp(4,9,out);};
        if (neon) for (U32 i=0;i<now.shapes.size();++i) {
            const auto& e=now.shapes[i].light;const Vec d{eye[0]-e.centre[0],eye[1]-e.centre[1],eye[2]-e.centre[2]};
            const Vec u{e.u[0],e.u[1],e.u[2]},v{e.v[0],e.v[1],e.v[2]},w=cross(u,v);
            const float a=std::max(0.f,std::abs(dot(d,u))-e.hu),b=std::max(0.f,std::abs(dot(d,v))-e.hv),c=std::max(0.f,std::abs(dot(d,w))-e.hw);
            const float d2=a*a+b*b+c*c;
            // A billboard of 400 square metres lights a wall 2 m away no more
            // than its nearest few. The rest must not crowd out a sign.
            const float power=std::min(4.f,length(Vec{e.area[0],e.area[1],e.area[2]}));
            if (d2<45*45) rank.push_back({power*within(outside({e.centre[0],e.centre[1],e.centre[2]},e.hu+e.hv))*(1-ramp(30,45,std::sqrt(d2)))/std::max(d2,9.f),i});
        }
        const U32 shapeCount=U32(now.shapes.size());
        flames.clear();
        for (U32 i=0;i<bulbCount;++i) if (ts4lamps::burns(bulb[i])) flames.push_back(i);
        // Flames of hearths, the nearest ones first.
        std::vector<Rank> first;
        for (const U32 i:flames) {
            const auto& e=bulb[i];const Vec c{e.x,e.y+.1f,e.z},d{eye[0]-c[0],eye[1]-c[1],eye[2]-c[2]};
            if (e.dx>0&&dot(d,d)<45*45&&!(outside(c,1.2f)>0)) first.push_back({dot(d,d),i});
        }
        std::sort(first.begin(),first.end(),[](const Rank& a,const Rank& b){return a.score!=b.score?a.score<b.score:a.id<b.id;});
        for (;out.flames<std::min<size_t>(first.size(),Flames);++out.flames) {
            const auto& e=bulb[first[out.flames].id];float* to=out.flame[out.flames];to[0]=e.x;to[1]=e.y+.1f;to[2]=e.z;to[3]=1;
        }
        // The lamp in a candle is as warm as a coloured one, it shines as a flame only.
        const auto flame=[&](const ts4lamps::Emitter& e) {
            for (const U32 i:flames) {const auto& f=bulb[i];if (std::abs(f.x-e.x)+std::abs(f.z-e.z)<.05f&&std::abs(f.y-e.y)<.6f) return true;}
            return false;
        };
        if (fire>0) for (const U32 i:flames) {
            const auto& e=bulb[i];const Vec c{e.x,e.y,e.z},d{eye[0]-e.x,eye[1]-e.y,eye[2]-e.z};
            const float d2=dot(d,d);
            if (d2<45*45&&!(outside(c,e.reach)>0)) rank.push_back({std::max({e.r,e.g,e.b})*(1-ramp(30,45,std::sqrt(d2)))/std::max(d2,9.f),shapeCount+i});
        }
        if (neon&&lit>0) for (U32 i=0;i<bulbCount;++i) {
            const auto& e=bulb[i];const float share=e.inner<0||e.cosOuter<-2.5f||flame(e)?0:tint(e);const Vec c{e.x,e.y,e.z},d{eye[0]-e.x,eye[1]-e.y,eye[2]-e.z};
            const float d2=dot(d,d);
            // All of its light outside of the picture is no light at all.
            if (share>0&&d2<45*45&&!(outside(c,ballReach(e))>0)) rank.push_back({share*bulbPower(e)*(1-ramp(30,45,std::sqrt(d2)))/std::max(d2,9.f),shapeCount+i});
        }
        const auto keep=std::min<size_t>(rank.size(),Lights-Leaving);
        std::partial_sort(rank.begin(),rank.begin()+std::ptrdiff_t(std::min(rank.size(),keep+1)),rank.end(),[](const Rank& a,const Rank& b){return a.score!=b.score?a.score>b.score:a.id<b.id;});
        const float after=rank.size()>keep?rank[keep].score:0;
        U32 active=0;
        for (size_t k=0;k<keep;++k) {
            if (rank[k].id>=shapeCount) {
                const auto& b=bulb[rank[k].id-shapeCount];const Vec c{b.x,b.y,b.z};
                const bool burning=b.inner<0;const U32 kind=burning?fireTag:lampTag;
                int at=-1,oldest=0;
                for (int i=0;i<int(Slots);++i) {
                    const auto& q=slots[i];const Vec d=sub(q.centre,c);
                    if (q.used&&q.tag==kind&&dot(d,d)<.0225f) {at=i;break;}
                    if (!q.used?slots[oldest].used:slots[oldest].used&&q.last<slots[oldest].last) oldest=i;
                }
                if (at<0) {at=oldest;slots[at]={true,true,c,0,1,kind,frame};}
                auto& q=slots[size_t(at)];q.last=frame;q.centre=c;
                Light e{};for (size_t i=0;i<3;++i) e.centre[i]=c[i];
                e.u[0]=e.v[1]=1;e.hu=e.hv=e.hw=.05f;
                e.area[0]=lampArea*bulbPower(b);e.area[1]=ballReach(b);
                const float edge=after>0?ramp(after,after*1.5f,rank[k].score):1.f;
                e.weight=tint(b)*lit*edge;
                if (burning) {e.area[0]=(b.dx>0?hearthArea:candleArea)*fire/scale*flicker(b,clock);e.area[1]=b.reach;e.weight=edge;}
                e.slot=U32(at);e.follow=burning?-2.f:-1.f;e.fresh=q.fresh;q.fresh=false;
                out.light[k]=e;active+=e.weight>0;
                points[size_t(k)*Points]={{b.r,b.g,b.b},0};
                if (e.weight>0) {q.shown=e;q.score=rank[k].score;q.rgb[0]=b.r;q.rgb[1]=b.g;q.rgb[2]=b.b;q.lit=frame;}
                continue;
            }
            auto& s=now.shapes[rank[k].id];const auto& e=s.light;const Vec c{e.centre[0],e.centre[1],e.centre[2]};
            // The light of a lamp shade is in the light map of the game already.
            bool lamp=s.tag==litTag&&waits;
            if (s.tag==litTag) for (const auto& b:bulbs) {
                const Vec d=sub(b,c),u{e.u[0],e.u[1],e.u[2]},v{e.v[0],e.v[1],e.v[2]},w=cross(u,v);
                lamp|=std::abs(dot(d,u))<e.hu+.3f&&std::abs(dot(d,v))<e.hv+.3f&&std::abs(dot(d,w))<e.hw+.3f;
            }
            // Firewood, logs and the grate of a hearth are drawn with the program
            // of neon as well. The flame is their light, a list row of its own.
            // A sign above the mantelpiece stays a sign.
            if (s.tag==litTag&&!lamp) for (const auto& b:hearths) {
                const Vec d=sub(b,c),u{e.u[0],e.u[1],e.u[2]},v{e.v[0],e.v[1],e.v[2]},w=cross(u,v);
                const Vec gap{std::max(0.f,std::abs(dot(d,u))-e.hu),std::max(0.f,std::abs(dot(d,v))-e.hv),std::max(0.f,std::abs(dot(d,w))-e.hw)};
                lamp|=dot(gap,gap)<1.2f*1.2f&&c[1]<b[1]+.9f;
            }
            if (s.slot<0) {
                int oldest=0;
                for (int i=0;i<int(Slots);++i) {
                    const auto& q=slots[i];const Vec d=sub(q.centre,c);
                    if (q.used&&q.tag==s.tag&&dot(d,d)<.0225f&&q.area<1.25f*s.area&&s.area<1.25f*q.area) {s.slot=i;break;}
                    if (!q.used?slots[oldest].used:slots[oldest].used&&q.last<slots[oldest].last) oldest=i;
                }
                if (s.slot<0) {s.slot=oldest;slots[oldest]={true,true,c,s.area,lamp?0.f:1.f,s.tag,frame};}
            }
            auto& q=slots[size_t(s.slot)];
            if (!q.used||q.tag!=s.tag||length(sub(q.centre,c))>.16f) q={true,true,c,s.area,lamp?0.f:1.f,s.tag,frame}; // evicted meanwhile
            q.last=frame;
            q.mute=std::clamp(q.mute+(lamp?-1.f:1.f)/40.f,0.f,1.f);
            auto& to=out.light[k];to=e;
            const float edge=after>0?ramp(after,after*1.5f,rank[k].score):1.f;
            to.weight=edge*q.mute*(s.tag==screenTag?screenShare:lit*(1-(1-panelShare)*ramp(.25f,1.f,e.hv)));
            to.slot=U32(s.slot);to.fresh=q.fresh;to.follow=s.tag==screenTag?1.f/24.f:1.f/12.f;
            q.fresh=false;
            active+=to.weight>0;
            if (to.weight>0) {q.shown=to;q.score=rank[k].score;q.lit=frame;}
            std::memcpy(points+size_t(k)*Points,now.dots[rank[k].id].data(),sizeof(Dots));
        }
        out.count=U32(keep);
        // A mesh that is streamed in again, a lamp that the script has skipped
        // once: what is gone for a few frames must not blink.
        std::array<Rank,Leaving> gone{};U32 left=0;
        for (U32 i=0;i<Slots;++i) {
            const auto& q=slots[i];
            if (!q.used||!q.lit||q.last==frame||frame-q.lit>LeaveFrames||q.shown.slot!=i) continue;
            if (!(lit>0)&&q.tag!=screenTag&&q.tag!=fireTag) continue;
            if (q.tag==fireTag&&!(fire>0)) continue;
            if ((q.tag==lampTag||q.tag==fireTag)&&outside(q.centre,q.shown.area[1])>0) continue;
            Rank r{q.score,i};
            for (U32 k=0;k<left;++k) if (r.score>gone[k].score) std::swap(r,gone[k]);
            if (left<Leaving) gone[left++]=r;
        }
        for (U32 k=0;k<left;++k) {
            const auto& q=slots[gone[k].id];const auto at=out.count++;
            out.light[at]=q.shown;out.light[at].weight=0;out.light[at].fresh=0;
            const bool given=q.tag==lampTag||q.tag==fireTag;
            // Its colour is not measured any more, these places are in the eye.
            for (U32 j=0;j<Points;++j) points[size_t(at)*Points+j]={{given?q.rgb[0]:eye[0],given?q.rgb[1]:eye[1],given?q.rgb[2]:eye[2]},0};
            ++active;
        }
        return active;
    }
};
} // namespace ts4glow
