/* Differential caller-contract fixture. Link the actual generated original
 * read body (no instruction timing) beside the native implementation. Fake
 * only the command/event device boundary, not either request algorithm. */
#include "cpu_state.h"
#include "psx_cycles.h"
#include "pgxp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

extern void OpenBIOS_func_1FC048FC(CPUState *cpu);
extern void psx_lle_OpenBIOS_func_1FC048FC(CPUState *cpu);
uint64_t psx_cycle_count, psx_next_service_cycle;
int psx_in_device_service, g_event_step_conservative, g_ls_replay_active;
uint32_t g_psx_cyc_batch, g_psx_cyc_batch_limit;
uint32_t g_psx_gcs_recip_q16 = 65536u, g_psx_gcs_frac;
volatile uint32_t g_psx_last_fn_entry;
uint32_t g_debug_last_store_pc;
static uint8_t ram[2u << 20];
static int scenario, stage, polls, seeks, reads, errors, callbacks, skips;
static uint32_t error_codes[16];
static uint64_t ready_at;
static int pending_irq;
#ifdef PSX_PGXP
int psx_mod_gpu_dma_memory_contains(uint32_t addr,uint32_t bytes) { (void)addr;(void)bytes;return 0; }
int gte_geometry_correction_lookup(uint32_t p,int32_t *x,int32_t *y) { (void)p;(void)x;(void)y;return 0; }
int gte_geometry_correction_lookup_probe(uint32_t p,int32_t *x,int32_t *y) { (void)p;(void)x;(void)y;return 0; }
#endif
static uint32_t rw(uint32_t a) { uint32_t v; memcpy(&v,ram+(a&0x1FFFFFu),4); return v; }
uint32_t psx_read_word(uint32_t a) { return rw(a); }
uint32_t psx_host_read_word(uint32_t a) { return rw(a); }
static void ww(uint32_t a,uint32_t v) { memcpy(ram+(a&0x1FFFFFu),&v,4); }
static uint8_t rb(uint32_t a) { return ram[a&0x1FFFFFu]; }
static void wb(uint32_t a,uint8_t v) { ram[a&0x1FFFFFu]=v; }
static uint16_t rh(uint32_t a) { return (uint16_t)(rb(a)|(rb(a+1u)<<8)); }
static void wh(uint32_t a,uint16_t v) { wb(a,(uint8_t)v);wb(a+1u,(uint8_t)(v>>8)); }
/* The canonical stores a direct-memory body falls back to. */
/* The regenerated stores count bus widths (headroom_counters.h); memory.c owns them. */
uint64_t psx_hr_bus_callbacks[2][3];
void psx_write_word(uint32_t a,uint32_t v) { ww(a,v); }
void psx_write_half(uint32_t a,uint16_t v) { wh(a,v); }
void psx_write_byte(uint32_t a,uint8_t v) { wb(a,v); }
void psx_devices_service_to_now(void) { psx_next_service_cycle=psx_cycle_count+1; }
void psx_advance_cycles_slow(uint32_t n) { psx_cycle_count+=n; }
uint32_t psx_idle_cycles_to_next_observable_event(void) { ++skips; return 16000; }
int psx_interrupt_delivery_needed(const CPUState *cpu) { (void)cpu;return pending_irq; }
void psx_check_interrupts_at(CPUState *cpu,uint32_t pc) { (void)cpu;(void)pc; pending_irq=0;psx_cycle_count+=32; }
void psx_break(CPUState *cpu,uint32_t code,uint32_t pc) { (void)cpu;(void)code;(void)pc;assert(0); }
void psx_unaligned_access(CPUState *cpu,uint32_t addr,uint32_t pc) { (void)cpu;(void)addr;(void)pc;assert(0); }

typedef struct { uint32_t result,sp,callee[8],payload[4],codes[16]; int seek,read,error,callback; uint8_t msf[3];
#ifdef PSX_PGXP
    uint32_t shadow_flags[8];int32_t shadow_x[8],shadow_y[8];uint16_t shadow_z[8];
#endif
} Outcome;
static Outcome run(int native,int which,int restore_each_boundary) {
    CPUState cpu={0};Outcome result={0};
    memset(ram,0,sizeof(ram));scenario=which;stage=polls=seeks=reads=errors=callbacks=skips=0;
    memset(error_codes,0,sizeof(error_codes));psx_cycle_count=0;psx_next_service_cycle=1;ready_at=0;
    cpu.read_word=rw;cpu.write_word=ww;cpu.read_byte=rb;cpu.write_byte=wb;cpu.read_half=rh;cpu.write_half=wh;
    cpu.gpr[29]=0x801F0000u;cpu.gpr[31]=0x80012340u;
    cpu.gpr[4]=0x80020000u;cpu.gpr[5]=12345;cpu.gpr[6]=3;
    for(int i=0;i<8;++i)cpu.gpr[16+i]=0x13570000u+i;
#ifdef PSX_PGXP
    pgxp_set_enabled(1);pgxp_set_cpu_mode(1);pgxp_invalidate_all();
    for(unsigned i=0;i<8;++i) {
        uint32_t packed=((20u+i)<<16u)|(10u+i);
        cpu.gpr[16u+i]=packed;
        pgxp_test_seed_gte_sxy(0,packed,(int32_t)((10u+i)*65536u+1234u),
                               (int32_t)((20u+i)*65536u+2345u),100u+i,1);
        psx_pgxp_cop2(&cpu,0x48006000u|((16u+i)<<16u),packed,0);
    }
#endif
    cpu.pc=0xBFC048FCu;
    ww(0x6208,1);ww(0x61FC,2);ww(0x6200,3);
    ww(0xB0,0x24080F84);ww(0xB4,0x01000008);ww(0xB8,0);
    const uint32_t handler[]={0x3C080000,0x2508600C,0x00095080,0x01485020,0x8D4A0000,0x240800B0,0x01400008,0};
    for(unsigned i=0;i<8;++i)ww(0xF84+i*4,handler[i]);
    const uint32_t test_event[]={0x3084FFFF,0x000410C0,0x3C030000,0x00441023,0x8C630120,0x00021080,0x00621821,0x8C650004,
                                 0x24044000,0x14A40004,0x00001025,0x24022000,0xAC620004,0x24020001,0x03E00008,0};
    for(unsigned i=0;i<16;++i)ww(0x3B50+i*4,test_event[i]);
    ww(0x6038,which==7?0x80012300u:0x3B50u);
    if(which==8)ww(0xB0,0x08001234u);
    if(which==9)ww(0xF84,0x08001234u);
    if(which==11)ww(0x3B50,0x08001234u); /* testEvent itself patched in RAM */
    for(unsigned step=0;cpu.pc!=0x80012340u;++step) {
        assert(step<6000000u);
        if(restore_each_boundary) {
            /* Reconstitute CPU at unchanged guest RAM. No native job state
             * can depend on the abandoned host invocation. */
            CPUState saved=cpu;memset(&cpu,0,sizeof(cpu));cpu=saved;
        }
        /* The image's syscall thunks: li t2,vector; jr t2; li t1,selector. */
        static const uint32_t thunks[][3]={{0xBFC00310u,0xA0u,0x78u},{0xBFC00328u,0xA0u,0x7Eu},
                                           {0xBFC00370u,0xA0u,0xA1u},{0xBFC0040Cu,0xB0u,0x0Bu}};
        for(unsigned i=0;i<4;++i)if(cpu.pc==thunks[i][0]) {
            cpu.gpr[10]=cpu.pc=thunks[i][1];cpu.gpr[9]=thunks[i][2];
        }
        if(cpu.pc==0xA0u) {
            unsigned selector=cpu.gpr[9];
            if(selector==0x78u) {
                ++seeks;assert(cpu.gpr[4]==cpu.gpr[29]+16u);
                for(unsigned i=0;i<3;++i)result.msf[i]=rb(cpu.gpr[4]+i);
                cpu.gpr[2]=which==1?0u:1u;stage=1;polls=0;ready_at=psx_cycle_count+48000;
            } else if(selector==0x7Eu) {
                ++reads;assert(cpu.gpr[4]==0x80020000u&&cpu.gpr[5]==3&&cpu.gpr[6]==0x80);
                cpu.gpr[2]=which==2?0u:1u;stage=2;polls=0;ready_at=psx_cycle_count+64000;
            } else {
                assert(selector==0xA1u&&cpu.gpr[4]==0x44u);assert(errors<16);
                error_codes[errors++]=cpu.gpr[5];cpu.gpr[2]=0;
            }
            cpu.pc=cpu.gpr[31];
        } else if(cpu.pc==0xB0u) {
            assert(cpu.gpr[9]==0x0Bu);++polls;psx_cycle_count+=128;
            unsigned event=(stage==1&&which==3)?2u:(stage==2&&which==5)?3u:
                (stage==2&&(which==6||(which==4&&reads==1)))?2u:1u;
            if(which==10)ww(0x6038,0x80012300u); /* patch during the request */
            int ready=which>=7?polls>=20:psx_cycle_count>=ready_at;
            cpu.gpr[2]=ready&&cpu.gpr[4]==event;
            if(cpu.gpr[2]) {
                ++callbacks;
                if(stage==2&&event==1u)for(unsigned i=0;i<4;++i)ww(0x20000u+i*4u,0xCAFEBABEu+i);
            }
            cpu.pc=cpu.gpr[31];
        } else if(native) OpenBIOS_func_1FC048FC(&cpu);
        else psx_lle_OpenBIOS_func_1FC048FC(&cpu);
    }
    result.result=cpu.gpr[2];result.sp=cpu.gpr[29];
    for(int i=0;i<8;++i)result.callee[i]=cpu.gpr[16+i];
#ifdef PSX_PGXP
    for(unsigned i=0;i<8;++i) {
        int live;uint32_t value;
        assert(pgxp_debug_shadow(1,16u+i,&live,&value,&result.shadow_flags[i],
                                &result.shadow_x[i],&result.shadow_y[i],&result.shadow_z[i]));
        assert(live&&value==cpu.gpr[16u+i]&&result.shadow_flags[i]);
    }
#endif
    for(unsigned i=0;i<4;++i)result.payload[i]=rw(0x20000+i*4);
    memcpy(result.codes,error_codes,sizeof(error_codes));
    result.seek=seeks;result.read=reads;result.error=errors;result.callback=callbacks;
    if(which>=7)assert(skips==0);
    return result;
}
int main(void) {
    CPUState interrupted={0};interrupted.pc=0xBFC04A9Cu;pending_irq=1;skips=0;
    OpenBIOS_func_1FC048FC(&interrupted);
    assert(interrupted.pc==0xBFC04A68u&&pending_irq==0&&skips==0);
    for(int which=0;which<12;++which) {
        Outcome reference=run(0,which,0),native=run(1,which,0),restored=run(1,which,1);
        assert(memcmp(&reference,&native,sizeof(native))==0);
        assert(memcmp(&native,&restored,sizeof(native))==0);
        printf("read request scenario %d: caller outcomes and restored continuation match\n",which);
    }
    return 0;
}
