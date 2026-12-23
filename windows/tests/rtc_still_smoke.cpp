#include "encode/webrtc_feedback.h"
using namespace tetherxdr;
int main() {
    constexpr uint64_t sec = 1000000;
    ClientWebRtcNetworkStats net{20000,0,45,18000};
    WebRtcFeedbackController ctl;
    for (auto start : {350u,1500u,2500u,4500u}) {
        ctl.Reset(start,40000,120);
        auto target=start;
        for (auto i=1u;i<=15;++i) {
            auto now=i*sec;
            auto d=ctl.Update(now,{target,40,&net,now,21000,now,0,35,120});
            if (d.bitrate_kbps < target || d.bitrate_kbps > 6000) return 1;
            target=d.bitrate_kbps;
        }
        if (target != 6000) return 2;
    }
    ctl.Reset(1500,2000,120);
    for (auto i=1u;i<=10;++i) {
        auto now=i*sec;
        auto d=ctl.Update(now,{1500,20,&net,now,21000,now,0,0,120});
        if (d.bitrate_kbps>2000) return 3;
    }
    ctl.Reset(1500,40000,120);
    for (auto i=1u;i<=10;++i) {
        auto now=i*sec;
        auto d=ctl.Update(now,{1500,20,&net,now,420000,now,0,0,120});
        if (d.bitrate_kbps>1500) return 4;
    }
    WebRtcStillRefresh refresh;
    refresh.Refine(sec);
    for (int i=0;i<12;++i) if(!refresh.Due(sec+33000*i)) return 5;
    if(refresh.Due(2*sec)) return 6;
    WebRtcDetailPass p;
    p.Observe(sec,sec,true,50,2500,40000,120);
    p.Observe(2*sec,sec,true,50,2500,40000,120);
    if(p.Due(2*sec,2500)) return 7;
    p.Observe(2*sec,2*sec,true,50,2500,40000,120);
    if(p.Due(2*sec,2500)!=16000) return 8;
    p.Sent(2*sec,25000,2500);
    if(p.Due(2*sec+159999,2500)||!p.Due(2*sec+160000,2500)) return 9;
    p.Observe(3*sec,3*sec,false,0,2500,40000,120);
    if(p.Due(3*sec,2500)) return 10;
    for(int i=4;i<=5;++i)p.Observe(i*sec,i*sec,true,50,2500,4000,120);
    for(int i=0;i<24;++i) {
        auto t=5*sec+i*40000;
        if(!p.Due(t,2500)||p.Due(t,2500)>4000) return 11;
        p.Sent(t,300,2500);
    }
    if(p.Due(6*sec,2500)) return 12;
    return 0;
}
