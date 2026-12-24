#include "../src/automation/pointer_settings.h"
#include <cassert>
#include <cstdio>
int main(){
 auto a=automation::PointerSettings::read();assert(a.valid && a.matches(a));
 printf("%s\n",a.describe().dump().c_str());
 auto b=a;b.speed++;assert(!a.matches(b));
 for(int i=0;i<3;i++){b=a;b.mouse[i]++;assert(!a.matches(b));}
 b=a;b.valid=false;assert(!a.matches(b));
 puts("PASS speed, acceleration, thresholds and unavailable. No system writes.");
}
