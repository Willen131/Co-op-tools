// Purpose: Deterministic camera, waveform and caption regression checks
// Entry: main
// Layer: L4 tests
// Thread: Single test thread
// Ownership: Synthetic data only
// License: GPL-3.0
#include "../src/timeline.h"
#include <array>
#include <cmath>
#include <stdexcept>
using namespace coop::capture_studio;
static void check(bool ok) { if (!ok) throw std::runtime_error("timeline"); }
int main() {
    Spring a{0}, b{0};
    a.step(1,6,.2);
    for (int i=0;i<20;++i) b.step(1,6,.01);
    check(std::abs(a.position-b.position)<1e-10);
    Camera camera;
    std::array clicks{Click{12,.85,.25}};
    Pose pose;
    for (int i=0;i<45;++i) pose=camera.advance(i,clicks,true);
    check(pose.zoom>1.8 && pose.yaw<-4 && pose.pitch<-1);
    Pixels frame(320*180,0xff010203), dst;
    project(frame,dst,320,180,pose,true);
    check(dst.front()!=frame.front() && dst[90*320+160]==frame.front());
    for(int i=45;i<180;++i) pose=camera.advance(i,clicks,true);
    check(std::abs(pose.zoom-1)<.001);
    Camera follow;
    Click pointer{60,.15,.70};
    for (int i=0;i<90;++i) pose=follow.advance(i,clicks,false,1.85,60,&pointer);
    check(pose.zoom>1.8 && pose.x<.20 && pose.y>.65);
    Pixels plain;
    project(frame,plain,320,180,{},true);
    project(frame,dst,320,180,{},true,0,clicks,16,30);
    check(plain!=dst && plain[12*320+20]!=frame.front() && plain[12*320+160]==frame.front());
    project(frame,dst,320,180,{},true,0,clicks,20,30);
    check(dst!=plain);
    Edit fast;
    fast.frameRate=60;
    fast.trim(30,90,120);
    fast.cues={{600,1300,L"60 fps"}};
    check(fast.caption(35).empty() && !fast.caption(36).empty());
    check(parseSrt(fast.subtitles()).front().start==100);
    Edit edit;
    edit.trim(-1,75,60);
    check(edit.first==0 && edit.end==60);
    edit.trim(24,45,60);
    edit.cues=parseSrt("\xef\xbb\xbf" "1\r\n00:00:00,900 --> 00:00:01,200\r\n字幕\r\nLine 2\r\n");
    check(edit.caption(26).empty() && edit.caption(27)==L"字幕\nLine 2" && edit.caption(36).empty());
    try { (void)parseSrt("00:00:00,010 --> 00:00:00,000\nbad"); check(false); }
    catch(const std::invalid_argument&) {}
    Edit cuts;
    cuts.trim(0,360,360);
    check(cuts.split(90) && cuts.split(240) && !cuts.split(240));
    check(cuts.remove(90) && cuts.length()==210 && cuts.source(90)==240);
    cuts.clips.back().speed=2;
    cuts.trim(0,360,360);
    check(cuts.length()==150 && cuts.source(120)==300 && cuts.output(300)==120);
    cuts.cues={{2000,9500,L"Caption"}};
    auto parts=parseSrt(cuts.subtitles());
    check(parts.size()==2 && parts[0].start==2000 && parts[0].end==3000);
    check(parts[1].start==3000 && parts[1].end==3750);
    std::array<uint32_t,8> colors{};
    for (int i=0;i<8;++i) {
        project(frame,dst,320,180,{},true,i);
        colors[i]=dst.front();
        for (int j=0;j<i;++j) check(colors[j]!=colors[i]);
    }
    auto bars=waveform(std::array{0.f,.1f,.7f,0.f},4);
    check(!bars[0] && bars[2]>bars[1] && !bars[3]);
    check(waveform(std::array{.02f,.02f},3)[1]==0);

    // Ripple delete (true erase, shortened duration, exact splice point)
    Edit rd;
    rd.trim(0,120,120);
    check(rd.split(30) && rd.split(90) && rd.clips.size()==3);
    int splice=-1;
    check(rd.rippleDeleteAt(45,&splice) && rd.clips.size()==2 && !rd.hasDeleted());
    check(rd.length()==60 && rd.first==0 && rd.end==60 && splice==30);
    check(rd.source(29)==29 && rd.source(30)==90 && rd.source(59)==119);
    check(rd.rippleDeleteAt(40,&splice) && rd.clips.size()==1 && rd.length()==30 && rd.end==30 && splice==29);
    check(!rd.rippleDeleteAt(10,&splice) && !rd.rippleDelete(0,&splice) && rd.clips.size()==1);
    Edit rdTrim;
    rdTrim.trim(0,90,90);
    check(rdTrim.split(30) && rdTrim.split(60));
    rdTrim.trim(35,55,90);
    check(!rdTrim.rippleDelete(1,&splice) && rdTrim.clips.size()==3 && rdTrim.first==35 && rdTrim.end==55);
    check(!rdTrim.rippleDeleteAt(-1) && !rdTrim.rippleDeleteAt(90));

    // trimHeadTo (Q)
    Edit th;
    th.trim(0,120,120);
    check(th.split(60));
    int ph=-1;
    check(!th.trimHeadTo(0,&ph) && !th.trimHeadTo(60,&ph) && !th.trimHeadTo(120,&ph));
    check(th.trimHeadTo(20,&ph) && th.clips[0].begin==20 && th.clips[0].end==60);
    check(th.length()==100 && th.first==0 && th.end==100 && ph==0 && th.source(0)==20 && th.source(40)==60);
    check(th.trimHeadTo(55,&ph) && th.clips[1].begin==75 && th.length()==85 && th.end==85 && ph==40 && th.source(40)==75);
    Edit thFast;
    thFast.trim(0,60,60);
    thFast.clips[0].setSpeed(2,1);
    thFast.trim(0,thFast.length(),60);
    check(thFast.trimHeadTo(10,&ph) && thFast.clips[0].begin==20 && thFast.length()==20 && ph==0 && thFast.source(0)==20);

    // trimTailTo (W)
    Edit tt;
    tt.trim(0,120,120);
    check(tt.split(60));
    check(!tt.trimTailTo(0,&ph) && !tt.trimTailTo(60,&ph) && !tt.trimTailTo(120,&ph));
    check(tt.trimTailTo(40,&ph) && tt.clips[0].begin==0 && tt.clips[0].end==40);
    check(tt.length()==100 && tt.first==0 && tt.end==100 && ph==39 && tt.source(39)==39 && tt.source(40)==60);
    check(tt.trimTailTo(80,&ph) && tt.clips[1].begin==60 && tt.clips[1].end==100);
    check(tt.length()==80 && tt.first==0 && tt.end==80 && ph==79 && tt.source(79)==99);
    Edit ttSlow;
    ttSlow.trim(0,20,20);
    ttSlow.clips[0].setSpeed(1,2);
    ttSlow.trim(0,ttSlow.length(),20);
    check(ttSlow.trimTailTo(20,&ph) && ttSlow.clips[0].end==10 && ttSlow.length()==20 && ph==19);

    // canvasScale (0.80 vs 1.00 vs 1.06 + clamp bounds)
    Pixels s080, s100, s106, sMin, sLow, sMax, sHigh;
    project(frame,s080,320,180,{},true,0,{},0,30,0,0,1.0,0.80);
    project(frame,s100,320,180,{},true,0,{},0,30,0,0,1.0,1.00);
    project(frame,s106,320,180,{},true,0,{},0,30,0,0,1.0,1.06);
    check(s100==plain);
    auto countInterior=[&](const Pixels& p) {
        size_t n=0;
        for (uint32_t px : p) if (px==frame.front()) ++n;
        return n;
    };
    check(countInterior(s080)<countInterior(s100) && countInterior(s100)<countInterior(s106));
    check(s080[16*320+160]!=frame.front() && s100[16*320+160]==frame.front() && s106[16*320+160]==frame.front());
    check(s080[8*320+160]!=frame.front() && s100[8*320+160]!=frame.front() && s106[8*320+160]==frame.front());
    project(frame,sMin,320,180,{},true,0,{},0,30,0,0,1.0,0.70);
    project(frame,sLow,320,180,{},true,0,{},0,30,0,0,1.0,0.50);
    project(frame,sMax,320,180,{},true,0,{},0,30,0,0,1.0,1.10);
    project(frame,sHigh,320,180,{},true,0,{},0,30,0,0,1.0,1.50);
    check(sLow==sMin && sHigh==sMax);

    // aspectMode (Auto / 16:9 / 9:16 / 4:3)
    Edit aspect;
    aspect.aspectMode=0;
    check(aspect.outputDimensions(320,180)==std::pair{320,180});
    aspect.aspectMode=1;
    check(aspect.outputDimensions(320,180)==std::pair{320,180});
    check(aspect.outputDimensions(240,180)==std::pair{320,180});
    check(aspect.outputDimensions(200,200)==std::pair{356,200});
    aspect.aspectMode=2;
    check(aspect.outputDimensions(320,180)==std::pair{320,570});
    aspect.aspectMode=4;
    check(aspect.outputDimensions(320,180)==std::pair{320,240});
    check(aspect.outputDimensions(240,180)==std::pair{240,180});
    check(aspect.outputDimensions(200,200)==std::pair{268,200});
    Pixels aspectDst;
    const auto [aw,ah]=aspect.outputDimensions(320,180);
    project(frame,aspectDst,320,180,{},false,0,{},0,30,aw,ah,1.0,1.0);
    check(aspectDst.size()==size_t(aw)*ah && aspectDst[120*320+160]==frame.front() && aspectDst[5*320+160]!=frame.front());
}
