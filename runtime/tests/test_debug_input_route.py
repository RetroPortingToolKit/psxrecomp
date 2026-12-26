"""Exercise the actual debug route handlers/getters without SDL or a game.

Extract the unchanged function bodies from debug_server.c; stub only JSON and
responses. Live game qualification must additionally check native pad input.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def function(source, name):
    found = re.search(r"^(?:static )?(?:int|void) " + name + r"\([^\n]*\)\n\{.*?^\}",
                      source, re.M | re.S)
    if not found:
        raise ValueError("Missing source function: " + name)
    return found[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    args = parser.parse_args()
    runtime = Path(__file__).resolve().parents[1]
    source = (runtime / 'src/debug_server.c').read_text(encoding='utf-8')
    frontend = (runtime / 'src/main.cpp').read_text(encoding='utf-8')
    vblank = frontend[frontend.index('static NetplayVblankEpilogue sdl_vblank_present_body(void) {'):]
    poll_start = vblank.index('    debug_server_set_fmv_quiet(mdec_recently_active(2));')
    poll_end = vblank.index('    /* Always-on wall-time stamp', poll_start)
    input_poll = vblank[poll_start:poll_end]
    declarations = source.split('#define INPUT_ROUTE_MAX_STEPS', 1)[1].split(
        'static uint64_t s_input_route_start_frame = 0;', 1)[0]
    preamble = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdbool.h>
#define PSX_BSS
static uint64_t s_frame_count;
typedef struct { unsigned unused; } PsxFrameFingerprint;
#define PSX_FRAME_FINGERPRINT_INIT {0}
static int s_fp_reset_on_load;
static PsxFrameFingerprint s_fp;
static unsigned s_fp_head,s_fp_total;
static int s_input_override=-1,s_input_override_p2=-1;
static int s_digital_pad_injected_frame;
static int s_input_frames,s_input_frames_p2,s_axis_override,s_pad_type_override=-1;
static unsigned char s_axis_st[4],s_host_axes[4],s_host_lt,s_host_rt;
#ifndef PSX_MAX_PLAYERS
#define PSX_MAX_PLAYERS 8
#endif
static int s_pad_connected_override[8]={-1,-1,-1,-1,-1,-1,-1,-1};
static int s_input_override_tap[6]={-1,-1,-1,-1,-1,-1};
static int s_input_frames_tap[6];
static int polled_tap[PSX_MAX_PLAYERS];
static int s_host_layer;
static uint16_t s_host_buttons;
static char response[512];
static unsigned poll_calls, record_calls, watch_calls;
static void debug_server_poll(void){++poll_calls;}
static int mdec_recently_active(int frames){(void)frames;return 0;}
static void debug_server_set_fmv_quiet(int quiet){(void)quiet;}
static void debug_server_record_display_frame(void){}
#define PSX_HEADROOM_RECORD_FRAME() ((void)0)
static void debug_server_history_frame(void){}
/* Without a capture session the TCP route owns the pad overrides. With one,
 * the input script does: no script (0), port 1 only (1) or both ports (2). */
static int capture_script=-1,port2_connected;
static bool psx_capture_requested(void){return capture_script>=0;}
static void psx_capture_input(int *port1,int *port2){
    assert(capture_script>=0);
    if(!capture_script)return;
    *port1=0xfff7;*port2=capture_script==2?0xbfff:-1;
}
static int sio_get_pad_connected(int slot){assert(slot==1);return port2_connected;}
#ifndef PSX_NO_DEBUG_TOOLS
static void debug_server_wait_if_paused(void){}
static void debug_server_record_frame(void){++record_calls;++s_frame_count;}
static void debug_server_check_watchpoints(void){++watch_calls;}
static unsigned checkpoint_calls;static uint64_t checkpoint_frame;
static void tas_checkpoint_on_frame(uint64_t frame){++checkpoint_calls;checkpoint_frame=frame;}
#endif
static void send_ok(int id){(void)id;strcpy(response,"ok");}
static void send_err(int id,const char *text){(void)id;snprintf(response,sizeof response,"ERROR:%s",text);}
static void send_fmt(const char *format,...){va_list v;va_start(v,format);vsnprintf(response,sizeof response,format,v);va_end(v);}
static int json_get_int(const char *json,const char *key,int fallback){
    char name[80];snprintf(name,sizeof name,"\"%s\"",key);
    const char *p=strstr(json,name);if(!p)return fallback;
    p=strchr(p,':');assert(p);return atoi(p+1);
}
static const char *json_get_str(const char *json,const char *key,char *out,int size){
    char name[80];snprintf(name,sizeof name,"\"%s\":\"",key);
    const char *p=strstr(json,name);if(!p)return NULL;
    p+=strlen(name);int i=0;while(*p&&*p!='"'&&i<size-1)out[i++]=*p++;
    out[i]=0;return out;
}
static uint32_t hex_to_u32(const char *text){return (uint32_t)strtoul(text,NULL,16);}
static uint8_t clamp_u8_arg(int v,int fallback){return (uint8_t)(v<0?fallback:v>255?255:v);}
static int s_trigger_override;
static uint32_t s_trigger_lt,s_trigger_rt;
'''
    body = '\n'.join(function(source, name) for name in (
        'input_port_valid', 'arm_tap_pad', 'apply_set_input', 'handle_set_input', 'handle_press',
        'handle_clear_input', 'handle_input_route_clear', 'handle_input_route_append',
        'handle_input_route_start', 'handle_input_route_stop', 'handle_input_route_status',
        'input_route_loaded', 'debug_server_note_savestate_loaded',
        'input_route_next', 'debug_server_get_input_override',
        'debug_server_get_input_override_port2',
        'debug_server_get_input_override_tap'))
    checks = r'''
static void queue(void){
    handle_input_route_clear(1,"{}");
    handle_input_route_append(1,"{\"frames\":2,\"buttons\":32767}");
    handle_input_route_append(1,"{\"frames\":1,\"buttons\":65535}");
}
static void check_ports(void){
    /* Only seats this build has: anything else is refused and changes nothing. */
    char text[96];
    for(int port=0;port<=9;++port){
        const int valid=port>=1&&port<=PSX_MAX_PLAYERS;
        snprintf(text,sizeof text,"{\"buttons\":\"0xBFFF\",\"port\":%d}",port);
        handle_set_input(1,text);
        assert(!strncmp(response,valid?"ok":"ERROR:port must be 1 to ",valid?3:24));
        snprintf(text,sizeof text,"{\"buttons\":49151,\"port\":%d}",port);
        handle_press(1,text);
        assert(!strncmp(response,valid?"ok":"ERROR:port must be 1 to ",valid?3:24));
        assert((s_input_override==0xbfff)==(port==1));
        assert((s_input_override_p2==0xbfff)==(port==2&&PSX_MAX_PLAYERS>=2));
        for(int seat=3;seat<=8;++seat)
            assert((s_input_override_tap[seat-3]==0xbfff)==(seat==port&&seat<=PSX_MAX_PLAYERS));
        handle_clear_input(1,"{}");
    }
}
int main(void){
    check_ports();
#if PSX_MAX_PLAYERS < 8
    return 0;
#endif
    queue();s_input_override=123;s_input_override_p2=456;
    handle_input_route_start(1,"{\"port\":2,\"at_frame\":10}");
    assert(strstr(response,"\"port\":2"));
    assert(s_input_override==123&&s_input_override_p2==-1);
    s_frame_count=9;
    assert(debug_server_get_input_override_port2()==-1);
    assert(s_input_route_remaining==2);
    s_frame_count=10;
    assert(debug_server_get_input_override()==123);
    assert(s_input_route_remaining==2);
    assert(debug_server_get_input_override_port2()==32767);
    assert(s_input_route_remaining==1);
    ++s_frame_count;
    assert(debug_server_get_input_override()==123);
    assert(debug_server_get_input_override_port2()==32767);
    assert(s_input_route_index==1&&s_input_route_remaining==1);
    ++s_frame_count;
    assert(debug_server_get_input_override_port2()==65535);
    assert(!s_input_route_active);
    assert(debug_server_get_input_override_port2()==-1);
    queue();handle_input_route_start(1,"{\"port\":2}");
    handle_clear_input(1,"{\"port\":1}");assert(s_input_route_active);
    handle_clear_input(1,"{\"port\":2}");assert(!s_input_route_active);
    queue();handle_input_route_start(1,"{}");
    assert(s_input_route_port==1);s_input_override_p2=456;
    assert(debug_server_get_input_override_port2()==456&&s_input_route_remaining==2);
    assert(debug_server_get_input_override()==32767);
    handle_clear_input(1,"{\"port\":2}");assert(s_input_route_active);
    handle_input_route_status(1,"{}");assert(strstr(response,"\"port\":1"));
    handle_input_route_append(1,"{\"frames\":1,\"buttons\":0}");
    assert(strstr(response,"ERROR"));
    handle_input_route_stop(1,"{}");assert(!s_input_route_active);
    handle_input_route_start(1,"{\"port\":3}");
    assert(strstr(response,"ERROR")&&!s_input_route_active);
    handle_input_route_start(1,"{\"port\":2}");
    handle_clear_input(1,"{}");assert(!s_input_route_active);
    handle_input_route_clear(1,"{}");handle_input_route_start(1,"{}");
    assert(strstr(response,"empty"));
    queue();handle_input_route_start(1,"{\"port\":2,\"after_load\":1}");
    assert(s_input_route_active&&s_input_route_wait_load);
    assert(strstr(response,"\"waiting_for_load\":true"));
    for(unsigned n=0;n<20;++n){++s_frame_count;assert(debug_server_get_input_override_port2()==-1);}
    assert(s_input_route_remaining==2);
    handle_input_route_status(1,"{}");assert(strstr(response,"\"waiting_for_load\":true"));
    /* Route admission is independent of optional fingerprint reset. */
    debug_server_note_savestate_loaded();assert(!s_input_route_wait_load);
    assert(debug_server_get_input_override_port2()==32767&&s_input_route_remaining==1);
    debug_server_note_savestate_loaded(); /* An ordinary later load does not restart it. */
    assert(s_input_route_remaining==1);
    assert(debug_server_get_input_override_port2()==32767);
    assert(debug_server_get_input_override_port2()==65535&&!s_input_route_active);
    for(unsigned port=1;port<=2;++port){
        queue();handle_input_route_start(1,port==1?"{\"after_load\":1}":"{\"port\":2,\"after_load\":1}");
        handle_clear_input(1,port==1?"{\"port\":2}":"{\"port\":1}");assert(s_input_route_wait_load);
        handle_clear_input(1,port==1?"{\"port\":1}":"{\"port\":2}");assert(!s_input_route_wait_load&&!s_input_route_active);
    }
    queue();handle_input_route_start(1,"{\"after_load\":1}");
    handle_input_route_stop(1,"{}");debug_server_note_savestate_loaded();assert(!s_input_route_active);
    queue();handle_input_route_start(1,"{\"after_load\":1}");
    handle_input_route_clear(1,"{}");debug_server_note_savestate_loaded();assert(!s_input_route_active);
    queue();handle_input_route_start(1,"{\"after_load\":2}");assert(strstr(response,"ERROR")&&!s_input_route_active);
    handle_input_route_start(1,"{\"after_load\":1,\"at_frame\":10}");assert(strstr(response,"ERROR")&&!s_input_route_active);
    handle_input_route_start(1,"{\"after_load\":1}");s_fp_reset_on_load=1;s_fp_head=4;s_fp_total=5;
    debug_server_note_savestate_loaded();assert(!s_input_route_wait_load&&!s_fp_reset_on_load&&!s_fp_head&&!s_fp_total);
    /* Compile the actual VBlank frontend branch in both release/debug modes.
     * A successful command must reach both pads for exactly its frame count. */
    handle_input_route_clear(1,"{}");s_frame_count=100;
    s_input_override=0xfff7;s_input_frames=2;
    s_input_override_p2=0xbfff;s_input_frames_p2=1;
    int p1,p2;
    vblank_input_poll(&p1,&p2);assert(p1==0xfff7&&p2==0xbfff);
    vblank_input_poll(&p1,&p2);assert(p1==0xfff7&&p2==-1);
    vblank_input_poll(&p1,&p2);assert(p1==-1&&p2==-1);
    assert(poll_calls==3&&s_frame_count==103);
    /* Multitap seats: ports 3..8 hold or time out one by one, and clear alone. */
    assert(!arm_tap_pad(1,0,0,-1)&&!arm_tap_pad(2,0,0,-1)&&!arm_tap_pad(9,0,0,-1));
    for(int port=3;port<=8;++port){
        assert(debug_server_get_input_override_tap(port-1)==-1);
        assert(arm_tap_pad(port,0xbf00+port,port==5?1:0,port==8?0:-1));
    }
    assert(s_pad_connected_override[7]==0&&s_pad_connected_override[6]==-1);
    assert(debug_server_get_input_override_tap(1)==-1&&debug_server_get_input_override_tap(8)==-1);
    assert(debug_server_get_input_override_tap(4)==0xbf05&&debug_server_get_input_override_tap(4)==-1);
    s_input_override=0xfff7;s_input_override_p2=0xbfff;
    handle_clear_input(1,"{\"port\":4}");
    assert(debug_server_get_input_override_tap(3)==-1&&debug_server_get_input_override_tap(2)==0xbf03);
    assert(s_input_override==0xfff7&&s_input_override_p2==0xbfff);
    handle_clear_input(1,"{\"port\":1}");
    assert(s_input_override==-1&&debug_server_get_input_override_tap(7)==0xbf08);
    handle_clear_input(1,"{}");
    for(int slot=2;slot<8;++slot)assert(debug_server_get_input_override_tap(slot)==-1);
    assert(s_input_override_p2==-1&&s_pad_connected_override[7]==-1);
    assert(polled_tap[0]==-1&&polled_tap[7]==-1);
#ifdef PSX_NO_DEBUG_TOOLS
    assert(record_calls==0&&watch_calls==0);
#else
    assert(record_calls==3&&watch_calls==3&&checkpoint_calls==3&&checkpoint_frame==103);
#endif
    /* Unattended capture plugs nothing in: an undriven port 2 keeps its
     * connection, because a pad that appears there on the first frame ends a
     * power-on replay recording and shows the game a second player. */
    for(capture_script=0;capture_script<=2;++capture_script)
        for(port2_connected=0;port2_connected<=1;++port2_connected){
            vblank_input_poll(&p1,&p2);
            assert(p1==(capture_script?0xfff7:0xffff));
            assert(p2==(capture_script==2?0xbfff:port2_connected?0xffff:-1));
            assert(polled_tap[0]==-1&&polled_tap[7]==-1);
        }
    capture_script=-1;(void)sio_get_pad_connected(1);
    puts("debug input route: P2 timing, isolation, deferred start, clearing, multitap seats, capture and legacy P1 pass");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='psx-input-route-') as directory:
        path = Path(directory) / 'route.c'
        path.write_text(preamble + '\n#define INPUT_ROUTE_MAX_STEPS' + declarations +
                        'static uint64_t s_input_route_start_frame = 0;\n' + body +
                        '\nstatic void vblank_input_poll(int *p1,int *p2){\n' +
                        input_poll + '\n*p1=override;*p2=override_p2;\n'
                        'memcpy(polled_tap,override_tap,sizeof polled_tap);\n}\n' + checks)
        executable = Path(directory) / 'route.exe'
        for defines in ([], ['-DPSX_NO_DEBUG_TOOLS=1'], ['-DPSX_MAX_PLAYERS=2'],
                        ['-DPSX_MAX_PLAYERS=5']):
            subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                            *defines, str(path),
                            '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == '__main__':
    main()
