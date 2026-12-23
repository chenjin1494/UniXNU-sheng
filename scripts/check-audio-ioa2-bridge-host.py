#!/usr/bin/env python3
"""Host regression test for the iPadOS NativeIOA2Audio <-> AudioProbe bridge.

Verifies:
  1. Warm restart within the 5 s keepalive tail: old keepalive slots do not advance
     the new epoch's zero-timestamp clock and the new epoch reads from ring index 0.
  2. Cold restart: normal stop clears outputRetry (no 1 s penalty) and resets ioa2OutPos.
  3. Capture origin & restart: mic_ring writes start at frame 0 matching native_ioa2_on_input_dma,
     normal stop clears inputRetry, and fault stop preserves the 1 s backoff.
  4. Producer stall protection: both cpos==0 (consumed-slot clear) and cpos>0 (non-mutating
     client-boundary zero fill + resume) prevent 85.33 ms ring-wrap replay.
  5. Immediate wakeup: IOA2 speaker/short-sound/mic and HAL requests wake with 0 ms extra poll wait.
  6. Check-then-sleep race: wakeAudioLoop() firing after serve() snapshots wakeSeq prevents sleep.
"""
import ast
import os
import subprocess as sp
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PKG = ROOT / "package"
IOA2 = ROOT.parent / "UniXNU" / "drivers" / "NativeIOA2Audio"


def extract(source: str, sig: str) -> str:
    first = source.index(sig)
    begin = source.index("{", first)
    depth = 0
    for i in range(begin, len(source)):
        depth += int(source[i] == "{") - int(source[i] == "}")
        if depth == 0:
            return source[first : i + 1]
    raise ValueError(f"unmatched braces for {sig}")


def main() -> int:
    src = (PKG / "AudioProbe.cpp").read_text()
    host = (PKG / "tests/audio_lifecycle_host.cpp").read_text()
    driver = (ROOT / "scripts/check-audio-lifecycle-host.py").read_text()
    sigs = ast.literal_eval(
        next(
            n.value
            for n in ast.parse(driver).body
            if isinstance(n, ast.Assign) and n.targets[0].id == "signatures"
        )
    )

    defs = r'''
#include "NativeIOA2Core.h"
static constexpr uint32_t kIoa2OutSteadyLag = 960u;
static constexpr uint32_t kIoa2Slew19_2Cum0 = 716u;
static constexpr uint32_t kIoa2Slew19_2Cum1 = 1126u;
static constexpr uint32_t kIoa2Slew19_2Cum2 = 1280u;
static void absolutetime_to_nanoseconds(uint64_t ticks, uint64_t *ns) { *ns = (ticks * 1000000ULL) / 19200ULL; }
uint64_t ioa2ElapsedHwFrames(uint64_t anchor, uint64_t now);
uint64_t ioa2HwToSampleFrames(uint64_t hw);
static NativeIOA2SharedState io;
static NativeIOA2ClockState outClock;
static NativeIOA2Slew slew={1,{716,1126,1280}};
static uint64_t outStamp=0, dmaIn=0, dmaOut=0, mockClientOutPos=0;
static int16_t sr[4096*2],mr[4096];
extern "C" void native_ioa2_on_output_dma(uint32_t route,uint64_t frames,uint64_t h){
  CHECK(route==NATIVE_IOA2_ROUTE_SPEAKER); dmaOut=frames;
  uint64_t sample=0,host=0;
  if(native_ioa2_clock_on_dma(&outClock,&slew,frames,h,&sample,&host))outStamp=sample;
}
extern "C" void native_ioa2_on_input_dma(uint64_t frames,uint64_t){dmaIn=frames;}
extern "C" uint64_t native_ioa2_client_output_pos(uint32_t route){
  return route==NATIVE_IOA2_ROUTE_SPEAKER ? mockClientOutPos : 0;
}
'''
    host = host.replace(
        "static struct {\n    uint32_t token",
        defs
        + "\nstatic struct {\n"
        "    unsigned wakeSeq,sleepAcked,sleepRequested,sleepSeq,ringHead,ringCount;int lock,ringLock;\n"
        "    bool wasSleeping; uint64_t stopAsked;\n"
        "    struct {uint32_t length; uint8_t data[GPR_MAX_PACKET];} *ring;\n"
        "    NativeIOA2SharedState *ioa2;\n"
        "    uint32_t ioa2OutEpoch; uint64_t ioa2OutPos; uint64_t ioa2OutDone; uint32_t ioa2OutWaitFrames; bool ioa2OutDoneLatched; bool ioa2Slew19_2; uint32_t ioa2OutSlotEpoch[AR_STREAM_SLOTS];\n"
        "    uint32_t ioa2InEpoch; uint64_t ioa2InPos; uint32_t ioa2InSlotEpoch[AR_STREAM_SLOTS];\n"
        "    uint32_t token",
    )
    host = host.replace("return clockMs*1000000;", "return clockMs*19200;")
    host = host.replace("int main(){", "void original_suite(){", 1)

    extra = r'''
static void *gAudioStorage=&gAudio;
static constexpr uint32_t kKeepMs=5000,kMessage=GPR_MAX_PACKET,kMillisecondScale=1,THREAD_UNINT=0;
static volatile uint64_t native_audio_requests[17];
static void IOLockLock(int){} static void IOLockUnlock(int){}
static void IOSimpleLockLock(int){} static void IOSimpleLockUnlock(int){}
static void IOLockWakeup(int,void*,bool){}
static void clock_interval_to_deadline(uint32_t dt,uint32_t,uint64_t *d){*d=clockMs+dt;}
static void IOLockSleepDeadline(int,void*,uint64_t,uint32_t);
extern "C" void native_ioa2_audio_tick(){}
'''
    extra += "\n".join(
        extract(src, s)
        for s in (
            "void wakeAudioLoop() {",
            "bool nextServeAnswer(",
            "int sheng_audio_request(",
            "void serve(uint32_t ms) {",
        )
    )
    extra += r'''
static void initTest(){
  reset(); io={}; gAudio.ioa2=&io; io.speaker_ring=sr; io.mic_ring=mr;
  gAudio.ioa2OutEpoch=0; gAudio.ioa2OutPos=0; gAudio.ioa2OutDone=0; gAudio.ioa2OutWaitFrames=0; gAudio.ioa2OutDoneLatched=false; gAudio.ioa2Slew19_2=true;
  std::memset(gAudio.ioa2OutSlotEpoch,0,sizeof gAudio.ioa2OutSlotEpoch);
  gAudio.ioa2InEpoch=0; gAudio.ioa2InPos=0;
  std::memset(gAudio.ioa2InSlotEpoch,0,sizeof gAudio.ioa2InSlotEpoch);
  io.speaker_volume=100; io.speaker_running=1; io.output_epoch=1; io.speaker_anchor_host=mach_absolute_time();
  native_ioa2_clock_reset(&outClock,mach_absolute_time());
  outStamp=0; dmaIn=0; dmaOut=0; mockClientOutPos=0;
  std::memset(sr,0,sizeof sr); std::memset(mr,0,sizeof mr);
}
static void refill(){
  int idx=-1; uint32_t tok=UINT32_MAX;
  for(int i=0;i<8;++i) if(gAudio.playback.slot[i].active && gAudio.playback.slot[i].token<tok){idx=i; tok=gAudio.playback.slot[i].token;}
  CHECK(idx>=0); clockMs+=10; handle(completion(gAudio.playback,(unsigned)idx)); CHECK(gAudio.inFlight==4);
}
static int which=0, hold=1, waits=0;
struct End{};
static void IOLockSleepDeadline(int,void*,uint64_t deadline,uint32_t) {
  if(++waits>1) throw End{};
  const uint32_t seen=gAudio.wakeSeq;
  clockMs+=hold;
  if(which==2) { CHECK(!sheng_audio_request(ShengAudioStartOutput)); }
  else if(which==4) { io.mic_running=1; io.mic_anchor_host=mach_absolute_time(); ++io.input_epoch; wakeAudioLoop(); }
  else {
    io.speaker_running=1; io.speaker_anchor_host=mach_absolute_time(); ++io.output_epoch; wakeAudioLoop();
  }
  if(gAudio.wakeSeq==seen) clockMs=deadline;
}

int main(){
  // 1. Warm start & restart within 5 s keepalive (holds silence for 960+1280=2240 frames, then reads from 0)
  initTest(); startOutput();
  CHECK(gAudio.ioa2OutEpoch==1 && gAudio.ioa2OutPos==0 && gAudio.ioa2OutWaitFrames==2240-1920);
  io.speaker_running=0;
  for(int i=0;i<100;++i) refill();
  CHECK(gAudio.running && control.out_frames==48000);
  native_ioa2_clock_reset(&outClock,mach_absolute_time()); io.speaker_anchor_host=mach_absolute_time();
  outStamp=0; dmaOut=0;
  io.speaker_running=1; ++io.output_epoch; std::memset(sr,0,sizeof sr);
  // Old keepalive slots complete without advancing new epoch's DMA clock; new epoch starts with waitFrames
  refill(); CHECK(dmaOut==0 && outStamp==0 && gAudio.ioa2OutEpoch==2 && gAudio.ioa2OutPos==0);
  refill(); CHECK(dmaOut==0 && outStamp==0 && gAudio.ioa2OutPos==0);
  refill(); CHECK(dmaOut==0 && outStamp==0 && gAudio.ioa2OutPos==0);
  refill(); CHECK(dmaOut==0 && outStamp==0 && gAudio.ioa2OutPos==160);
  // First real WRITE_DONE of epoch 2 latches dmaOut to elapsedHw (50 ms = 2400 frames)
  refill(); CHECK(gAudio.ioa2OutDoneLatched && dmaOut==2400 && gAudio.ioa2OutPos>0);
  refill(); CHECK(dmaOut==2880);
  // Run past wrap 3 (300 ms = 30 more refills) and verify steady lag is 960 frames behind S_now
  for(int i=0;i<30;++i) refill();
  CHECK(outStamp>=12288);
  {
    const uint64_t sNow = ioa2HwToSampleFrames(ioa2ElapsedHwFrames(io.speaker_anchor_host, mach_absolute_time()));
    CHECK(sNow > gAudio.ioa2OutPos && (sNow - gAudio.ioa2OutPos) >= 480 && (sNow - gAudio.ioa2OutPos) <= 1440);
  }

  // 2. Cold restart with 120 ms priming delay (matches real stock-graph amp power-up + priming)
  initTest(); startOutput(); stopOutput();
  CHECK(gAudio.outputRetry==0 && gAudio.ioa2OutPos==0 && gAudio.ioa2OutEpoch==0);
  ++io.output_epoch; io.speaker_anchor_host=mach_absolute_time();
  native_ioa2_clock_reset(&outClock,mach_absolute_time());
  outStamp=0; dmaOut=0;
  // Simulate 120 ms elapsed during startOutput() amp power-up + priming (wrap 1 already fired via fallback tick)
  clockMs += 120;
  {
    NativeIOA2Timebase tb={}; native_ioa2_timebase_init(48000,1000000000,19200000,&tb);
    uint64_t s=0,h=0;
    CHECK(native_ioa2_clock_tick(&outClock,&tb,&slew,mach_absolute_time(),&s,&h) && s==4096);
    outStamp=s;
  }
  startOutput();
  CHECK(gAudio.running && gAudio.ioa2OutEpoch==2 && gAudio.ioa2OutWaitFrames==0 && gAudio.ioa2OutPos>3000 && gAudio.ioa2OutPos<6000);
  // First WRITE_DONE latches dmaOut at 130 ms = 6240 frames, so wrap 2 (9318) fires ~64 ms later without freeze
  refill(); CHECK(gAudio.ioa2OutDoneLatched && dmaOut==6240);
  for(int i=0;i<7;++i) refill();
  CHECK(outStamp==8192);

  // 3. Mic origin and normal vs fault restart backoff
  initTest(); io.mic_running=1; io.input_epoch=1; io.mic_anchor_host=mach_absolute_time();
  startInput();
  ArAnswer c=completion(gAudio.capture,0); c.data_bytes=4; c.offset=8;
  int16_t samples[]={1234,-2345}; std::memcpy(dma+kCapOffset+8,samples,4);
  handle(c);
  CHECK(mr[0]==1234 && mr[1]==-2345 && mr[960]==0 && dmaIn==2 && gAudio.ioa2InPos==2);
  stopInput(); CHECK(!gAudio.capturing && gAudio.inputRetry==0);
  ++io.input_epoch; startInput(); CHECK(gAudio.capturing);
  gAudio.inputFault=true; stopInput(); CHECK(!gAudio.capturing && gAudio.inputRetry==clockMs+1000);

  // 4a. Producer stall with cpos==0
  initTest(); clockMs += 120; // past startup lag
  {
    const uint64_t sNow = ioa2HwToSampleFrames(ioa2ElapsedHwFrames(io.speaker_anchor_host, mach_absolute_time()));
    const uint64_t startPos = sNow - (kIoa2OutSteadyLag + (kIoa2Slew19_2Cum2 - (ioa2ElapsedHwFrames(io.speaker_anchor_host, mach_absolute_time()) - sNow)));
    sr[(startPos % 4096) * 2] = 16000;
    startOutput();
    CHECK(((int16_t*)dma)[0]==6286 && sr[(startPos % 4096) * 2]==0);
  }
  for(int i=0;i<10;++i) refill();
  CHECK(((int16_t*)dma)[2*256]==0);

  // 4b. Normal playback with realistic cpos = S_now + 656 (must NOT zero!) & stall boundary
  initTest(); clockMs += 120;
  {
    const uint64_t sNow = ioa2HwToSampleFrames(ioa2ElapsedHwFrames(io.speaker_anchor_host, mach_absolute_time()));
    const uint64_t startPos = sNow - (kIoa2OutSteadyLag + (kIoa2Slew19_2Cum2 - (ioa2ElapsedHwFrames(io.speaker_anchor_host, mach_absolute_time()) - sNow)));
    sr[(startPos % 4096) * 2] = 16000;
    sr[((startPos + 480) % 4096) * 2] = 16000;
    sr[((startPos + 1920) % 4096) * 2] = 16000;
    mockClientOutPos = startPos + 480;
    startOutput();
    int16_t s1=((int16_t*)(dma+kPeriodBytes))[0];
    CHECK(((int16_t*)dma)[0]==6286 && s1>-100 && s1<100);
    mockClientOutPos = sNow + 656;
    refill();
    CHECK(((int16_t*)(dma+4*kPeriodBytes))[0]>6000);
  }

  // 5. Instant wakeup (0 ms extra poll wait for all 20 cases)
  for(which=0;which<5;++which) for(int n:{1,250,500,900}){
    initTest(); io.speaker_running=0; if(which==2) gAudio.ioa2=nullptr;
    gAudio.lock=1; waits=0; hold=n; uint64_t start=clockMs;
    try{ serve(0); }catch(const End&){}
    CHECK(clockMs-start==(unsigned)n);
    CHECK(gAudio.running==(which!=4));
    CHECK(gAudio.capturing==(which==4));
  }

  // 6. Check-then-sleep race
  initTest(); io.speaker_running=0; gAudio.lock=1;
  uint32_t snap=gAudio.wakeSeq;
  io.speaker_running=1; ++io.output_epoch; wakeAudioLoop();
  uint64_t t0=clockMs; ArAnswer dummy={};
  CHECK(!nextServeAnswer(dummy, 1000, snap));
  CHECK(clockMs==t0);

  // 7. 24 MHz timebase mode (no 19.2 MHz ZTS slew): startLag == 960, identity hw->sample mapping
  initTest(); gAudio.ioa2Slew19_2=false;
  CHECK(ioa2HwToSampleFrames(0)==0 && ioa2HwToSampleFrames(4096)==4096 && ioa2HwToSampleFrames(20000)==20000);
  sr[0]=12000; sr[1]=12000;
  startOutput();
  // 4 priming periods = 1920 frames: first 960 frames are wait silence, next 960 frames read from ring[0..959]
  CHECK(gAudio.ioa2OutEpoch==1 && gAudio.ioa2OutWaitFrames==0 && gAudio.ioa2OutPos==960);
  const int16_t *p2=(const int16_t *)(gAudio.bufferVa + 2*gAudio.periodBytes);
  CHECK(p2[0]!=0 || p2[1]!=0);
  stopOutput();

  printf("PASS audio ioa2 bridge: %u checks\n", checks);
  return 0;
}
'''

    with tempfile.TemporaryDirectory(prefix="sheng-audio-ioa2-host-") as tmpdir:
        out = Path(tmpdir)
        helper_sigs = ("uint64_t ioa2ElapsedHwFrames(", "uint64_t ioa2HwToSampleFrames(")
        (out / "audio-lifecycle-production.inc").write_text(
            "\n".join(extract(src, s) for s in (*helper_sigs, *sigs)) + "\n"
        )
        (out / "bridge_test.cpp").write_text(host + extra)
        common = [
            "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
            "-I", str(PKG), "-I", str(IOA2 / "include"), "-DSHENG_NATIVE_IOA2_AUDIO=1",
        ]
        objects = []
        for source in (PKG / "ShengGpr.c", PKG / "ShengAudioReach.c", PKG / "ShengCs35l43.c", IOA2 / "src/NativeIOA2Core.c"):
            obj = out / (source.stem + ".o")
            sp.run(["cc", "-std=c11", *common, "-c", str(source), "-o", str(obj)], check=True)
            objects.append(str(obj))
        exe = out / "audio-ioa2-bridge-host"
        sp.run(["c++", "-std=c++17", *common, "-I", str(out), str(out / "bridge_test.cpp"), *objects, "-o", str(exe)], check=True)
        res = sp.run(
            [str(exe)],
            capture_output=True,
            text=True,
            timeout=10,
            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"},
        )
        print(res.stdout.strip())
        if res.stderr:
            print(res.stderr, end="")
        return 0 if res.returncode == 0 and res.stdout.startswith("PASS") else 1


if __name__ == "__main__":
    raise SystemExit(main())
