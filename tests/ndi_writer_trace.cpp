#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <tlhelp32.h>
#include <unordered_set>
#include <vector>
#include <tuple>
#include <unordered_map>
static const GUID graphics={0x802ec45a,0x1e99,0x4b83,{0x99,0x20,0x87,0xc9,0x82,0x77,0xba,0x9d}};
static DWORD compositor;
static bool faultTrace;
static std::unordered_set<DWORD> sourceTids;
static const GUID pageFaultGuid={0x3d6fa8d3,0xfe05,0x11d0,
    {0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
static std::unordered_map<UINT64,DWORD> contexts;
// Source-only equality tags. No fence, kernel pointer or driver handle on disk.
static std::map<std::pair<UINT64,UINT64>,DWORD> fenceTags;
// HAGS progress belongs to one hardware queue. Never join across queues or
// by time. Only export the anonymous software queue identity and sequence.
struct ProgressTag { DWORD context, sequence; };
static std::map<std::pair<UINT64,UINT64>,ProgressTag> progressTags;
// Compact adapter ordinals, local to this short trace. Do not persist a
// scanned address, allocation, surface or unrelated present identifier.
static std::unordered_map<UINT64,DWORD> displays;
static std::unordered_map<UINT64,DWORD> sourceFlips;
// Optional, test-only. Anonymous worker IDs, CPU numbers and durations;
// never emit a kernel pointer, scanned address or interrupt routine address.
static bool scanTrace;
// Equality probes only. Identifiers never leave this bounded, process-local
// ring. Reused buffers are ambiguous; emit a candidate mask, not a verdict.
struct RecentPlane {
  UINT64 surface;
  DWORD label, present, source;
  LONGLONG tick;
};
static RecentPlane recent[16]{};
static unsigned planeCursor=0;
static const GUID perfInfo={0xce1dbfb4,0x137e,0x4da6,{0x87,0xb0,0x3f,0x59,0xaa,0x10,0x2c,0xbc}};
static std::unordered_map<DWORD,DWORD> workers;
static std::unordered_map<DWORD,DWORD> activeFlips;
static std::unordered_map<UINT64,DWORD> routines;
static std::unordered_map<UINT64,DWORD> packets;
// Track only ordinals already observed emitting target InFrame tokens.
static std::unordered_set<DWORD> tokenWorkers;
static DWORD nextWorker;
static DWORD nextContext;

#include <set>
static const GUID dwm={0x9e9bba3c,0x2e38,0x40cb,{0x99,0xf4,0x9e,0x82,0x81,0x42,0x51,0x64}};
static const GUID win32k={0x8c416c79,0xd49b,0x4f01,{0xa4,0x67,0xe5,0x6d,0x3a,0xa8,0x23,0x4c}};
static DWORD sourcePid;
// Only the benchmark launcher supplies this ID. Keep anonymous ordinals
// even for unrelated contexts. No foreign process/thread IDs in the trace.
static DWORD loadPid;
using Key=std::tuple<UINT64,UINT64,UINT64>;
static std::set<Key> sourceKeys;

static const GUID afd = {0xe53c6823,
                         0x7bb8,
                         0x44bb,
                         {0x90, 0xdc, 0x3f, 0x86, 0x09, 0x0d, 0x48, 0xa6}};
static const GUID net = {0x7dd42a49,
                         0x5329,
                         0x4832,
                         {0x8d, 0xfd, 0x43, 0xd9, 0x79, 0x15, 0x3a, 0x88}};
static const GUID threadGuid = {
    0x3d6fa8d1,
    0xfe05,
    0x11d0,
    {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};
// Windows x64 metadata only. kind 1/2/3: switch-in/out/ready.
// kind 1003: AFD length, enter/exit. kind 10: TCP size, remote port.
// The thread IDs in kernel TCP events can belong to interrupt context.
static DWORD pid;
static std::unordered_set<DWORD> tids;
// In a composition trace CSwitch includes DWM and the test presenter too.
// Mark only the target sender's switch-ins, including late-created workers.
static std::unordered_set<DWORD> senderTids;
struct Row {
  LONGLONG tick;
  DWORD tid, kind, a, b;
};
static std::vector<Row> rows;
static bool overflow = false;
static void WINAPI event(PEVENT_RECORD r) {
  auto &h = r->EventHeader;
  const auto *p = static_cast<const BYTE *>(r->UserData);
  unsigned n = r->UserDataLength;
  auto u = [&](int i) {
    DWORD x;
    std::memcpy(&x, p + i, 4);
    return x;
  };
  auto log = [&](DWORD tid, DWORD kind, DWORD a = 0, DWORD b = 0) {
    if (rows.size() < 2000000)
      rows.push_back({h.TimeStamp.QuadPart, tid, kind, a, b});
    else
      overflow = true;
  };
  // Versioned Windows 10 x64 layouts. Match the specific source surface,
  // present count and bind. Never serialize a pointer or unrelated window ID.
  auto q=[&](int i) { UINT64 x; std::memcpy(&x,p+i,8);return x; };
  const auto eventId=h.EventDescriptor.Id;
  auto marker = [&](DWORD number, DWORD kind) {
    if (!scanTrace || !number) return;
    DWORD ordinal=0;
    if (h.ThreadId && h.ThreadId!=MAXDWORD) {
      if (nextWorker>=8192) {overflow=true;return;}
      auto &id=workers[h.ThreadId];
      if (!id) id=++nextWorker;
      ordinal=id;
    }
    if (kind==23140 && ordinal) tokenWorkers.insert(ordinal);
    if (kind==23101 && ordinal) activeFlips[ordinal]=number;
    if (kind==23103 && ordinal) {
      const auto found=activeFlips.find(ordinal);
      if (found!=activeFlips.end() && found->second==number) activeFlips.erase(found);
    }
    log(number,kind,ordinal,r->BufferContext.ProcessorIndex);
  };
  if (scanTrace && h.ProviderId==perfInfo) {
    const auto op=h.EventDescriptor.Opcode;
    if (h.EventDescriptor.Version==2 && n>=12 &&
        (op==66 || op==68 || op==69 || op==67 || op==50 || op==95)) {
      const auto end=static_cast<UINT64>(h.TimeStamp.QuadPart), start=q(0);
      if (start && start<end && end-start<=MAXDWORD) {
        DWORD ordinal=0;
        if (n>=16 && !(h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) && q(8)) {
          if (routines.size()>=8192) {overflow=true;return;}
          auto &id=routines[q(8)];
          if (!id) id=static_cast<DWORD>(routines.size());
          ordinal=id;
        }
        log(ordinal,23000u+op,r->BufferContext.ProcessorIndex,static_cast<DWORD>(end-start));
      }
    }
    return;
  }
  if (sourcePid && h.ProviderId==win32k && h.EventDescriptor.Version==1 &&
      !(h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER)) {
    if(eventId==201 && h.ProcessId==sourcePid && n>=44) {
      if(sourceKeys.size()>=65536){overflow=true;return;}
      sourceKeys.emplace(q(28),q(20),q(36));
      log(0,201,u(20));
    } else if(eventId==301 && n>=52 && sourceKeys.count(Key{q(36),u(12),q(44)})) {
      log(0,301,u(12),u(24));
      // Win32k TokenStateChanged v1 x64. Preserve 301 for older readers.
      // Emit state in the high bits, IndependentFlip and SkipIndependentFlip
      // in bits 0 and 1. Correlate by present ID and raw QPC, not timestamp bins.
      log(0,302,u(12),(u(24)<<2) | (u(28)!=0 ? 1u:0u) | (u(32)!=0 ? 2u:0u));
      // Link InFrame to the executing CPU and anonymized worker.
      if (u(24)==3) marker(u(12),23140);
      // State 2 may run on another CPU or in interrupt context. Preserve 301/302 adjacency.
      if (u(24)==2) marker(u(12),23142);
    }
  } else if(sourcePid && h.ProviderId==dwm) {
    if(eventId==196 && h.EventDescriptor.Version==0 && n>=32 && sourceKeys.count(Key{q(0),q(16),q(8)}))
      log(h.ThreadId,196,u(16));
    else if(eventId==10 || eventId==12 || (eventId>=13 && eventId<=16) || eventId==194 || eventId==195)
      log(h.ThreadId,10000u+eventId);
  } else if (compositor && h.ProviderId==graphics &&
             !(h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER)) {
    // Windows 10 x64. Keep only a local ordinal and sequence, never pointers.
    // 1/2/3 = presenter/compositor/sender. DMA can run in system context.
    const auto v=h.EventDescriptor.Version;
    if (scanTrace && v==0 && ((eventId==450 && n>=32) || (eventId==451 && n>=16))) {
      const auto it=progressTags.find({q(0),q(8)});
      if (it!=progressTags.end() && it->second.context) {
        // These are CPU notifications, never treat them as GPU timestamps.
        log(r->BufferContext.ProcessorIndex, (eventId==450 && u(24)) ? 23452u : 23000u+eventId,
            it->second.context,it->second.sequence);
      }
      return;
    }
    // MMIO has no context handle. Restrict to observed source/sequence pairs.
    // A later verifier rejects ambiguous or out-of-order candidates.
    if ((eventId==116 && v==0 && n>=48) || (eventId==259 && v==3 && n>=24)) {
      const auto seq=eventId==116 ? u(12) : u(20);
      const auto it=sourceFlips.find((UINT64(u(8))<<32)|seq);
      if (it!=sourceFlips.end() && it->second) {
        log(0,20000u+eventId,it->second,seq);
        marker(it->second,23102);
        if (eventId==259 && n>=112)
          log(0,20260,it->second,u(104));
        if (scanTrace && eventId==259 && n>=112 && u(108) && !u(12)) {
          recent[planeCursor++ % 16]={q(32),u(44),it->second,u(8),h.TimeStamp.QuadPart};
          log(it->second,23120,static_cast<DWORD>(q(32)!=0),static_cast<DWORD>(u(44)!=0));
        }  // status, not a physical address
      }
      return;
    }
    // Versioned DxgKrnl payloads (Win10 x64). Display events use the tid
    // column for the adapter ordinal. Interrupts name a target, DPCs a
    // source. Only VSyncDPC v0 provides a direct link between the two.
    if ((eventId==181 && v==0 && n>=20) || (eventId==17 && v==0 && n>=28)
        || (eventId==273 && v==2 && n>=28)) {
      if (!q(0)) return;
      if (displays.size()>=32 && !displays.count(q(0))) {overflow=true;return;}
      auto& id=displays[q(0)];
      if (!id) id=static_cast<DWORD>(displays.size());
      auto matchPlane = [&](UINT64 value, DWORD kind, DWORD source) {
        if (!scanTrace) return;
        DWORD mask=0, latest=0;
        for (unsigned i=0; i<16 && i<planeCursor; ++i) {
          const auto &f=recent[(planeCursor-1-i)%16];
          if (!i) latest=f.present;
          if (!value || f.tick>h.TimeStamp.QuadPart || (source!=MAXDWORD && f.source!=source)) continue;
          if (f.surface==value) mask|=1u<<i;
          if (f.label==value) mask|=1u<<(16+i);
        }
        log(id,kind,latest,mask);
      };
      if (eventId==181) {
        matchPlane(q(12),23121,MAXDWORD);
        log(id,20181,u(8));
        if (scanTrace) log(id,23104,u(8),r->BufferContext.ProcessorIndex);
      }
      else if (eventId==17) {
        matchPlane(q(12),23122,u(20));
        log(id,20017,u(20),u(8));
        log(id,20018,u(20),u(24));
        if (scanTrace) log(id,23141,u(24),r->BufferContext.ProcessorIndex);
        if (n>=56) {
          const auto it=sourceFlips.find((UINT64(u(20))<<32)|u(52));
          if (it!=sourceFlips.end() && it->second) log(id,20019,it->second,u(52));
        }
        if (scanTrace && n>=36 && q(28) && q(28)<=static_cast<UINT64>(h.TimeStamp.QuadPart)) {
          const UINT64 ticks=static_cast<UINT64>(h.TimeStamp.QuadPart)-q(28);
          if (ticks<=MAXDWORD) log(id,23105,u(24),static_cast<DWORD>(ticks));
        }
      } else {
        const DWORD planes=u(8);
        if (planes>64 || n<28+8*planes) return;
        const int off=12+8*static_cast<int>(planes);
        log(id,20273,u(off),u(off+4));
        if (scanTrace) {
          for (DWORD i=0; i<planes && i<8; ++i)
            matchPlane(q(12+8*static_cast<int>(i)),23130+i,u(off));
          const auto count=u(off+8);
          if (count>64 || n<static_cast<unsigned>(off)+16+8*count) return;
          log(id,23106,u(off+4),count);
          for (DWORD i=0;i<count;++i) {
            const auto seq=u(off+16+8*static_cast<int>(i));
            const auto it=sourceFlips.find((UINT64(u(off))<<32)|seq);
            if (it!=sourceFlips.end() && it->second) log(id,23107,it->second,seq);
          }
        }
      }
      return;
    }
    // DxgKrnl IndependentFlip v1 on x64. Restrict to tokens for our
    // presenter's surface, bind and present ID. Never record an allocation.
    if (eventId==266 && v==1 && n>=60) {
      if (sourceKeys.count(Key{q(36),u(52),q(44)})) {
        log(0,20266,u(52),u(56));
          log(0,20268,u(52),u(12));
          if (sourceFlips.size()>=65536) {overflow=true;return;}
          const auto matched=sourceFlips.emplace((UINT64(u(12))<<32)|u(8),u(52));
          if (!matched.second) matched.first->second=0;
        // Kind 20267 stores the source present number in the tid column.
        // Use the same local ordinal even when the flip precedes submit.
        if (q(0)) {
          if(nextContext>=8192) { overflow=true; return; }
          auto &id=contexts[q(0)];
          if(!id || (id&3)!=1) id=4*(++nextContext)+1;
          log(u(52),20267,id,u(8));
          if (scanTrace) {
            marker(u(52),23101);
            if (packets.size()>=65536) {overflow=true;return;}
            const auto inserted=packets.emplace((UINT64(id)<<32)|u(8),u(52));
            if (!inserted.second) inserted.first->second=0;
          }
        }
      }
    } else if((eventId==178 && v==1 && n>=36) || (eventId==244 && v==1 && n>=12) ||
       (eventId==245 && v==2 && n>=12)) {
      DWORD role=h.ProcessId==sourcePid ? 1 : h.ProcessId==compositor ? 2 : h.ProcessId==pid ? 3 : 0;
      const bool peer = scanTrace && loadPid && eventId==178 && n>=60 && !u(32) && q(52);
      if ((!role && !peer) || !q(0)) return;
      if(nextContext>=8192) { overflow=true; return; }
      auto &id=contexts[q(0)];
      if(!id || (id&3)!=role) id=4*(++nextContext)+role;
      const DWORD kind=20000u+eventId+(eventId==178 && u(32) ? 1000u : 0u);
      if (role) log(h.ThreadId,kind,id,u(eventId==178 ? 12 : 8));
      else log(0,h.ProcessId==loadPid ? 23501u : 23502u,id,u(12));
      if (peer || (scanTrace && role==1 && eventId==178 && n>=60 && !u(32) && q(52))) {
        if (progressTags.size()>=65536) {overflow=true;return;}
        const auto tag=progressTags.emplace(std::make_pair(q(0),q(52)),ProgressTag{id,u(12)});
        if (!tag.second) {
          auto &previous=tag.first->second;
          if (previous.context) log(0,23452,previous.context,previous.sequence);
          log(0,23452,id,u(12));
          previous.context=0;
        }
      }
      if (scanTrace && role==1 && ((eventId==244 && n>=40) ||
          (eventId==245 && n>=44 && u(16)==1))) {
        const int offset=eventId==244 ? 16 : 20;
        if (q(offset)) {
          const auto tag=fenceTags.emplace(std::make_pair(q(offset),q(offset+8)),
                                            static_cast<DWORD>(fenceTags.size()+1));
          if (fenceTags.size()>65536) {overflow=true;return;}
          log(tag.first->second,23000u+eventId,id,u(8));
        }
      }
    } else if((eventId==180 && v==1 && n>=24) || (eventId==175 && v==1 && n>=32) ||
              (eventId==176 && v==0 && n>=28)) {
      if (scanTrace && eventId==175) {
        const auto queue=contexts.find(q(8));
        if (queue!=contexts.end() && (queue->second&3)==1) log(0,23175,queue->second,u(28));
      }
      auto it=contexts.find(q(0));
      if(it==contexts.end()) return;
      const DWORD off=eventId==175 ? 28 : eventId==176 ? 20 : 12;
      const bool partial=(eventId==180 && (u(16)||u(20))) || (eventId==176 && u(24));
      if (!(it->second&3)) {
        if (eventId==180) log(0,partial ? 23504u : 23503u,it->second,u(off));
        return;
      }
      log(0,20000u+eventId+(partial ? 2000u : 0u),it->second,u(off));
      if (scanTrace && eventId==180 && !partial) {
        const auto pkt=packets.find((UINT64(it->second)<<32)|u(off));
        if (pkt!=packets.end()) marker(pkt->second,23103);
      }
    }
  } else if (faultTrace && h.ProviderId == pageFaultGuid &&
             !(h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER)) {
    // Classic x64 page fault records. Only the synthetic producer. Never
    // retain addresses, file objects, disk offsets or foreign thread IDs.
    const auto op = h.EventDescriptor.Opcode;
    if (op >= 10 && op <= 14 && h.ProcessId == sourcePid && sourceTids.count(h.ThreadId)) {
      log(h.ThreadId, 30000u + op);
    } else if (op == 32 && n >= 40 && sourceTids.count(u(32))) {
      const auto end = static_cast<UINT64>(h.TimeStamp.QuadPart);
      const auto begin = q(0);
      const DWORD span = begin && begin <= end && end - begin <= MAXDWORD ? DWORD(end - begin) : 0;
      log(u(32), 30032, span, u(36));
    }
  } else if (h.ProviderId == threadGuid) {
    // Classic ReadyThread often omits ThreadId. Keep the current sender
    // context per CPU, never another process's ID. DPCs can interrupt it,
    // so this is a candidate context, not proof of the signalling call.
    static DWORD active[65536]{};
    const auto cpu = r->BufferContext.ProcessorIndex;
    auto op = h.EventDescriptor.Opcode;
    if (scanTrace && !workers.empty()) {
      // Record active flip workers and observed target InFrame emitters only.
      if (op==36 && n>=16 && (!activeFlips.empty() || !tokenWorkers.empty())) {
        const auto enter=workers.find(u(0)), leave=workers.find(u(4));
        if (leave!=workers.end() && tokenWorkers.count(leave->second)) log(leave->second,23152,cpu,p[14]);
        if (enter!=workers.end() && tokenWorkers.count(enter->second)) log(enter->second,23151,cpu);
        if (leave!=workers.end() && activeFlips.count(leave->second)) log(leave->second,23112,cpu,p[14]);
        if (enter!=workers.end() && activeFlips.count(enter->second)) log(enter->second,23111,cpu);
      } else if (op==50 && n>=4 && (!activeFlips.empty() || !tokenWorkers.empty())) {
        const auto wake=workers.find(u(0));
        if (wake!=workers.end() && tokenWorkers.count(wake->second)) log(wake->second,23153,cpu);
        if (wake!=workers.end() && activeFlips.count(wake->second)) log(wake->second,23113,cpu);
      } else if (op==2 && n>=8) {
        auto it=workers.find(u(4));
        if (it!=workers.end()) {
          activeFlips.erase(it->second);
          tokenWorkers.erase(it->second);
          workers.erase(it);
        }
      }
    }
    if (op == 36 && n >= 16) {
      // CPU occupancy for ReadyThread analysis. Never store unrelated thread IDs.
      // CSwitch v2 NewThreadPriority is byte 8; 255 denotes another layout.
      if (scanTrace) {
        const auto next=u(0);
        const DWORD role=!next ? 0u : senderTids.count(next) ? 1u : tids.count(next) ? 2u : 3u;
        log(cpu,23154,role,h.EventDescriptor.Version==2 ? p[8] : 255u);
      }
      active[cpu] = tids.count(u(0)) ? u(0) : 0;
      if (tids.count(u(0)))
        log(u(0), 1, r->BufferContext.ProcessorIndex, senderTids.count(u(0)) ? 1u : 0u);
      if (tids.count(u(4)))
        log(u(4), 2, p[14], p[12]);
    } else if (op == 50 && n >= 4 && tids.count(u(0)))
      log(u(0), 3, tids.count(h.ThreadId) ? h.ThreadId : 0, active[cpu]);
    else if (op == 1 && n >= 8 && (u(0)==pid || (compositor && (u(0)==sourcePid || u(0)==compositor))))
    {
      tids.insert(u(4));
      if (compositor && u(0)==pid) senderTids.insert(u(4));
      if (faultTrace && u(0)==sourcePid) sourceTids.insert(u(4));
    }
    else if (op == 2 && n >= 8 && (u(0)==pid || (compositor && (u(0)==sourcePid || u(0)==compositor))))
    {
      tids.erase(u(4));
      if (compositor && u(0)==pid) senderTids.erase(u(4));
      if (faultTrace) sourceTids.erase(u(4));
    }
  } else if (h.ProviderId == afd && h.ProcessId == pid) {
    auto id = h.EventDescriptor.Id;
    if (id == 18 && n >= 36)
      log(h.ThreadId, 18, u(32));
    if (id == 24 && n >= 28)
      log(h.ThreadId, 24, u(24));
    if (id == 1003 && n >= 40)
      log(h.ThreadId, 1003, u(36), u(0));
  } else if (h.ProviderId == net && n >= 20 && u(0) == pid &&
             h.EventDescriptor.Id == 10) {
    log(h.ThreadId, 10, u(4), _byteswap_ushort(static_cast<USHORT>(u(16))));
  }
}
int wmain(int argc, wchar_t **argv) {
  if((argc==5 || argc==6) && !wcscmp(argv[3],L"--composition")) {
    if(argc==6) {
      compositor=wcstoul(argv[5],nullptr,10);
      if(!compositor) return 1;
    }
    sourcePid=wcstoul(argv[4],nullptr,10);
    if(!sourcePid) return 1;
  }
  const bool scheduling = sourcePid || (argc == 4 && !wcscmp(argv[3], L"--schedule"));
  if (argc != 3 && !scheduling)
    return 1;
  pid = wcstoul(argv[1], nullptr, 10);
  if (!pid || !SetCurrentDirectoryW(argv[2]) ||
      GetFileAttributesW(L"etw.csv") != INVALID_FILE_ATTRIBUTES)
    return 2;
  faultTrace = compositor && GetEnvironmentVariableW(L"LANSTREAM_TEST_FAULTS",nullptr,0);
  scanTrace = compositor && GetEnvironmentVariableW(L"LANSTREAM_TEST_SCAN",nullptr,0);
  wchar_t peer[16]{};
  if (scanTrace && GetEnvironmentVariableW(L"LANSTREAM_TEST_LOAD_PID",peer,16)) {
    wchar_t *end=nullptr;
    loadPid=wcstoul(peer,&end,10);
    if (!loadPid || !end || *end || loadPid==pid || loadPid==sourcePid || loadPid==compositor) return 1;
  }
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  THREADENTRY32 e{};
  e.dwSize = sizeof(e);
  if (Thread32First(snap, &e))
    do {
      if (e.th32OwnerProcessID == pid || (compositor && (e.th32OwnerProcessID==compositor || e.th32OwnerProcessID==sourcePid)))
        tids.insert(e.th32ThreadID);
      if (compositor && e.th32OwnerProcessID==pid) senderTids.insert(e.th32ThreadID);
      if (faultTrace && e.th32OwnerProcessID==sourcePid) sourceTids.insert(e.th32ThreadID);
    } while (Thread32Next(snap, &e));
  CloseHandle(snap);
  if (tids.empty())
    return 3;
  rows.reserve(compositor ? 950000 : 250000);
  struct Props {
    EVENT_TRACE_PROPERTIES p;
    wchar_t name[256];
  } data{};
  auto &p = data.p;
  p.Wnode.BufferSize = sizeof(data);
  p.Wnode.ClientContext = 1;
  p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
  if (FAILED(CoCreateGuid(&p.Wnode.Guid)))
    return 4;
  p.LoggerNameOffset = sizeof(p);
  p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE;
  p.EnableFlags = EVENT_TRACE_FLAG_CSWITCH | EVENT_TRACE_FLAG_DISPATCHER |
                  EVENT_TRACE_FLAG_THREAD;
  if (faultTrace) p.EnableFlags |= EVENT_TRACE_FLAG_MEMORY_PAGE_FAULTS |
                                   EVENT_TRACE_FLAG_MEMORY_HARD_FAULTS;
  if (scanTrace) p.EnableFlags |= EVENT_TRACE_FLAG_DPC | EVENT_TRACE_FLAG_INTERRUPT;
  p.BufferSize = 128;
  p.MinimumBuffers = 64;
  p.MaximumBuffers = 192;
  p.FlushTimer = 1;
  std::wstring name =
      L"LanStreamTrial" + std::to_wstring(GetCurrentProcessId());
  TRACEHANDLE session = 0;
  auto err = StartTraceW(&session, name.c_str(), &p);
  if (err) {
    printf("StartTrace %lu\n", err);
    return 4;
  }
  auto stop = [&]() {
    return ControlTraceW(session, nullptr, &p, EVENT_TRACE_CONTROL_STOP);
  };
  auto a = scheduling ? ERROR_SUCCESS : EnableTraceEx2(session, &afd, EVENT_CONTROL_CODE_ENABLE_PROVIDER, 5,
                          2, 0, 0, nullptr);
  auto b = scheduling ? ERROR_SUCCESS : EnableTraceEx2(session, &net, EVENT_CONTROL_CODE_ENABLE_PROVIDER, 5,
                          0, 0, 0, nullptr);
  if(sourcePid) {
    a=EnableTraceEx2(session,&win32k,EVENT_CONTROL_CODE_ENABLE_PROVIDER,5,0x1000,0,0,nullptr);
    b=EnableTraceEx2(session,&dwm,EVENT_CONTROL_CODE_ENABLE_PROVIDER,5,1,0,0,nullptr);
  }
  if(compositor && !a && !b)
    a=EnableTraceEx2(session,&graphics,EVENT_CONTROL_CODE_ENABLE_PROVIDER,5,1,0,0,nullptr);
  EVENT_TRACE_LOGFILEW file{};
  file.LoggerName = name.data();
  file.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD |
                          PROCESS_TRACE_MODE_REAL_TIME |
                          PROCESS_TRACE_MODE_RAW_TIMESTAMP;
  file.EventRecordCallback = event;
  auto handle = OpenTraceW(&file);
  if (a || b || handle == INVALID_PROCESSTRACE_HANDLE) {
    printf("enable %lu %lu open %lu\n", a, b, GetLastError());
    stop();
    return 5;
  }
  ULONG rc = 0;
  std::thread consumer(
      [&] { rc = ProcessTrace(&handle, 1, nullptr, nullptr); });
  auto ready = _wfopen(L"etw.ready", L"wb");
  if (ready)
    fclose(ready);
  for (int i = 0;
       i < 1600 && GetFileAttributesW(L"done") == INVALID_FILE_ATTRIBUTES; ++i)
    Sleep(25);
  auto status = stop();
  if (status)
    CloseTrace(handle);
  consumer.join();
  if (!status)
    CloseTrace(handle);
  printf("ETW rows %zu lost %lu/%lu stop %lu read %lu\n", rows.size(),
         p.EventsLost, p.RealTimeBuffersLost, status, rc);
  if (overflow || status || rc || p.EventsLost || p.RealTimeBuffersLost)
    return 6;
  auto out = _wfopen(L"etw.csv", L"wb");
  if (!out)
    return 7;
  fprintf(out, "tick,tid,kind,a,b\n");
  for (const auto &v : rows)
    fprintf(out, "%lld,%lu,%lu,%lu,%lu\n", v.tick, v.tid, v.kind, v.a, v.b);
  return fclose(out) ? 8 : 0;
}
