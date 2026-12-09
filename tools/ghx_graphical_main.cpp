// Experimental standalone graphical front end. Judgment is the engine's
// Session; no scripts, song library or record submission in this target.
#include "ghx_paged_session.hpp"
#include "ghx_view.hpp"
#include "raylib.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
using namespace gh;
namespace {
constexpr int inputs[]={KEY_D,KEY_F,KEY_J,KEY_K};
constexpr Color colors[]={{170,110,240,255},{90,180,255,255},{100,220,150,255},{250,100,130,255}};
struct Resources {
    bool window=false,audio=false,musicReady=false;
    Music music{};
    ~Resources(){
        if(musicReady){StopMusicStream(music);UnloadMusicStream(music);}
        if(audio)CloseAudioDevice();
        if(window)CloseWindow();
    }
};
}
int main(int argc,char** argv){
    try{
        if(argc<2){std::cerr<<"usage: ghx-graphical-play CHART [--audio FILE] [--botplay] [--smoke]\n";return 2;}
        bool bot=false,smoke=false;std::string audio;
        for(int i=2;i<argc;++i){
            std::string_view opt=argv[i];
            if(opt=="--botplay")bot=true;
            else if(opt=="--smoke"){smoke=true;bot=true;}
            else if(opt=="--audio"&&i+1<argc)audio=argv[++i];
            else throw std::runtime_error("invalid option");
        }
        if(smoke&&!audio.empty())throw std::runtime_error("smoke mode is deterministic and silent");
        SessionConfig cfg;cfg.botplay=bot;cfg.practice=true;
        GhxPagingConfig paging;paging.lookAheadMs=2000;paging.retentionMs=500;
        GhxPagedSession play(argv[1],cfg,paging);
        const auto& chart=play.metadata();
        if(!bot&&chart.keysOf(1)!=4)throw std::runtime_error("manual graphical mode currently supports four player keys; use --botplay");
        Resources res;
        SetConfigFlags(FLAG_WINDOW_RESIZABLE|(smoke?FLAG_WINDOW_HIDDEN:0));
        InitWindow(1280,720,"Gods Hand - experimental GHX paged player");
        res.window=IsWindowReady();if(!res.window)throw std::runtime_error("window initialization failed");
        if(!audio.empty()){
            InitAudioDevice();res.audio=IsAudioDeviceReady();
            if(!res.audio)throw std::runtime_error("audio initialization failed");
            res.music=LoadMusicStream(audio.c_str());res.musicReady=IsMusicValid(res.music);
            if(!res.musicReady)throw std::runtime_error("cannot open audio stream");
            res.music.looping=false;
        }
        const double start=GetTime();double previous=-1500,audioEndWall=0,audioEndTime=0;
        bool started=false,ended=false,complete=false;
        uint64_t frames=0,visible=0,submitted=0;constexpr size_t drawBudget=40000;
        while(!WindowShouldClose()){
            const double frameStart=GetTime();PollInputEvents();
            double time=smoke?-1500+double(frames)*5:(frameStart-start)*1000-1500;
            if(res.musicReady&&time>=0){
                if(!started){PlayMusicStream(res.music);started=true;}
                if(!ended){
                    UpdateMusicStream(res.music);
                    double position=double(GetMusicTimePlayed(res.music))*1000;
                    if(IsMusicStreamPlaying(res.music))time=position;
                    else {ended=true;audioEndWall=frameStart;audioEndTime=std::max(previous,position);time=audioEndTime;}
                }else time=audioEndTime+(frameStart-audioEndWall)*1000;
            }
            time=std::max(previous,time);
            if(!bot)for(int lane=0;lane<4;++lane){
                if(IsKeyPressed(inputs[lane]))play.press(lane,time+chart.songOffsetMs);
                if(IsKeyReleased(inputs[lane]))play.release(lane,time+chart.songOffsetMs);
            }
            const double song=time+chart.songOffsetMs;play.update(song);play.clearEvents();
            previous=time;++frames;
            const int w=GetScreenWidth(),h=GetScreenHeight();
            const float receptor=95,pxPerMs=std::max(0.01f,(float(h)-receptor-55)/1900);
            const double from=song-100,to=song+1900;
            auto laneWidth=[&](int side){return float(w)*0.46f/float(chart.keysOf(side));};
            auto laneX=[&](int side,int lane){return float(w)*(side?0.52f:0.02f)+laneWidth(side)*(float(lane)+0.5f);};
            BeginDrawing();ClearBackground(Color{18,22,32,255});
            for(int s=0;s<2;++s)for(int l=0;l<chart.keysOf(s);++l){
                float x=laneX(s,l),width=std::max(1.0f,laneWidth(s)*0.78f);
                DrawRectangleRec({x-width/2,receptor-8,width,16},play.session().keyHeld(l)&&s?WHITE:Color{95,105,125,255});
            }
            auto stats=ghxVisibleNotes(play.session(),from,to,drawBudget,[&](const GhxVisibleNote& n){
                if(n.lane>=chart.keysOf(n.side))return;
                float x=laneX(n.side,n.lane),width=std::max(1.0f,laneWidth(n.side)*0.76f);
                Color c=n.kind==kMine?RED:colors[n.lane%4];
                float y=receptor+float(n.fromMs-song)*pxPerMs;
                float end=receptor+float(n.toMs-song)*pxPerMs;
                if(n.state==kHolding)y=std::max(y,receptor);
                if(n.sustain&&end>y)DrawRectangleRec({x-width*0.17f,y,width*0.34f,end-y},Fade(c,0.65f));
                if(n.head)DrawRectangleRec({x-width*0.5f,y-7,width,14},c);
            });
            visible+=stats.visible;submitted+=stats.submitted;
            const auto& session=play.session();
            std::string hud="Score "+session.score.str()+"   Combo "+session.combo.str()+"   Misses "+session.misses.str();
            DrawText(hud.c_str(),18,14,20,RAYWHITE);
            std::string status="GHX experimental | active "+std::to_string(play.activeNotes())+" | loaded "+std::to_string(play.loadedNotes())+
                " | visible "+std::to_string(stats.visible)+" | rendered "+std::to_string(stats.submitted);
            DrawText(status.c_str(),18,42,16,LIGHTGRAY);
            if(stats.visible>stats.submitted)DrawText("Graphics budget reached: judgment still processes every record",18,h-35,17,ORANGE);
            else DrawText(bot?"BOTPLAY - experimental, no record submission":"D F J K - practice mode, no record submission",18,h-35,17,LIGHTGRAY);
            EndDrawing();SwapScreenBuffer();
            if(play.allResolved()&&song>=chart.lengthMs+1000){complete=true;break;}
            if(smoke&&frames>=100000)throw std::runtime_error("graphical smoke frame budget exceeded");
            if(!smoke)WaitTime(std::max(0.0,1.0/120.0-(GetTime()-frameStart)));
        }
        if(smoke&&(!complete||play.loadedNotes()!=chart.rawNoteCount.sat64()||!play.session().misses.isZero()))
            throw std::runtime_error("graphical smoke incomplete");
        std::cout<<"{\"complete\":"<<(complete?"true":"false")<<",\"frames\":"<<frames
                 <<",\"loaded_notes\":"<<play.loadedNotes()<<",\"peak_active_notes\":"<<play.peakActiveNotes()
                 <<",\"visible_submissions\":"<<submitted<<",\"visible_total\":"<<visible
                 <<",\"score\":\""<<play.session().score.str()<<"\"}\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"GHX graphical: "<<e.what()<<'\n';return 1;}
}
