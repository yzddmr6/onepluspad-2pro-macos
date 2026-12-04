// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS 27 in-process recommendation test with synthetic modes only.
// Does not set a display mode, edit preferences or access a device.
// MPDisplay is private API; this is an optional diagnostic, never a runtime dependency.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <dlfcn.h>
#include <string.h>
#include <math.h>
#include "GopDensity.h"
typedef struct {int number,flags,w,h,depth,rowBytes,bpp,bps,spp,rate,xdpi,ydpi;char encoding[129];int version,length,fixedRate,ioFlags,ioNumber,pw,ph;float scale;} Desc;
static int num(id o,const char*s){return ((int(*)(id,SEL))objc_msgSend)(o,sel_registerName(s));}
static void setObj(id o,const char*n,id value){Ivar v=class_getInstanceVariable(object_getClass(o),n);NSCAssert(v,@"missing ivar");object_setIvar(o,v,value);}
static void setByte(id o,const char*n,unsigned value){Ivar v=class_getInstanceVariable(object_getClass(o),n);NSCAssert(v,@"missing byte ivar");*(uint8_t*)((uint8_t*)(void*)o+ivar_getOffset(v))=value;}
static void setInt(id o,const char*n,int value){Ivar v=class_getInstanceVariable(object_getClass(o),n);NSCAssert(v,@"missing integer ivar");*(int*)((uint8_t*)(void*)o+ivar_getOffset(v))=value;}
static id mode(id display,int number,int w,int h,int pw,int ph,int dpi,BOOL native,BOOL def){
 id m=class_createInstance(objc_getClass("MPDisplayMode"),0);setObj(m,"_display",display);
 Desc d={};d.number=d.ioNumber=number;d.w=w;d.h=h;d.pw=pw;d.ph=ph;d.xdpi=d.ydpi=dpi;d.scale=(float)pw/w;
 d.flags=(native?0x02000000:0)|(def?2:0);d.ioFlags=3|(native?0x02000000:0)|(def?4:0);d.rate=120;d.fixedRate=120<<16;d.bpp=32;d.bps=8;d.spp=4;d.depth=4;d.rowBytes=pw*4;d.length=sizeof d;d.version=1;strcpy(d.encoding,"IO32BitDirectPixels");
 Ivar desc=class_getInstanceVariable(objc_getClass("MPDisplayMode"),"_desc");memcpy((uint8_t*)(void*)m+ivar_getOffset(desc),&d,sizeof d);return m;
}
static NSArray*run(int w175,int h175,int dpi175,int nativeDPI){
 id d=class_createInstance(objc_getClass("MPDisplay"),0);unsigned count=0;Ivar *iv=class_copyIvarList(objc_getClass("MPDisplay"),&count);
 for(unsigned i=0;i<count;i++){const char*t=ivar_getTypeEncoding(iv[i]);if(strstr(t,"NSMutableArray"))object_setIvar(d,iv[i],[NSMutableArray new]);else if(strstr(t,"NSMutableDictionary"))object_setIvar(d,iv[i],[NSMutableDictionary new]);}free(iv);
 setObj(d,"_displayName",@"Synthetic picker test");setInt(d,"_maximumAllowedDPI",180);setByte(d,"_isHiDPI",1);setByte(d,"_isRetina",1);setByte(d,"_isBuiltIn",1);setByte(d,"_hasSafeMode",1);
 NSMutableArray *m=[NSMutableArray array];
 int widths[]={1357,1508,1696,w175,2261,2714,3016,3392};int heights[]={960,1067,1200,h175,1600,1920,2134,2400};int dpis[8]; for(int i=0;i<8;i++){int scale=i<5?2:1; dpis[i]=(int)round((double)heights[i]*scale*nativeDPI/2400.0);} dpis[3]=dpi175;
 for(int i=0;i<8;i++){int scale=i<5?2:1;[m addObject:mode(d,i,widths[i],heights[i],widths[i]*scale,heights[i]*scale,dpis[i],i==2||i==7,i==2)];}
 [m sortUsingComparator:^NSComparisonResult(id a,id b){return num(a,"width")<num(b,"width")?NSOrderedDescending:NSOrderedAscending;}];
 setObj(d,"_allModes",[m mutableCopy]);setObj(d,"_userModes",[m mutableCopy]);
 for(id mm in m){if(num(mm,"modeNumber")==2){setObj(d,"_defaultMode",mm);setObj(d,"_currentMode",mm);}if(num(mm,"modeNumber")==7)setObj(d,"_nativeMode",mm);}
 ((void(*)(id,SEL))objc_msgSend)(d,sel_registerName("determineTrimmedModeList"));
 id preferred=object_getIvar(d,class_getInstanceVariable(objc_getClass("MPDisplay"),"_trimmedModes"));NSMutableArray*out=[NSMutableArray array];for(id mm in preferred)[out addObject:@[@(num(mm,"width")),@(num(mm,"height")),@(num(mm,"modeNumber")),@(num(mm,"isDefaultMode"))]];
 return out;
}
int main(){@autoreleasepool{dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel",RTLD_NOW);Class c=objc_getClass("MPDisplayMode"); if(!c){fputs("MonitorPanel unavailable\n",stderr);return 2;}
 Ivar iv=class_getInstanceVariable(c,"_desc");NSCAssert(iv,@"unsupported MonitorPanel descriptor");NSUInteger bytes=0; NSGetSizeAndAlignment(ivar_getTypeEncoding(iv),&bytes,NULL);NSCAssert(bytes==sizeof(Desc),@"unsupported MonitorPanel descriptor ABI");
 unsigned pitch=gopdisplay::dotsPerInch(3392,274);
 NSCAssert(pitch==314,@"wrong Erhai pitch");
 for(NSArray*a in @[@[@1938,@1371,@360,@315],@[@1938,@1371,@((int)lround(2742.0*pitch/2400)),@(pitch)]]){NSArray*out=run([a[0]intValue],[a[1]intValue],[a[2]intValue],[a[3]intValue]);BOOL old=[a[3]intValue]==315;
 NSCAssert(out.count==(old?3:4),@"unexpected native recommendation count");
 NSArray *ids=old?@[@2,@1,@0]:@[@3,@2,@1,@0];
 for(unsigned i=0;i<out.count;++i){NSCAssert([out[i][2]isEqual:ids[i]],@"wrong button order");NSCAssert([out[i][3]intValue]==([out[i][2]intValue]==2),@"default is not 200 percent");}
 printf("%s -> %s\n",a.description.UTF8String,out.description.UTF8String);}}}
