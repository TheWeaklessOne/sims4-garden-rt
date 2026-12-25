#pragma once
#include "packet.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ts4lamps {
namespace ipc {
// Local, process-scoped message pipe. Both ends are nonblocking. Each
// response echoes a recent request, so no wall-clock synchronization is needed.
// Version names the meaning of the emitters. Raise it here and in
// garden_lamps.py together. A script of another version closes the pipe on the
// foreign magic or fails coherent(), then only the lamp term stays off.
inline constexpr U32 Version=3, Magic=0x004d4c47u|(U32('0')+Version)<<24, Size=16384, Limit=128, Timeout=900;
struct Request { U32 magic,pid,cookie,pulse; };
struct Status {
    U32 sequence,cookie,pulse,generation,count;
    float night;
    U32 surveyed,off,unknownAuto,unmapped,pending,errors,outside,overflow,phase,version;
};
struct Snapshot { Status info; Emitter items[Limit]; };
static_assert(offsetof(Snapshot,items)==64 && sizeof(Snapshot)<=Size);

inline void name(wchar_t (&value)[80]) noexcept {
    swprintf_s(value,L"\\\\.\\pipe\\TS4GardenLampsV2_%lu",GetCurrentProcessId());
}
inline bool valid(const Emitter& e) noexcept {
    // All comparisons fail closed for NaNs. Never trust a count, extent,
    // direction or bit index obtained from the shared mapping.
    const float axis=e.dx*e.dx+e.dy*e.dy+e.dz*e.dz;
    const bool cone=(e.cosOuter==-2.f && axis==0 && e.cosInner==0) ||
        (e.cosOuter>=0 && e.cosInner<=1 && e.cosInner>e.cosOuter && axis>.99f && axis<1.01f);
    U32 room=0;
    for (U32 mask:e.rooms) room|=mask;
    return room && std::abs(e.x)<32768 && std::abs(e.y)<32768 && std::abs(e.z)<32768 &&
           e.reach>=.5f && e.reach<=12.f && e.inner>=0 && e.inner<e.reach &&
           e.r>=0 && e.r<=4 && e.g>=0 && e.g<=4 && e.b>=0 && e.b<=4 &&
           e.r+e.g+e.b>.001f && cone && e.bottom<=e.y && e.top>=e.y &&
           e.top-e.bottom>=.1f && e.top-e.bottom<=8.f && e.stop>=.04f && e.stop<=.40f;
}
inline bool coherent(const Status& s,U32 cookie,U32 now) noexcept {
    return s.sequence && !(s.sequence&1u) && s.cookie==cookie && now-s.pulse<=Timeout &&
           s.version==Version && s.phase==1 && s.generation && s.count<=Limit && s.night>=0 && s.night<=1;
}

// The places of the packet. A source keeps its place while it is chosen. It
// comes and goes in half a second, whatever the reason: the camera, a switch,
// build mode, a script that says nothing. One that leaves keeps its last row
// and its place until it is dark, a new one waits for that.
// No heap, all of it is a few products per source.
class Places {
    struct Place { Emitter e; float shown; bool used,stays,window; };
    struct Choice { float rank; U32 index; int held; };
    std::array<Place,Capacity> at_{};
    bool waiting_=false;
    // By day the nearest windows compete with the lamps, as if they were half
    // as far again. The other ones take the places that lamps leave free.
    static constexpr U32 Near=8;
    static constexpr float Beside=2.25f;
    int find(const Emitter& e,bool window,U32 taken) const noexcept {
        for (U32 i=0;i<Capacity;++i) {
            const auto& p=at_[i];
            if (p.used && p.window==window && !(taken>>i&1u) && std::abs(p.e.x-e.x)<.03f &&
                std::abs(p.e.y-e.y)<.03f && std::abs(p.e.z-e.z)<.03f) return int(i);
        }
        return -1;
    }
    // The one that has a place already wins against an equal one.
    float ranked(float rank,int held) const noexcept {return held>=0 && at_[size_t(held)].stays?.72f*rank-1.f:rank;}
    static bool before(const Choice& a,const Choice& b) noexcept {return a.rank<b.rank || (a.rank==b.rank && a.index<b.index);}
public:
    void clear() noexcept {at_={};waiting_=false;}
    // Nothing new is known. All of them go.
    void release() noexcept {for (auto& p:at_) p.stays=false;waiting_=false;}
    bool waiting() const noexcept {return waiting_;}
    bool moving() const noexcept {
        bool any=waiting_;
        for (const auto& p:at_) any|=p.used && (p.stays?p.shown<1:true);
        return any;
    }
    void choose(const Snapshot& snap,const float* cam,float windows) noexcept {
        if (!cam || !snap.info.count || snap.info.count>Limit) return release();
        for (U32 i=0;i<3;i++) if (!(std::abs(cam[i])<32768)) return release();
        std::array<Choice,Limit> list,panes;
        U32 count=0,open=0,taken=0;
        const float norm2=cam[32]*cam[32]+cam[33]*cam[33]+cam[34]*cam[34];
        const bool project=norm2>.99f && norm2<1.01f;
        for (U32 i=0;i<snap.info.count;i++) {
            const auto& e=snap.items[i];
            const bool lamp=valid(e);
            if (!lamp && !(windows>0 && windows<=1 && e.inner<0 && pane(e))) continue;
            const float x=e.x-cam[0],y=e.y-cam[1],z=e.z-cam[2],d2=x*x+y*y+z*z;
            const int held=find(e,!lamp,taken);
            const float most=lamp?144.f:held>=0?63.f:60.f;
            if (d2>most*most) continue;
            float rank=d2;
            if (lamp && project) {
                const float w=x*cam[32]+y*cam[33]+z*cam[34];
                const float behind=(std::max)(0.f,-w-e.reach);
                // Do not discard sources behind the camera. They still illuminate
                // a receiver at the near plane if the player backs up to a light.
                rank+=behind*behind*8.f;
            }
            if (held>=0) taken|=1u<<held;
            (lamp?list[count++]:panes[open++])={ranked(rank,held),i,held};
        }
        if (open>Near) std::partial_sort(panes.begin(),panes.begin()+Near,panes.begin()+open,before);
        for (U32 i=0;i<open;i++) {
            panes[i].rank=i<Near?Beside*panes[i].rank:panes[i].rank+1.e6f;
            list[count++]=panes[i];
        }
        if (count>Capacity) {
            std::partial_sort(list.begin(),list.begin()+Capacity,list.begin()+count,before);
            count=Capacity;
            // Producer order keeps ties stable when the camera moves.
            std::sort(list.begin(),list.begin()+count,[](const Choice& a,const Choice& b){return a.index<b.index;});
        }
        release();
        for (U32 i=0;i<count;i++) if (list[i].held>=0) {
            auto& p=at_[size_t(list[i].held)];
            p.e=snap.items[list[i].index];p.stays=true;
        }
        U32 next=0;
        for (U32 i=0;i<count;i++) if (list[i].held<0) {
            while (next<Capacity && at_[next].used) ++next;
            if (next==Capacity) {waiting_=true;break;}
            const auto& e=snap.items[list[i].index];
            at_[next]={e,0.f,true,true,e.inner<0};
        }
    }
    void step(float by) noexcept {
        for (auto& p:at_) {
            if (!p.used) continue;
            p.shown=(std::clamp)(p.shown+(p.stays?by:-by),0.f,1.f);
            if (!p.stays && p.shown<=0) p.used=false;
        }
    }
    // The grid and room masks are world-locked during a pan or a resolution
    // change. windows scales the light of all windows.
    void fill(Packet& out,const Status& info,float strength,float windows) const noexcept {
        out={};
        if (!(strength>0 && strength<=1)) return;
        out.lowerX=out.lowerY=out.lowerZ=1.e6f;
        out.upperX=out.upperY=out.upperZ=-1.e6f;
        U32 count=0;
        for (const auto& p:at_) {
            if (!p.used || p.shown<=0) continue;
            auto& e=out.emitters[count];
            e=p.e;
            // The shader compares the light of a source with the measured light,
            // which can hide the last part of a straight line.
            float share=p.shown*p.shown;
            if (p.window) {
                e.inner=-e.inner-2.f;e.cosOuter=-3.f;
                share*=windows;
                if (!(share>0)) continue;
                ++out.windows;
            }
            e.r*=share;e.g*=share;e.b*=share;
            out.lowerX=(std::min)(out.lowerX,e.x-e.reach);
            out.lowerY=(std::min)(out.lowerY,e.bottom);
            out.lowerZ=(std::min)(out.lowerZ,e.z-e.reach);
            out.upperX=(std::max)(out.upperX,e.x+e.reach);
            out.upperY=(std::max)(out.upperY,e.top);
            out.upperZ=(std::max)(out.upperZ,e.z+e.reach);
            ++count;
        }
        if (!count) {out={};return;}
        out.count=count; out.strength=strength; out.night=info.night;
        out.generation=info.generation;
        out.originX=out.lowerX-.02f; out.originZ=out.lowerZ-.02f;
        const float step=(std::max)((out.upperX-out.originX+.02f)/GridWidth,
                                    (out.upperZ-out.originZ+.02f)/GridHeight);
        out.invStep=1.f/step;
        auto cell=[&](float v,float base,U32 cells){
            return (std::min)(cells-1,U32((std::max)(0.f,(v-base)*out.invStep)));
        };
        for (U32 i=0;i<count;i++) {
            const auto& e=out.emitters[i];
            U32 x0=cell(e.x-e.reach-.005f,out.originX,GridWidth);
            U32 x1=cell(e.x+e.reach+.005f,out.originX,GridWidth);
            U32 z0=cell(e.z-e.reach-.005f,out.originZ,GridHeight);
            U32 z1=cell(e.z+e.reach+.005f,out.originZ,GridHeight);
            for (U32 z=z0;z<=z1;z++) for (U32 x=x0;x<=x1;x++) out.grid[z][x]|=1u<<i;
        }
    }
};
} // namespace ipc

class Reader {
    HANDLE pipe_=INVALID_HANDLE_VALUE;
    ipc::Snapshot source_{},incoming_{};
    ipc::Places places_;
    ipc::Status told_{}; // of the last valid message
    Packet packet_{};
    U32 cookie_=0,lastRead_=0,lastPulse_=0,nextOpen_=0,nextPoll_=0;
    // Lamps grow old by frames. A frame counts for a tenth of a second at most:
    // while the game stands still, the script cannot answer either.
    static constexpr U32 LongestFrame=100,Away=10000;
    U32 clock_=1;
    std::uint64_t epoch_=0;
    float lastEye_[3]{},lastForward_[3]{};
    float windows_=0;
    bool heard_=false; // the last read found a valid message
    unsigned accepted_=0,torn_=0,invalid_=0,expired_=0,refused_=0;
    const char* status_="off";

    bool open(U32 now) noexcept {
        if (pipe_!=INVALID_HANDLE_VALUE) return true;
        if (nextOpen_ && LONG(now-nextOpen_)<0) return false;
        nextOpen_=now+2000;
        wchar_t key[80];
        ipc::name(key);
        pipe_=CreateNamedPipeW(key,PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_NOWAIT|PIPE_REJECT_REMOTE_CLIENTS,
            1,4096,4*ipc::Size,0,nullptr);
        return pipe_!=INVALID_HANDLE_VALUE;
    }
    void disconnect() noexcept {
        if (pipe_!=INVALID_HANDLE_VALUE) DisconnectNamedPipe(pipe_);
        // A script that hangs up before its first answer does not know our magic.
        if (cookie_ && lastPulse_ && !source_.info.sequence) ++refused_;
        cookie_=0;lastPulse_=0;source_.info={};
    }
    bool receive(U32 now) noexcept {
        if (nextPoll_ && LONG(now-nextPoll_)<0) return false;
        nextPoll_=now+24;
        bool initial=!cookie_;
        if (initial) {
            if (!ConnectNamedPipe(pipe_,nullptr)) {
                DWORD err=GetLastError();
                if (err==ERROR_PIPE_LISTENING) return false;
                if (err!=ERROR_PIPE_CONNECTED) {disconnect();return false;}
            }
            ULONG client=0;
            if (!GetNamedPipeClientProcessId(pipe_,&client) || client!=GetCurrentProcessId()) {
                disconnect();
                return false;
            }
            LARGE_INTEGER tick{};QueryPerformanceCounter(&tick);
            cookie_=U32(tick.QuadPart)|1u;
        }
        bool changed=false;
        for (int i=0;i<4;i++) {
            DWORD bytes=0;
            if (!ReadFile(pipe_,&incoming_,sizeof(incoming_),&bytes,nullptr)) {
                if (GetLastError()!=ERROR_NO_DATA) {disconnect();return false;}
                break;
            }
            const auto& s=incoming_.info;
            if (bytes<sizeof(s) || s.count>ipc::Limit || bytes!=sizeof(s)+sizeof(Emitter)*s.count) {
                ++torn_;source_.info={};
                continue;
            }
            // A script that has stumbled once goes on in a moment. What it said
            // before stays valid for the usual time.
            if (s.phase==3 && ipc::coherent(source_.info,cookie_,now)) {++invalid_;continue;}
            std::memcpy(&source_,&incoming_,bytes);
            if (ipc::coherent(s,cookie_,now)) {changed=true;++accepted_;}
            else if (s.phase==1) ++invalid_;
        }
        if (initial || now-lastPulse_>=80)
        {
            ipc::Request req{ipc::Magic,GetCurrentProcessId(),cookie_,now};
            DWORD sent=0;
            if (!WriteFile(pipe_,&req,sizeof(req),&sent,nullptr) || sent!=sizeof(req)) {
                disconnect();return false;
            }
            lastPulse_=now;
        }
        return changed;
    }
    const Packet* stop(const char* reason) noexcept {
        packet_.count=0;places_.clear();heard_=false;
        status_=reason;
        return nullptr;
    }
    // Null while the last message holds.
    const char* silence(U32 now) noexcept {
        if (!cookie_ || !source_.info.sequence) return refused_>2 && !accepted_?"script-version":"waiting";
        const auto& info=source_.info;
        if (info.version!=ipc::Version) return "script-version";
        if (!ipc::coherent(info,cookie_,now)) {
            if (info.cookie!=cookie_) return "waiting";
            if (now-info.pulse>ipc::Timeout) {
                if (heard_) ++expired_;
                return "expired";
            }
            return info.phase==2?"inactive":"bad-message";
        }
        return info.count?nullptr:"no-sources";
    }
public:
    Reader() noexcept=default;
    Reader(const Reader&)=delete;
    Reader& operator=(const Reader&)=delete;
    ~Reader() noexcept {reset();}
    void reset() noexcept {
        if (pipe_!=INVALID_HANDLE_VALUE) CloseHandle(pipe_);
        pipe_=INVALID_HANDLE_VALUE;
        cookie_=lastRead_=lastPulse_=nextOpen_=nextPoll_=0;epoch_=0;
        source_.info={}; packet_.count=0;places_.clear();heard_=false;
        status_="off";
    }

    // Render-thread operation: no file I/O, waits, heap allocations or GPU
    // readbacks. The returned pointer is borrowed until the next read/reset.
    // fires keeps the exchange going without any lamp shadows.
    const Packet* read(const float* cam,std::uint64_t epoch,float strength,bool fires=false,float windows=0) noexcept {
        if (!(strength>0 && strength<=1) && !fires) {
            if (pipe_!=INVALID_HANDLE_VALUE) reset();
            return nullptr;
        }
        if (!cam || !epoch) {
            if (pipe_!=INVALID_HANDLE_VALUE) reset();
            return stop("no-scene");
        }
        const U32 tick=GetTickCount(),gap=lastRead_?tick-lastRead_:0;
        lastRead_=tick?tick:1;
        clock_+=(std::min)(gap,LongestFrame);
        if (!clock_) clock_=1;
        const U32 now=clock_;
        // Nobody has asked for a long time, another lot may be there.
        if (cookie_ && gap>Away) {disconnect();places_.clear();packet_.count=0;}
        bool changed=false;
        const char* quiet="ipc-unavailable";
        if (open(now)) {changed=receive(now);quiet=silence(now);}
        if (quiet) {
            // The last ones fade. Without them there is nothing to do.
            changed=false;heard_=false;
            places_.release();
            if (!packet_.count) return stop(quiet);
        } else {
            changed|=!heard_ || places_.waiting() || epoch_!=epoch || windows!=windows_;
            if (source_.info.count>Capacity) {
                float motion=0;
                for (U32 i=0;i<3;i++) {
                    float d=cam[i]-lastEye_[i],r=cam[32+i]-lastForward_[i];
                    motion+=d*d+16.f*r*r;
                }
                changed|=motion>.25f;
            }
            heard_=true;told_=source_.info;
        }
        // Capture epochs also advance on camera cuts. Revalidate geometry
        // locality on each one, without inventing a light from a previous upload.
        if (changed) {
            places_.choose(source_,cam,windows);
            windows_=windows;
            std::copy_n(cam,3,lastEye_);std::copy_n(cam+32,3,lastForward_);
            epoch_=epoch;
        }
        if (changed || strength!=packet_.strength || (gap && places_.moving())) {
            places_.step(float((std::min)(gap,LongestFrame))/500.f); // half a second to come or go
            places_.fill(packet_,told_,strength,windows_);
        }
        if (!packet_.count) {status_=quiet?quiet:"no-local-sources";return nullptr;}
        status_=quiet?quiet:"ready";
        return &packet_;
    }
    // All rows of the last read, fires among them. By day they are there without
    // a packet of lamps, which is why only a caller with fires gets them then.
    const Emitter* all(U32& count,bool fires=false) const noexcept {
        count=packet_.count||(fires&&heard_)?source_.info.count:0;
        return count?source_.items:nullptr;
    }
    // Burning flames in that list, and whether the clock of the game stands.
    U32 fires(bool* still=nullptr) const noexcept {
        U32 n=0;
        if (heard_) for (U32 i=0;i<source_.info.count;++i) if (const auto& e=source_.items[i];burns(e)) {++n;if (still) *still=e.dz==1.f;}
        return n;
    }
    void report(std::FILE* fp) const noexcept {
        if (!fp) return;
        const auto& s=source_.info;
        std::fprintf(fp,"lamps status=%s survey=%u on=%u selected=%u off=%u autoUnknown=%u "
            "noModel=%u pending=%u errors=%u outside=%u overflow=%u night=%.3f gain=%.3f "
            "generation=%u packets=%u torn=%u invalid=%u expired=%u protocol=%u refused=%u fires=%u windows=%u\n",
            status_,s.surveyed,s.count,packet_.count,s.off,s.unknownAuto,s.unmapped,s.pending,
            s.errors,s.outside,s.overflow,s.night,packet_.count?packet_.strength:0.f,
            s.generation,accepted_,torn_,invalid_,expired_,ipc::Version,refused_,fires(),packet_.windows);
    }
};
} // namespace ts4lamps
