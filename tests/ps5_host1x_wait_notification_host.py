#!/usr/bin/env python3
from pathlib import Path
import shutil, subprocess, tempfile
ROOT=Path(__file__).resolve().parents[1]
SRC=(ROOT/"encore-active/eden/src/video_core/host1x/syncpoint_manager.cpp").read_text()
HDR=(ROOT/"encore-active/eden/src/video_core/host1x/syncpoint_manager.h").read_text()
assert "using ActionHandle = u64;" in HDR
assert "GuestMirror" in HDR and "WithGuestValuesStable" in HDR
assert "DueActions" in HDR and "action_done_cv" in HDR
assert "Common::IntrusiveListBaseNode<DueActions>" in HDR
assert "Common::IntrusiveListBaseTraits<DueActions>::ListType due_actions;" in HDR
assert "std::vector<DueActions*>" not in HDR
assert "std::list<RegisteredAction>::iterator" not in HDR
assert "guest_mirror(*mirrored_id" in SRC
guest_inc=SRC.split("void SyncpointManager::IncrementGuest(u32 id) {",1)[1].split("\n}",1)[0]
host_inc=SRC.split("void SyncpointManager::IncrementHost(u32 id) {",1)[1].split("\n}",1)[0]
assert "guest_action_storage[id]," in guest_inc
assert "std::nullopt, &wrapping_guest_actions[id]);" in guest_inc
assert "guest_action_storage[id], id)" not in guest_inc
assert "host_action_storage[id], id)" in host_inc
assert "wait_cv.notify_all();" in SRC
assert "due_actions.push_back(*due);" in SRC
assert "due_actions.erase(due_actions.iterator_to(*due));" in SRC
assert "std::optional<DueActions> due;" in SRC
assert SRC.count("action_done_cv.notify_all();") >= 2
assert SRC.index("due.emplace();") < SRC.index("syncpoint.fetch_add(")
assert SRC.index("syncpoint.fetch_add(") < SRC.index("wait_cv.notify_all();")
assert SRC.index("wait_cv.notify_all();") < SRC.index("due->pending.splice")
compiler=shutil.which("clang++") or shutil.which("c++")
assert compiler
harness=r'''
#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <thread>
#include <stdexcept>
#include <cstdlib>
#include <new>
#include "video_core/host1x/syncpoint_manager.h"
using Tegra::Host1x::SyncpointManager;
using namespace std::chrono_literals;

thread_local bool fail_allocations=false;
void* operator new(std::size_t size) {
  if (fail_allocations) throw std::bad_alloc{};
  if (void* ptr=std::malloc(size==0 ? 1 : size)) return ptr;
  throw std::bad_alloc{};
}
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr,std::size_t) noexcept { std::free(ptr); }

int main(){
  {
    SyncpointManager m;
    static_assert(SyncpointManager::NUM_MAX_SYNCPOINTS==192);
    static_assert(SyncpointManager::NativeSyncpointCount==288);
    const auto id=m.TryAllocateNativeDisplayRelease();
    assert(id && *id==192);
    assert(m.GetGuestSyncpointValue(*id)==0);
    unsigned calls=0;
    u64 mirror=0;
    m.SetGuestMirror([&](u32 i,u64 value){if(i==*id) mirror=value;});
    assert(m.RegisterNativeGuestAction(*id,2,true,[&]{++calls;})!=0);
    m.IncrementGuest(1);m.IncrementHost(1);
    assert(m.GetNativeGuestSyncpointValue(*id)==0 && calls==0);
    m.IncrementNativeDisplayRelease(*id);
    assert(m.GetNativeShimSyncpointValue(*id)==1 && mirror==1 && calls==0);
    m.IncrementNativeDisplayRelease(*id);
    assert(m.GetNativeGuestSyncpointValue(*id)==2 && mirror==2 && calls==1);
    m.FreeNativeDisplayRelease(*id);
    const auto reused=m.TryAllocateNativeDisplayRelease();
    assert(reused==id && m.GetNativeGuestSyncpointValue(*reused)==2);
    for(u32 i=193;i<288;++i) assert(m.TryAllocateNativeDisplayRelease()==i);
    assert(!m.TryAllocateNativeDisplayRelease());
  }
  {
    SyncpointManager m;
    std::promise<void> entered, release, waited;
    auto entered_f=entered.get_future(), waited_f=waited.get_future();
    m.RegisterGuestAction(5,1,[&]{entered.set_value(); release.get_future().wait();});
    std::thread w([&]{m.WaitGuest(5,1); waited.set_value();});
    std::this_thread::sleep_for(20ms);
    std::thread inc([&]{m.IncrementGuest(5);});
    assert(entered_f.wait_for(2s)==std::future_status::ready);
    assert(waited_f.wait_for(1s)==std::future_status::ready);
    release.set_value(); inc.join(); w.join();
  }
  {
    // The strict fence producer owns a retirement queue mutex until guest
    // publication. A due action may wait for that very retirement; releasing
    // only after IncrementGuest returned would deadlock this dependency.
    SyncpointManager m;
    std::mutex retirement_mutex;
    std::condition_variable retirement_cv;
    bool published=false;
    std::promise<void> retired;
    auto done=retired.get_future();
    std::thread consumer([&]{
      std::unique_lock lock(retirement_mutex);
      retirement_cv.wait(lock,[&]{return published;});
      assert(m.GetGuestSyncpointValue(6)==1);
      lock.unlock();
      m.IncrementHost(6);
      retired.set_value();
    });
    m.RegisterGuestAction(6,1,[&]{
      assert(done.wait_for(2s)==std::future_status::ready);
      assert(m.GetHostSyncpointValue(6)==1);
    });
    std::unique_lock lock(retirement_mutex);
    m.IncrementGuest(6,[&]{
      assert(m.GetGuestSyncpointValue(6)==1);
      published=true;
      lock.unlock();
      retirement_cv.notify_all();
    });
    assert(!lock.owns_lock());
    consumer.join();
  }
  {
    SyncpointManager m;
    std::atomic<int> calls{};
    auto h=m.RegisterGuestAction(7,2,[&]{++calls;});
    assert(h!=0);
    m.DeregisterGuestAction(7,h);
    m.IncrementGuest(7); m.IncrementGuest(7);
    assert(calls.load()==0);
  }
  {
    SyncpointManager m;
    std::promise<void> entered, release;
    auto entered_f=entered.get_future();
    auto h=m.RegisterGuestAction(9,1,[&]{entered.set_value(); release.get_future().wait();});
    std::thread inc([&]{m.IncrementGuest(9);});
    assert(entered_f.wait_for(2s)==std::future_status::ready);
    auto cancel=std::async(std::launch::async,[&]{m.DeregisterGuestAction(9,h);});
    assert(cancel.wait_for(100ms)==std::future_status::timeout);
    release.set_value(); inc.join();
    assert(cancel.wait_for(2s)==std::future_status::ready); cancel.get();
  }
  {
    SyncpointManager m;
    std::promise<void> entered, release;
    auto entered_f=entered.get_future();
    std::atomic<bool> caught{};
    auto h=m.RegisterGuestAction(11,1,[&]{
      entered.set_value();
      release.get_future().wait();
      throw std::runtime_error("injected syncpoint callback failure");
    });
    auto inc=std::async(std::launch::async,[&]{
      try { m.IncrementGuest(11); }
      catch (const std::runtime_error&) { caught=true; }
    });
    assert(entered_f.wait_for(2s)==std::future_status::ready);
    auto cancel=std::async(std::launch::async,[&]{m.DeregisterGuestAction(11,h);});
    assert(cancel.wait_for(100ms)==std::future_status::timeout);
    release.set_value();
    assert(inc.wait_for(2s)==std::future_status::ready); inc.get();
    assert(cancel.wait_for(2s)==std::future_status::ready); cancel.get();
    assert(caught.load());
  }
  {
    SyncpointManager m;
    std::atomic<unsigned> calls{};
    assert(m.RegisterHostAction(8,1,[&]{++calls;})!=0);
    fail_allocations=true;
    bool threw=false;
    try { m.IncrementHost(8); } catch (const std::bad_alloc&) { threw=true; }
    fail_allocations=false;
    assert(!threw);
    assert(calls==1);
    assert(m.GetHostSyncpointValue(8)==1);
  }
  {
    SyncpointManager m;
    std::atomic<u32> mirrored{}, observed{};
    m.SetGuestMirror([&](u32 id,u32 value){
      assert(id==3); mirrored=value; observed=m.GetGuestSyncpointValue(id);
    });
    m.IncrementGuest(3);
    // Native/GSV completion must stay behind the renderer/host retirement.
    assert(mirrored.load()==0);
    assert(m.GetGuestSyncpointValue(3)==1);
    assert(m.GetHostSyncpointValue(3)==0);
    assert(m.GetNativeGuestSyncpointValue(3)==0);
    m.IncrementHost(3);
    assert(mirrored.load()==1);
    assert(observed.load()==1);
    assert(m.GetHostSyncpointValue(3)==1);
    m.WithGuestValuesStable([&]{ assert(m.GetGuestSyncpointValue(3)==1); assert(m.GetNativeGuestSyncpointValue(3)==1); });
  }
  {
    SyncpointManager m;
    // GSV mode-0 producer waits are modular even before an actual wrap:
    // current 0 is one tick after target 0xffffffff.
    static_assert(SyncpointManager::IsWrappingGuestActionReady(0,0xffffffffu));
    static_assert(!SyncpointManager::IsWrappingGuestActionReady(0xfffffffeu,1));
    std::atomic<unsigned> wrapped{}, pending{}, cancelled_wrap{};
    assert(m.RegisterWrappingGuestAction(12,0xffffffffu,[&]{++wrapped;})==0);
    assert(wrapped==1);
    const auto pending_h=m.RegisterWrappingGuestAction(12,2,[&]{++pending;});
    assert(pending_h!=0);
    const auto cancelled_h=m.RegisterWrappingGuestAction(12,3,[&]{++cancelled_wrap;});
    assert(cancelled_h!=0);
    m.DeregisterWrappingGuestAction(12,cancelled_h);
    m.IncrementGuest(12);
    assert(pending==0);
    m.IncrementGuest(12);
    assert(pending==1 && cancelled_wrap==0);
  }
  {
    SyncpointManager m;
    // Modular comparison recognizes a previously reached wrapped threshold.
    static_assert(SyncpointManager::IsNativeGuestActionReady(1,0xffffffffu,false));
    static_assert(!SyncpointManager::IsNativeGuestActionReady(0xfffffffeu,1,false));
    static_assert(!SyncpointManager::IsNativeGuestActionReady(1,0x100000001ULL,true));
    static_assert(SyncpointManager::IsNativeGuestActionReady(0x100000001ULL,0x100000001ULL,true));
    std::atomic<unsigned> modular{}, wide{}, legacy{}, cancelled{};
    assert(m.RegisterNativeGuestAction(4,0xffffffffu,false,[&]{++modular;})==0);
    assert(modular==1);
    const auto high=m.RegisterNativeGuestAction(4,0x100000001ULL,true,[&]{++wide;});
    assert(high!=0);
    const auto cancel=m.RegisterNativeGuestAction(4,2,false,[&]{++cancelled;});
    m.DeregisterNativeGuestAction(4,cancel);
    m.RegisterNativeGuestAction(4,2,true,[&]{++wide;});
    m.RegisterGuestAction(4,2,[&]{++legacy;});
    m.IncrementGuest(4);
    assert(wide==0 && legacy==0);
    m.IncrementGuest(4);
    assert(wide==0 && legacy==1 && cancelled==0);
    assert(m.GetNativeGuestSyncpointValue(4)==0);
    m.IncrementHost(4);
    assert(wide==0);
    m.IncrementHost(4);
    assert(wide==1 && cancelled==0);
    m.DeregisterNativeGuestAction(4,high);
    assert(m.GetNativeGuestSyncpointValue(4)==2);
  }
  {
    SyncpointManager m;
    std::promise<void> entered, release;
    auto entered_f=entered.get_future();
    auto h=m.RegisterNativeGuestAction(6,1,true,[&]{entered.set_value(); release.get_future().wait();});
    std::thread inc([&]{m.IncrementHost(6);});
    assert(entered_f.wait_for(2s)==std::future_status::ready);
    auto cancel=std::async(std::launch::async,[&]{m.DeregisterNativeGuestAction(6,h);});
    assert(cancel.wait_for(100ms)==std::future_status::timeout);
    release.set_value(); inc.join(); cancel.get();
  }
}
'''
with tempfile.TemporaryDirectory(prefix="host1x-action-") as d:
    t=Path(d); (t/"common").mkdir(parents=True)
    (t/"common/common_types.h").write_text(
        "#pragma once\n#include <cstdint>\n"
        "using u8=std::uint8_t; using u32=std::uint32_t; using u64=std::uint64_t;\n")
    (t/"common/logging.h").write_text(
        "#pragma once\n#define LOG_ERROR(...) ((void)0)\n#define LOG_CRITICAL(...) ((void)0)\n")
    # Keep this source-extracted witness independent of the full Common tree.
    # The real native build compiles Common::IntrusiveList; here the shim
    # models only its non-allocating registry API so operator-new injection
    # still catches any allocation performed by SyncpointManager itself.
    (t/"common/intrusive_list.h").write_text(r"""#pragma once
#include <array>
#include <cassert>
#include <cstddef>
namespace Common {
template<class T> struct IntrusiveListBaseNode {};
template<class T> struct IntrusiveListBaseTraits {
  class ListType {
    std::array<T*,64> items{};
    std::size_t count{};
  public:
    struct iterator {
      ListType* owner{};
      std::size_t index{};
      T& operator*() const { return *owner->items[index]; }
      T* operator->() const { return owner->items[index]; }
      iterator& operator++(){ ++index; return *this; }
      bool operator==(const iterator& rhs) const {
        return owner==rhs.owner && index==rhs.index;
      }
      bool operator!=(const iterator& rhs) const { return !(*this==rhs); }
    };
    iterator begin(){ return {this,0}; }
    iterator end(){ return {this,count}; }
    void push_back(T& value){
      assert(count<items.size());
      items[count++]=&value;
    }
    iterator iterator_to(T& value){
      for(std::size_t i=0;i<count;++i) if(items[i]==&value) return {this,i};
      assert(false); return end();
    }
    iterator erase(iterator pos){
      assert(pos.owner==this && pos.index<count);
      for(std::size_t i=pos.index+1;i<count;++i) items[i-1]=items[i];
      --count;
      return {this,pos.index};
    }
  };
};
}
""")
    (t/"common/scope_exit.h").write_text(r"""#pragma once
#include <utility>
namespace detail {
template<class F> struct ScopeGuard {
  F f;
  ScopeGuard(F f_) : f(std::move(f_)) {}
  ~ScopeGuard(){ f(); }
  ScopeGuard(const ScopeGuard&)=delete;
};
struct ScopeGuardOnExit {};
template<class F> ScopeGuard<F> operator+(ScopeGuardOnExit,F&& f){
  return ScopeGuard<F>{std::forward<F>(f)};
}
}
#define TEST_CONCAT_INNER(a,b) a##b
#define TEST_CONCAT(a,b) TEST_CONCAT_INNER(a,b)
#define SCOPE_EXIT auto TEST_CONCAT(scope_exit_,__LINE__)=detail::ScopeGuardOnExit{} + [&]()
""")
    (t/"test.cpp").write_text(harness)
    exe=t/"run"
    subprocess.run([compiler,"-std=c++20","-O2","-Wall","-Wextra","-Werror","-pthread",
                    "-fsanitize=undefined","-fno-sanitize-recover=all",
                    "-I",str(t),
                    "-I",str(ROOT/"encore-active/eden/src"),
                    "-I",str(ROOT/"sources/eden/src"),
                    str(ROOT/"encore-active/eden/src/video_core/host1x/syncpoint_manager.cpp"),
                    str(t/"test.cpp"),"-o",str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=15)
print("HOST1X_COUNTER_NOTIFY_PASS numeric_handles=1 running_cancel=1 throwing_action_cleanup=1 "
      "native_retire_mirror=1 due_registry_noalloc=1 prepublish_batch=1")
