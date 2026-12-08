#include "client.h"
#include "retroachievements_host.h"
#include "host_osd.h"
#include "mod_plugins.h"
#include "mod_runtime.h"
#include "texture_image_decode.h"
#include "psx_path_utf8.h"
#include "psx_ra_identity.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

extern "C" uint8_t* memory_get_ram_ptr();
extern "C" uint8_t* memory_get_scratchpad_ptr();
extern "C" int g_psx_render_pass_active;
#if defined(PSX_RA_TEST_HOST)
std::unique_ptr<psxra::Services> psx_ra_test_services();
#endif
namespace {
constexpr const char* package="psx.integration.retroachievements";
constexpr const char* feature="retroachievements";
uint64_t memory_reads=0, short_reads=0, shown_popups=0;
uint64_t now(){return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
uint32_t RC_CCONV read(uint32_t address,uint8_t* out,uint32_t bytes,rc_client_t*) {
#if !defined(PSX_NO_DEBUG_TOOLS)
    ++memory_reads;
#endif
    const auto count=psxra::read_memory(address,out,bytes,memory_get_ram_ptr(),memory_get_scratchpad_ptr());
#if !defined(PSX_NO_DEBUG_TOOLS)
    if(count<bytes)++short_reads;
#endif
    return count;
}
struct State {
    std::unique_ptr<psxra::Client> client;
    bool notifications=true, enabled=false, overview=false, overview_badge_busy=false, overview_fetch_pending=false;
    size_t overview_index=0;
    uint64_t overview_generation=0;
    uint32_t overview_badge[64*64]{};
    uint64_t until=0, generation=0;
    psxra::Popup popup;
    ~State(){client.reset();}
} state;
void ensure() {
    if(state.client)return;
#if defined(PSX_RA_TEST_HOST)
    auto services=psx_ra_test_services();
#else
    auto services=psxra::windows_services(L"PSXRecomp/RetroAchievements/Casual",PSX_RA_APPLICATION);
#endif
    if(!services)return;
    state.client=std::make_unique<psxra::Client>(std::move(services),read);state.client->restore();
}
void show(const uint32_t* badge=nullptr,int bw=0,int bh=0) {
    if(!state.notifications || now()>=state.until)return;
    host_osd_achievement(state.popup.title.c_str(),state.popup.description.c_str(),state.popup.points,badge,bw,bh,(int)(state.until-now()));
}
void popup_tick() {
    if(!state.client || !state.notifications || now()<state.until)return;
    if(!state.client->take_popup(state.popup))return;
    ++shown_popups;
    state.until=now()+5000;const auto generation=++state.generation;show();
    if(state.popup.badge_url.empty())return;
    state.client->download_badge(state.popup.badge_url,[generation](psxra::Response response) {
        if(generation!=state.generation || !state.notifications || now()>=state.until || response.status!=200)return;
        DecodedTextureImage image;std::string error;
        if(!texture_image_decode((const uint8_t*)response.body.data(),response.body.size(),256*256*4,image,error) || !image.width || !image.height)return;
        uint32_t badge[64*64];
        for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x) {
            const auto* p=&image.rgba[((size_t)(y*image.height/64)*image.width+(x*image.width/64))*4];
            badge[y*64+x]=(uint32_t(p[3])<<24)|(uint32_t(p[0])<<16)|(uint32_t(p[1])<<8)|p[2];
        }
        show(badge,64,64);
    });
}
void overview_show(bool fetch) {
    if(!state.client || !state.overview)return;
    auto entries=state.client->achievements();if(entries.empty()){state.overview=false;host_osd_achievement_overview(nullptr,nullptr,nullptr,nullptr);return;}
    state.overview_index%=entries.size();const auto& a=entries[state.overview_index];
    const auto status=state.client->status();char heading[160];
    std::snprintf(heading,sizeof heading,"%u / %u - %s - Official account: %u / %u",unsigned(state.overview_index+1),unsigned(entries.size()),a.unlocked?"Officially unlocked":"Locked",status.unlocked,status.total);
    host_osd_achievement_overview(heading,a.title.c_str(),a.description.c_str(),state.overview_badge);
    if(fetch)state.overview_fetch_pending=true;
    if(state.overview_fetch_pending && !state.overview_badge_busy && !a.badge_url.empty()) {
        state.overview_fetch_pending=false;state.overview_badge_busy=true;
        const auto generation=++state.overview_generation;
        state.client->download_badge(a.badge_url,[generation](psxra::Response response){
            state.overview_badge_busy=false;
            if(!state.overview || generation!=state.overview_generation || response.status!=200)return;
            DecodedTextureImage image;std::string error;
            if(!texture_image_decode((const uint8_t*)response.body.data(),response.body.size(),256*256*4,image,error) || !image.width || !image.height)return;
            for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){auto p=&image.rgba[((size_t)(y*image.height/64)*image.width+x*image.width/64)*4];state.overview_badge[y*64+x]=(uint32_t(p[3])<<24)|(uint32_t(p[0])<<16)|(uint32_t(p[1])<<8)|p[2];}
            overview_show(false);
        });
    }
}
void activate() {
    ensure();if(!state.client)return;
    state.enabled=true;state.overview=false;++state.overview_generation;
    host_osd_achievement_overview(nullptr,nullptr,nullptr,nullptr);
    char option[16]{};
    state.notifications=!psx_mod_option_value(package,feature,"notifications",option,sizeof(option)) || std::strcmp(option,"false")!=0;
    state.client->set_notifications(state.notifications);
    host_osd_clear_achievement();state.until=0;++state.generation;
    // Activation runs once for each PLAY, before guest execution. A reset only
    // clears trigger progress; it deliberately retains official unlock flags.
    state.client->start_session(psx_path::utf8(PSXRecompV4::mod_runtime_original_disc_path()));
#if defined(PSX_RA_TEST_HOST)
    const auto deadline=now()+1000; // exercise the real timeout branch with held mock HTTP
#else
    const auto deadline=now()+15000;
#endif
    while(state.client->status().busy && now()<deadline) {
        state.client->pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if(state.client->status().busy)state.client->cancel_session_sync();
    if(!state.client->status().ready) {
        state.until=now()+8000;
        host_osd_achievement("RetroAchievements unavailable",
            "Official status could not be refreshed. Achievements are inactive. Check your connection and restart the game.",0,nullptr,0,0,8000);
    }
}
void frame() {
    if(!state.client || g_psx_render_pass_active)return;
    if(state.enabled){state.client->frame();popup_tick();}else state.client->pump();
    if(state.overview && state.overview_fetch_pending && !state.overview_badge_busy)overview_show(true);
}
void restored(){if(state.client)state.client->reset();}
void session_reset() {
    state.enabled=false;state.overview=false;state.overview_fetch_pending=false;
    ++state.generation;++state.overview_generation;state.until=0;
    host_osd_clear_achievement();host_osd_achievement_overview(nullptr,nullptr,nullptr,nullptr);
    if(state.client){state.client->set_notifications(false);state.client->select_disc("");}
}
}
#if !defined(PSX_NO_DEBUG_TOOLS)
extern "C" int psx_ra_diagnostics_json(char* out,uint32_t capacity) {
    if(!out || !capacity)return 0;
    auto d=state.client?state.client->diagnostics():psxra::Diagnostics{};
    auto s=state.client?state.client->status():psxra::Status{};
    const int n=std::snprintf(out,capacity,"{\"enabled\":%s,\"logged_in\":%s,\"busy\":%s,\"ready\":%s,\"game_id\":%u,\"frames\":%llu,\"reads\":%llu,\"short_reads\":%llu,\"active\":%u,\"unsupported\":%u,\"triggered\":%u,\"award_requests\":%u,\"award_accepted\":%u,\"last_award_http\":%d,\"last_award_id\":%u,\"unlocked\":%u,\"total\":%u,\"popups\":%llu}",state.enabled?"true":"false",s.logged_in?"true":"false",s.busy?"true":"false",s.ready?"true":"false",d.game_id,(unsigned long long)(state.client?state.client->evaluated_frames():0),(unsigned long long)memory_reads,(unsigned long long)short_reads,d.active,d.unsupported,d.triggered,d.award_requests,d.award_accepted,d.last_award_http,d.last_award_id,s.unlocked,s.total,(unsigned long long)shown_popups);
    return n>=0 && (unsigned)n<capacity;
}
#endif
extern "C" int psx_ra_overview_key(int action) {
    if(!state.enabled || !state.client || !state.client->status().ready || !state.client->status().logged_in)return 0;
    if(action==0)state.overview=!state.overview;
    else if(!state.overview)return 0;
    else {const auto count=state.client->achievements().size();if(count)state.overview_index=(state.overview_index+count+(action<0?-1:1))%count;}
    ++state.overview_generation;std::memset(state.overview_badge,0,sizeof state.overview_badge);
    if(state.overview)overview_show(true);else host_osd_achievement_overview(nullptr,nullptr,nullptr,nullptr);
    return 1;
}
PSX_MOD_CONSTRUCTOR(psx_register_retroachievements) {
    psx_mod_register_session_reset_plugin("psx.retroachievements",session_reset);
    psx_mod_register_activation_plugin("psx.retroachievements",activate);
    psx_mod_register_vblank_plugin("psx.retroachievements",frame);
    psx_mod_register_savestate_plugin("psx.retroachievements",restored);
}
#if defined(RECOMP_LAUNCHER) && defined(RECOMP_LAUNCHER_HAS_MOD_ACCOUNTS)
int psx_ra_account_status(const char* path,int enabled,RecompLauncherCModAccountState* out) {
    if(!out)return 0;*out={};
    std::snprintf(out->notice,sizeof(out->notice),"Casual mode only. Sign-in is remembered using a token in Windows Credential Manager; your password is never saved. Enable the mod to earn achievements during gameplay.");
    state.enabled=enabled!=0;
    if(!enabled){state.overview=false;state.overview_fetch_pending=false;++state.overview_generation;host_osd_achievement_overview(nullptr,nullptr,nullptr,nullptr);}
    // Account status may load the official summary while disabled; frame()
    // still gates all achievement evaluation on the mod's enabled state.
    ensure();if(state.client){state.client->select_disc(path?path:"");state.client->pump();}
    if(!state.client){std::snprintf(out->status,sizeof(out->status),"RetroAchievements is unavailable.");return 1;}
    auto s=state.client->status();out->logged_in=s.logged_in;out->busy=s.busy;
    out->unlocked=s.unlocked;out->total=s.total;
    std::snprintf(out->username,sizeof(out->username),"%s",s.username.c_str());
    std::snprintf(out->status,sizeof(out->status),"%s",s.message.c_str());
    if(!enabled && s.logged_in)std::snprintf(out->status,sizeof(out->status),"Disabled. Secure sign-in retained; achievements are inactive.");
    std::snprintf(out->game,sizeof(out->game),"%s",s.game.c_str());
#if defined(RECOMP_LAUNCHER_HAS_MOD_ACCOUNT_LINKS)
    if(s.ready && s.game_id) {
        std::snprintf(out->page_url,sizeof(out->page_url),"https://retroachievements.org/game/%u",s.game_id);
        std::snprintf(out->page_label,sizeof(out->page_label),"View achievements");
    }
#endif
    return 1;
}
void psx_ra_login(const char* user,const char* password){ensure();if(state.client)state.client->login(user,password);}
void psx_ra_logout(){state.enabled=false;state.overview=false;state.overview_fetch_pending=false;++state.overview_generation;host_osd_achievement_overview(nullptr,nullptr,nullptr,nullptr);if(state.client){state.client->logout();state.client.reset();}host_osd_clear_achievement();state.until=0;++state.generation;}
#endif
