// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real table selector with the board's firmware-derived OPPs.
#include "Sm8750SocInfo.h"
#include "erhai/ErhaiGpuInputs.h"
#include <assert.h>
#include <stdio.h>
static const Sm8750GpuLevel levels[][16]={SM8750_GPU_BIN0_LEVELS,SM8750_GPU_BIN1_LEVELS,
    SM8750_GPU_BIN2_LEVELS,SM8750_GPU_BIN3_LEVELS,SM8750_GPU_BIN4_LEVELS,SM8750_GPU_BIN5_LEVELS};
int main(void)
{
    /* OPD2413: C.28 lists both SoCs. The C.34 boot DT still supplies the fallback. */
    const unsigned ids[]=SM8750_GPU_SOC_IDS;
    int has618=0, has639=0;
    for(unsigned i=0;i<sizeof(ids)/sizeof(ids[0]);i++) {
        has618 |= ids[i]==618;
        has639 |= ids[i]==639;
    }
    assert(has618 && has639 && SM8750_GPU_SOC_ID==639);
    const unsigned counts[]={SM8750_GPU_BIN0_COUNT,SM8750_GPU_BIN1_COUNT,SM8750_GPU_BIN2_COUNT,
        SM8750_GPU_BIN3_COUNT,SM8750_GPU_BIN4_COUNT,SM8750_GPU_BIN5_COUNT};
    const unsigned speed[]=SM8750_GPU_BIN_SPEED, skus[]=SM8750_GPU_BIN_SKU_COUNT, initial[]=SM8750_GPU_BIN_INITIAL;
    const unsigned sku[][4]=SM8750_GPU_BIN_SKU;
    const unsigned soc[]={0,0,0,1,0,3};
    Sm8750GpuBin bins[6]={0};
    for(unsigned i=0;i<6;i++) {
        bins[i].levels=levels[i];bins[i].count=counts[i];bins[i].initial=initial[i];
        bins[i].speed_bin=speed[i];bins[i].sku_count=skus[i];
        bins[i].flags=(skus[i]?Sm8750GpuBinHasSku:0)|((!skus[i]||speed[i])?Sm8750GpuBinHasSpeed:0);
        for(unsigned k=0;k<4;k++)bins[i].sku[k]=sku[i][k];
    }
    for(unsigned i=0;i<6;i++) {
        Sm8750GpuLevelTable table;
        assert(Sm8750GpuLevelsSelect(bins,6,speed[i],soc[i],1,&table)==Sm8750SocInfoOk);
        assert(table.bin==(int)i && table.fused);
        unsigned n=0;
        for(unsigned k=0;k<counts[i];k++) {
            if(k && levels[i][k].khz==levels[i][k-1].khz && levels[i][k].vlvl==levels[i][k-1].vlvl)continue;
            const Sm8750GpuLevel *got=&table.levels[n++],*want=&levels[i][k];
            assert(got->khz==want->khz && got->vlvl==want->vlvl && got->acd==want->acd);
            assert(got->bus==want->bus && got->bus_min==want->bus_min && got->bus_max==want->bus_max);
        }
        assert(n==table.count);
    }
    puts("PASS: six fuse/SKU bins preserve every frequency, voltage, bandwidth and ACD value");
}
