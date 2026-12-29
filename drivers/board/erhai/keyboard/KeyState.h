// SPDX-License-Identifier: GPL-2.0-only
// Adapted from drivers/input/keyboard/oneplus-pogo-keyboard.c,
// linux-sm8750 658c139dd9f3f51acd019545febb65f7a7956be2. Modifier positions and
// the Fn layer come from [keyboard.layout] of the board file.
#pragma once
#include <stdint.h>
#include "PogoProtocol.h"
#include "KeyboardBoard.h"
namespace erhaiwire {
// The two top-row packets describe one physical keyboard. Interpret Fn on the
// original press; a held key must not change its usage until it is released.
struct KeyState {
    uint8_t boot[8], mapped[256], previous[8];
    uint16_t media[2], oldMedia[2], mediaAsKey[2], mediaAsConsumer[2];
    static uint8_t fnKeyboard(uint8_t v) {
        for(const auto &e:erhaiboard::fn_keys) if(e[0]==v) return e[1];
        return v;
    }
    static uint8_t fnConsumer(uint16_t v) {
        for(const auto &e:erhaiboard::fn_consumer) if(e[0]==v) return uint8_t(e[1]);
        return 0;
    }
    static uint8_t consumerToKey(uint16_t v) {
        for(const auto &e:erhaiboard::consumer_keys) if(e[0]==v) return uint8_t(e[1]);
        return 0;
    }
    static uint16_t consumerToUsage(uint16_t v) {
        for(const auto &e:erhaiboard::consumer_map) if(e[0]==v) return e[1];
        return v;
    }
    static uint8_t modifiers(uint8_t v) {
        uint8_t m=0;
        for(unsigned bit=0;bit<8;++bit) if(v>>bit&1) m|=uint8_t(1u<<erhaiboard::modifier_map[bit]);
        return m;
    }
    bool fn() const {
        for(unsigned i=2;i<8;++i) if(boot[i]==erhaiboard::fn_key) return true;
        return media[0]==0x1d0 || media[1]==0x1d0;
    }
    void keyboard(const uint8_t *d) {
        for(unsigned i=0;i<8;++i){previous[i]=boot[i];boot[i]=d[i];}
        for(unsigned i=2;i<8;++i) {
            uint8_t k=boot[i]; bool held=false;
            for(unsigned j=2;j<8;++j) held|=k==previous[j];
            if(k && !held) mapped[k]=fn()?fnKeyboard(k):k;
        }
    }
    void consumer(const uint8_t *d) {
        uint16_t oldKeys[2]={mediaAsKey[0],mediaAsKey[1]}, oldUsages[2]={mediaAsConsumer[0],mediaAsConsumer[1]};
        for(unsigned i=0;i<2;++i){oldMedia[i]=media[i];media[i]=little16(d+i*2);}
        for(unsigned i=0;i<2;++i) {
            const unsigned v=media[i];
            int old= v && v==oldMedia[0]?0:v && v==oldMedia[1]?1:-1;
            if(old>=0){mediaAsKey[i]=oldKeys[old];mediaAsConsumer[i]=oldUsages[old];continue;}
            unsigned k=fn()?fnConsumer(v):0;
            if(!k) k=consumerToKey(v);
            mediaAsKey[i]=k;
            const unsigned usage=consumerToUsage(v);
            mediaAsConsumer[i]=k || v==0x1d0 || usage>0x3ff ? 0 : usage;
        }
    }
    void release() { *this = {}; }
    bool applyKeyboard(const uint8_t *d, bool ignored) {
        if (ignored) return false;
        keyboard(d);
        return true;
    }
    bool applyConsumer(const uint8_t *d, bool ignored) {
        if (ignored) return false;
        consumer(d);
        return true;
    }
    void reports(uint8_t (&keys)[9],uint8_t (&usage)[5]) const {
        keys[0]=5; keys[1]=modifiers(boot[0]); keys[2]=fn();
        unsigned n=3;
        for(unsigned i=2;i<8;++i) if(boot[i] && boot[i]!=erhaiboard::fn_key) keys[n++]=mapped[boot[i]];
        for(unsigned i=0;i<2 && n<9;++i) if(mediaAsKey[i]) keys[n++]=uint8_t(mediaAsKey[i]);
        while(n<9) keys[n++]=0;
        usage[0]=6;
        for(unsigned i=0;i<2;++i){usage[1+2*i]=uint8_t(mediaAsConsumer[i]);usage[2+2*i]=mediaAsConsumer[i]>>8;}
    }
};

// Each HID child has its own last accepted reports. A release can fail for
// one report while the other has already reached the device.
struct KeyDelivery {
    uint8_t keys[9], media[5];

    template<class Send>
    void publish(const uint8_t (&k)[9], const uint8_t (&m)[5], Send send) {
        if (__builtin_memcmp(k, keys, sizeof(k)) && send(k, sizeof(k)))
            __builtin_memcpy(keys, k, sizeof(k));
        if (__builtin_memcmp(m, media, sizeof(m)) && send(m, sizeof(m)))
            __builtin_memcpy(media, m, sizeof(m));
    }
};

// Parse a hex byte sequence "<cmd> <payload...>" for dev-only cover report injection:
// cmd 1 (8-byte boot keyboard report), cmd 2 (4-byte consumer report) or cmd 3 (the detached cover's touch report, 30 bytes with its ID).
inline bool parseInjectReport(const char *s, size_t n, uint8_t (&raw)[30]) {
    unsigned count=0; size_t i=0;
    for(auto &b:raw) b=0;
    auto hex=[](char c)->int {
        if(c>='0' && c<='9') return c-'0';
        if(c>='a' && c<='f') return c-'a'+10;
        if(c>='A' && c<='F') return c-'A'+10;
        return -1;
    };
    while(i<n) {
        while(i<n && (s[i]==' ' || s[i]=='\t' || s[i]=='\n' || s[i]=='\r')) ++i;
        if(i==n) break;
        if(count>=sizeof(raw) || i+1>=n) return false;
        int hi=hex(s[i]), lo=hex(s[i+1]);
        if(hi<0 || lo<0) return false;
        raw[count++]=uint8_t((hi<<4)|lo);
        i+=2;
        if(i<n && s[i]!=' ' && s[i]!='\t' && s[i]!='\n' && s[i]!='\r') return false;
    }
    return (raw[0]==1 && count==9) || (raw[0]==2 && count==5) || (raw[0]==3 && count==30);
}
}
