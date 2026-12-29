// SPDX-License-Identifier: GPL-2.0-only
// Adapted from drivers/input/keyboard/oneplus-pogo-keyboard.c,
// linux-sm8750 658c139dd9f3f51acd019545febb65f7a7956be2. The touchpad switch
// follows the vendor driver named at touchpadDisabled().
#pragma once
#include <stdint.h>
#include <stddef.h>
namespace erhaiwire {
constexpr uint8_t host = 0xa2, cover = 0xa1;
inline uint16_t crc16(const uint8_t *data, size_t length) {
    uint16_t crc=0xc596;
    while(length--) {
        crc ^= uint16_t(*data++) << 8;
        for(unsigned bit=0;bit<8;++bit) crc=uint16_t((crc<<1)^((crc&0x8000)?0x8005:0));
    }
    return crc;
}
inline unsigned emit(uint8_t (&wire)[32],uint8_t cmd,const uint8_t *data,unsigned size,uint16_t &crc) {
    if(size>8) return 0;
    unsigned i=0;
    for(;i<8;++i) wire[i]=0x55;
    wire[i++]=0xf1; wire[i++]=host; wire[i++]=cover; wire[i++]=cmd; wire[i++]=size;
    for(unsigned n=0;n<size;++n) wire[i++]=data[n];
    crc=crc16(wire+8,5+size);
    wire[i++]=crc>>8;wire[i++]=crc;wire[i++]=0xfe;
    for(unsigned n=0;n<4;++n) wire[i++]=0xaa;
    return i;
}
inline unsigned little16(const uint8_t *p) { return p[0]|unsigned(p[1])<<8; }
// The cover's own touchpad switch (vendor pogo_keyboard_core.c, OnePlusOSS
// android_kernel_modules_and_devicetree_oneplus_sm8750 cc463675855a): the byte
// after the MAC address of a power-on sync (01 02 brand mac[6] state) or of a
// heartbeat (05 02 status brand mac[6] state), and the general report
// 3b 03 0c 01 state. 1 means switched off.
inline int touchpadDisabled(const uint8_t *d,unsigned n) {
    if(n>9 && d[0]==1 && d[1]==2) return d[9];
    if(n>10 && d[0]==5 && d[1]==2) return d[10];
    return -1;
}
inline int touchpadStatus(const uint8_t *d,unsigned n) {
    return n>=3 && d[0]==0x0c && d[1]==1 ? d[2] : -1;
}
// The cover's battery, 3b 04 0e 02 level state (vendor handle_battery_info): percent, and the charge state in bits 4 and 5.
struct CoverBattery {
    int percent=-1, charge=-1;
    bool operator!=(const CoverBattery &o) const { return percent!=o.percent || charge!=o.charge; }
};
inline bool batteryStatus(const uint8_t *d,unsigned n,CoverBattery &out) {
    if(n<4 || d[0]!=0x0e || d[1]!=2 || d[2]>100) return false;
    out={d[2],(d[3]>>4)&3};
    return true;
}
// General command 0x3a, sub-command 0x11 with 0: switch the touchpad on.
constexpr uint8_t touchpadOn[3]={0x11,0x01,0x00};
struct Parser {
    uint8_t frame[265];
    unsigned used,sync,crcErrors,badTail;
    unsigned touchHeaders,touchCrcErrors,touchBadTail;
    // Bytes outside any frame other than the 0x55/0xaa fill, and the last 16 of them.
    unsigned junk; uint8_t junkTail[16];
    void reset() { used=sync=0; }
    bool push(uint8_t b) {
        if(!used) {
            if(b==0x55) { if(sync<8) ++sync; return false; }
            if((b==0xf1||b==0xf2) && sync>=4) frame[used++]=b;
            else if(b!=0xaa) junkTail[junk++%16]=b;
            sync=0; return false;
        }
        frame[used++]=b;
        const bool touch=used>=5 && frame[1]==cover && frame[2]==host && frame[3]==3;
        if(used==5 && touch)++touchHeaders;
        if(used<5 || used<10u+frame[4]) return false;
        const unsigned n=5+frame[4]; used=0;
        if(frame[n+2]!=0xfe || frame[n+3]!=0xaa || frame[n+4]!=0xaa) { ++badTail; if(touch)++touchBadTail; return false; }
        if(crc16(frame,n)!=(unsigned(frame[n])<<8|frame[n+1])) { ++crcErrors; if(touch)++touchCrcErrors; return false; }
        return true;
    }
};
}
