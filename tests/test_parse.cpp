#include "../components/elm327_bt/obd_parse.h"
#include <cassert>
#include <iostream>
int main(){
 auto r=pidReplies("SEARCHING...\r41 00 BE 1F B8 10 \r\r",0); assert(r.size()==1&&r[0].size()==4&&r[0][0]==0xBE);
 assert(pidReplies("SEARCHING...4100BE1FB810\r",0).size()==1);
 assert(pidReplies("UNABLE TO CONNECT\r",0).empty()); assert(pidReplies("NO DATA\r",0x2f).empty());
 assert(pidReplies("41 0C 0B 20\r41 0C 0B 20\r",0x0c).size()==2);
 auto d=[&](const char*s,int p){return decodePid(p,pidReplies(s,p)[0]);};
 assert(d("410C0B20",0x0c)=="712 rpm"); assert(d("41 05 7B",5)=="83 C"); assert(d("41 31 01 F4",0x31)=="500 km");
 assert(d("41 2F 80",0x2f)=="50.2 %"); assert(d("41 A6 00 1E 84 80",0xa6)=="200000.0 km"); assert(d("41 0C 0B",0x0c)=="");
 auto k=dtcs("43 01 33 00 00 00 00\r",0x43,false); assert(k.size()==1&&k[0]=="P0133");
 auto c=dtcs("43 01 01 33\r",0x43,true); assert(c.size()==1&&c[0]=="P0133");
 auto m=dtcs("00A\r0:430401330420\r1:0171C1000000000000\r",0x43,true); assert(m.size()==4&&m[3]=="U0100");
 assert(dtcs("43 00\r",0x43,true).empty()); assert(pidValue(0x0c,{0x0b,0x20})==712); assert(pidValue(5,{0x7b})==83); assert(isnan(pidValue(0x0c,{0x0b})));
 std::cout<<"tests OK\n";}
