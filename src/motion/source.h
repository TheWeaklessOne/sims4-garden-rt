#pragma once

// Include after frame/guide.h. Keep the vote snapshot local to one invocation
// (never cache game DSV references across resize / shutdown).
#include "replay.h"
#include <vector>

namespace ts4motion {
class Source final : public Replay {
    using Cmd=reshade::api::command_list;
    static inline thread_local bool replaying=false;
    struct Inside {
        const bool previous=guide::inside;
        Inside(){guide::inside=true;replaying=true;}
        ~Inside(){guide::inside=previous;replaying=false;}
    };
    detail::ViewHistory history_;

public:
    // Invoke on immediate before submitting the HUD list. Guide votes must
    // cover the already-executed scene only. Optional DSV permits cropping
    // when the scene viewport origin and dimensions are independently known.
    Snapshot peek(UINT w,UINT h,ID3D11DepthStencilView* dsv=nullptr) {
        Snapshot s;
        if(!w || !h || !guide::run)return s;
        // Pin only this invocation's executed ballots under the registry lock.
        // GetDesc, GetResource and retirement of losing DSVs can enter D3D11.
        std::vector<guide::Ballot> choices;
        {
            std::lock_guard lock(guide::mx);
            choices.reserve(guide::votes.size());
            for(const auto& [key,vote]:guide::votes)
                if(vote.z && vote.count && (!dsv || vote.z.Get()==dsv))choices.push_back(vote);
        }
        for(const auto& vote:choices){
            if(vote.count<=s.count || !ts4_valid(vote.cam.data()))continue;
            D3D11_TEXTURE2D_DESC d{};
            if(!detail::depthSize(vote.z.Get(),d) || d.Width<w || d.Height<h ||
               (!dsv && (d.Width!=w || d.Height!=h)))continue;
            s.dsv=vote.z;s.count=vote.count;s.cam=vote.cam;s.cb2=vote.cb2;
            s.samples=d.SampleDesc.Count;s.dsvWidth=d.Width;s.dsvHeight=d.Height;
        }
        if(!s.count || !s.dsv)return s;
        s.valid=true;s.width=w;s.height=h;
        s.change=history_.observe(s);
        return s;
    }

    // Before indexed draw, inside the original geometry jitter scope.
    bool walls(Cmd* c,UINT n,UINT instances,UINT first,INT base,UINT firstInst){
        if(!c||replaying||!guide::run)return false;
        ComPtr<ID3D11DepthStencilView> z;
        UINT vs=0,ps=0;
        {
            std::lock_guard lock(guide::mx);
            auto it=guide::ctxs.find(c);
            if(it==guide::ctxs.end())return false;
            const auto& s=it->second;
            if(!s.scene||!s.z||!detail::wallPair(s.vs,s.ps))return false;
            vs=s.vs;ps=s.ps;z=s.z;
        }
        Inside scope;
        return wallDraw(c,(ID3D11DeviceContext*)c->get_native(),z.Get(),vs,ps,n,instances,first,base,firstInst);
    }

private:
    bool replay(Cmd* c,UINT n,UINT instances,UINT first,INT base,UINT firstInst,
                   ID3D11Buffer* jitter,bool plant,bool exact){
        if(!c||replaying||!guide::run)return false;
        ComPtr<ID3D11DepthStencilView> z;
        UINT vs=0,ps=0;
        {
            std::lock_guard lock(guide::mx);
            auto it=guide::ctxs.find(c);
            if(it==guide::ctxs.end())return false;
            const auto& s=it->second;
            if(!s.scene||!s.z)return false;
            z=s.z;vs=s.vs;ps=s.ps;
        }
        Inside scope;
        return gpuDraw(c,(ID3D11DeviceContext*)c->get_native(),z.Get(),vs,ps,n,instances,
                       first,base,firstInst,jitter,plant,exact);
    }
public:
    // Inside the same jitter scope as the actual draw. Pass the jitter CB
    // only if the current VS was modified, otherwise leave it null.
    bool poses(Cmd* c,UINT n,UINT instances,UINT first,INT base,UINT firstInst,ID3D11Buffer* jitter=nullptr){
        return replay(c,n,instances,first,base,firstInst,jitter,false,false);
    }
    // exact is valid only after the actual game draw. It preserves any
    // already visible branch under a discarded foreground leaf.
    bool wind(Cmd* c,UINT n,UINT instances,UINT first,INT base,UINT firstInst,
              ID3D11Buffer* jitter=nullptr,bool exact=false){
        return replay(c,n,instances,first,base,firstInst,jitter,true,exact);
    }
    void submit(Cmd* c,Cmd* sc){
        if(!c || !sc || guide::inside || !guide::run)return;
        Inside scope;
        transfer(c,sc,c==guide::immediate?(ID3D11DeviceContext*)c->get_native():nullptr);
    }
    void clear(){Replay::clear();history_={};}
};
} // ts4motion
