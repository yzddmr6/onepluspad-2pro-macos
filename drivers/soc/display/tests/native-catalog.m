// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read the actual native recommendation catalogue; no mode or preference setters.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <dlfcn.h>
static id obj(id o,const char*s){return ((id(*)(id,SEL))objc_msgSend)(o,sel_registerName(s));}
static int num(id o,const char*s){return ((int(*)(id,SEL))objc_msgSend)(o,sel_registerName(s));}
static NSDictionary *record(id m){
 if(!m)return @{};
 return @{ @"id":@(num(m,"modeNumber")),@"width":@(num(m,"width")),@"height":@(num(m,"height")),
 @"pixelsWide":@(num(m,"pixelsWide")),@"pixelsHigh":@(num(m,"pixelsHigh")),
 @"horizDPI":@(num(m,"horizDPI")),@"vertDPI":@(num(m,"vertDPI")),
 @"scale":@(((float(*)(id,SEL))objc_msgSend)(m,sel_registerName("scale"))),
 @"default":@(num(m,"isDefaultMode")),@"hidpi":@(num(m,"isHiDPI"))};
}
int main(){@autoreleasepool{
 if(!dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel",RTLD_NOW))return 2;
 id mgr=obj((id)objc_getClass("MPDisplayMgr"),"sharedMgr"),d=obj(mgr,"mainDisplay");
 if(!d)return 3;
 NSMutableArray *all=[NSMutableArray array],*recommended=[NSMutableArray array];
 for(id m in obj(d,"allModes"))[all addObject:record(m)];
 id modes=((id(*)(id,SEL,NSUInteger))objc_msgSend)(d,sel_registerName("modesOfType:"),0);
 for(id m in modes)[recommended addObject:record(m)];
 NSDictionary *out=@{@"builtin":@(num(d,"isBuiltIn")),@"default":record(obj(d,"defaultMode")),
 @"current":record(obj(d,"currentMode")),@"recommended":recommended,@"allModes":all};
 NSData *json=[NSJSONSerialization dataWithJSONObject:out options:NSJSONWritingPrettyPrinted error:nil];
 if(!json)return 4;fwrite(json.bytes,1,json.length,stdout);puts("");
}return 0;}
