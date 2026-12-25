#pragma once
// D3D objects shared by all recorders. The mutex guards pointers only. An
// object is created and released outside of it, so a recorder which waits in
// the runtime never holds anything that Present needs.
#include <d3d11.h>
#include <wrl/client.h>
#include <map>
#include <mutex>
#include <utility>
namespace gather::detail {
class Programs {
 using Key=std::pair<unsigned,uint64_t>;
public:
 enum Class : unsigned { Plain,Clipped,Tree,Scenery,Cut,CutRule,Foliage,WallVS,WallSO,Color,ColorState };
 struct Set {
  Microsoft::WRL::ComPtr<ID3D11Device> dev;
  std::map<Key,Microsoft::WRL::ComPtr<ID3D11DeviceChild>> made;
 };
 // Null when the device refused, or belongs to another session.
 template<class T,class Make> Microsoft::WRL::ComPtr<T> get(ID3D11Device* dev,Class kind,uint64_t id,Make&& make){
  Microsoft::WRL::ComPtr<T> object;
  const Key key{kind,id};
  uint64_t ticket;
  {
   std::lock_guard guard(mx);
   if(set.dev&&set.dev.Get()!=dev)return {};
   if(const auto it=set.made.find(key);it!=set.made.end()){
    object=static_cast<T*>(it->second.Get());return object;
   }
   ticket=session;
  }
  if(!dev||!make(object.GetAddressOf())||!object)return {};
  Microsoft::WRL::ComPtr<T> spare; // the loser of a race, released after the mutex
  {
   std::lock_guard guard(mx);
   if(ticket!=session||(set.dev&&set.dev.Get()!=dev))return object; // used once, never shared
   if(!set.dev)set.dev=dev;
   const auto [it,added]=set.made.try_emplace(key,object);
   if(!added){spare=std::move(object);object=static_cast<T*>(it->second.Get());}
  }
  return object;
 }
 // The caller destroys the returned set after its own lock.
 void take(Set& out){
  std::lock_guard guard(mx);
  std::swap(set.dev,out.dev);set.made.swap(out.made);++session;
 }
private:
 std::mutex mx;
 Set set;
 uint64_t session=0;
};
} // namespace gather::detail
