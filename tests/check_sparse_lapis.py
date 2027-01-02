#!/usr/bin/env python3
"""Exercise the patched XNU functions on a host, without physical memory access."""
import subprocess
import sys
import tempfile
from pathlib import Path

xnu = Path(sys.argv[1]) / 'osfmk'
vm = (xnu / 'arm64/arm_vm_init.c').read_text()
pm = (xnu / 'arm/pmap/pmap_data.h').read_text()


def function(source, name):
    i = source.index('\n' + name + '(')
    return source[source.rindex('\n', 0, i) + 1:source.index('\n}', i) + 2] + '\n'


code = r"""
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#define PAGE_SHIFT 14
#define PAGE_SIZE (1ULL << PAGE_SHIFT)
#define PAGE_MASK (PAGE_SIZE - 1)
#define atop(x) ((x) >> PAGE_SHIFT)
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
#define ARM_TT_TWIG_OFFMASK ((32ULL<<20)-1)
#define ARM_VM_OUTSIDE_RANGES 64
#define PTOV_TABLE_SIZE 8
#define kSuccess 0
#define panic(...) abort()
#define __probable(x) (x)
#define __improbable(x) (x)
#define os_atomic_load(x,y) (*(x))
typedef uint64_t pmap_paddr_t,vm_map_address_t,vm_offset_t,vm_address_t;
typedef unsigned ppnum_t,DTEntry;
uint64_t gDramBase=0x880000000ULL,gDramSize=0x26e000000ULL,gPhysBase=0x8c1004000ULL;
uint64_t gVirtBase=0xfffffff007004000ULL,real_phys_size=0x22c000000ULL,gPhysSize=0x22c000000ULL;
uint64_t arm_vm_outside_base,arm_vm_outside_end,lapis_run_base[4],lapis_run_size[4],lapis_low_size;
unsigned lapis_run_count,extra_request;
uint64_t vm_first_phys,vm_last_phys,vm_outside_first_phys,vm_outside_last_phys;
unsigned arm_vm_outside_count,pmap_first_pnum,vm_outside_first_index;
struct {uint64_t base,end;} arm_vm_outside_table[64];
struct {uint64_t pa,va,len;} ptov_table[8];
uint64_t vm_outside_valid[4096];
unsigned char used[700000];
uint32_t request,legacy;
uint64_t runs[][2]={{0xb8000000,0x179c0000},{0x880000000,0x2f900000},{0x8b0000000,0xa300000},
                    {0x8c0000000,0x1000000},{0xaed010000,0xff0000},{0,0},{0xa8000000,0xf1a0000},{0x84a00000,0x2100000}};
uint64_t keep[][2]={{0xd0000000,65536},{0x8af900000,0x700000},{0x8ba300000,0x7d00000}};
bool PE_parse_boot_argn(const char *key,uint32_t *val,size_t n) {
 if (!strcmp(key,"memory-outside")) return false;
 *val=!strcmp(key,"lapis-low")?request:!strcmp(key,"lapis-extra")?extra_request:legacy;return true;
}
#define SecureDTLookupEntry(a,b,c) (*(c)=0,0)
int SecureDTGetProperty(DTEntry d,const char *key,const void **data,unsigned *len) {
 bool kept=strstr(key,"kept")!=NULL;
 *data=kept?(void*)keep:(void*)runs;*len=kept?sizeof keep:sizeof runs;return 0;
}
"""
for name in ('arm_vm_outside_pair', 'arm_vm_outside_add', 'arm_vm_outside_init',
             'phystokv', 'ml_static_vtop'):
    code += function(vm, name)
for name in ('lapis_outside_offset', 'pa_valid', 'pa_index', 'pai_to_pa'):
    code += function(pm, name)
code += r"""
void check(unsigned mib,unsigned expected) {
 request=mib;arm_vm_outside_count=0;lapis_run_count=lapis_low_size=0;
 pmap_first_pnum=atop(gDramBase);
 memset(vm_outside_valid,0,sizeof vm_outside_valid);
 memset(used,0,sizeof used);
 memset(ptov_table,0,sizeof ptov_table);
 arm_vm_outside_init();
 assert(lapis_low_size==((uint64_t)expected<<20));
 assert(pmap_first_pnum==atop(expected==582?0x84a00000ULL:expected==550?0xaa400000ULL:expected?0xb8000000ULL:gDramBase));
 vm_first_phys=gPhysBase;vm_last_phys=gPhysBase+gPhysSize;
 vm_outside_first_index=atop(gPhysSize);
 vm_outside_first_phys=arm_vm_outside_base;vm_outside_last_phys=arm_vm_outside_end;
 uint64_t arm_vm_outside_va_end=0xffffffef00000000ULL;
 uint64_t arm_vm_outside_va=arm_vm_outside_va_end-(arm_vm_outside_end-arm_vm_outside_base+lapis_low_size);
 unsigned ptov_index=0;
#define temp_ptov_table ptov_table
"""
start = vm.index('if (arm_vm_outside_end != 0) {')
code += vm[start:vm.index('// Sort in descending', start)]
code += r"""
 assert(ptov_index==1+!!expected+2*(expected>=550)+(expected==582));
 assert(ptov_index+2<=PTOV_TABLE_SIZE);
 for(unsigned k=1;k<ptov_index;k++){
  assert(ptov_table[k-1].va+ptov_table[k-1].len==ptov_table[k].va);
  assert(ptov_table[k].pa+ptov_table[k].len<=0xce000000ULL);
 }
 assert(ptov_table[0].pa+ptov_table[0].len<=gPhysBase);
 if(expected) assert(ptov_table[0].va+ptov_table[0].len==ptov_table[1].va);
 unsigned n=0;
 for(unsigned i=0;i<arm_vm_outside_count;i++){
  for(uint64_t a=arm_vm_outside_table[i].base;a<arm_vm_outside_table[i].end;a+=PAGE_SIZE){
   uint64_t off; assert(lapis_outside_offset(a,&off));assert(!pa_valid(a));
   unsigned j=atop(off);
   vm_outside_valid[j/64]|=1ULL<<(j%64);n++;
  }
 }
 assert(n==(924+expected)*64);
 for(uint64_t a=0;a<=vm_last_phys;a+=PAGE_SIZE){
  bool valid=(a>=gPhysBase&&a<vm_last_phys)||(a>=0x880000000ULL&&a<0x8af900000ULL)||
   (a>=0x8b0000000ULL&&a<0x8ba300000ULL)||(a>=0xb8000000ULL&&a<0xb8000000ULL+((uint64_t)(expected>352?352:expected)<<20))||
   (expected>=550&&((a>=0xaa400000&&a<0xafe00000)||(a>=0xb0200000&&a<0xb6e00000)))||
   (expected==582&&a>=0x84a00000&&a<0x86a00000);
  assert(pa_valid(a)==valid);
  if(!valid)continue;
  unsigned j=pa_index(a);assert(j<sizeof used&&!used[j]);used[j]=1;
  assert(pai_to_pa(j)==a&&pa_index(a+PAGE_MASK)==j);
  assert(ml_static_vtop(phystokv(a+PAGE_MASK))==a+PAGE_MASK);
 }
}
int main(void){
 for(unsigned i=0;i<=352;i+=32)check(i,i);
 extra_request=198;check(352,550);
 extra_request=230;check(352,582);check(32,32);
 keep[0][0]=0xaa400000;check(352,352);keep[0][0]=0xd0000000;
 runs[7][1]--;check(352,352);runs[7][1]++;
 runs[6][0]++;check(352,352);runs[6][0]--;
 extra_request=231;check(352,352);extra_request=0;
 check(31,0);check(384,0);legacy=1;check(32,0);legacy=0;
 keep[0][0]=0xb8010000;check(32,0);keep[0][0]=0xd0000000;
 runs[0][1]=0x1ffffff;check(32,0);runs[0][1]=0x179c0000;
 runs[5][0]=0xb8100000;runs[5][1]=0x10000;check(32,0);
 runs[5][0]=UINT64_MAX;check(32,0);
}
"""
with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp) / 'sparse'
    subprocess.run(['gcc', '-no-pie', '-x', 'c', '-O2', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-', '-o', binary], input=code, text=True, check=True)
    subprocess.run([binary], check=True)
print('PASS sparse XNU page indices, PTOV, gaps, reserved overlaps, strict loader, malformed ranges')
