// SPDX-License-Identifier: BSD-2-Clause-Patent
// Mac key positions of [keyboard.layout]: raw cover reports in, HID reports out.
#include "../KeyState.h"
#include "../BleReports.h"
#include "../HidReports.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>

using erhaiwire::KeyState;

struct Out { uint8_t keys[9], usage[5]; };

static Out boot(KeyState &s, uint8_t modifiers, std::initializer_list<uint8_t> pressed) {
    uint8_t d[8]={modifiers,0};
    unsigned i=2;
    for(auto k:pressed) d[i++]=k;
    s.keyboard(d);
    Out o; s.reports(o.keys,o.usage);
    return o;
}
static Out media(KeyState &s, uint16_t a, uint16_t b=0) {
    const uint8_t d[4]={uint8_t(a),uint8_t(a>>8),uint8_t(b),uint8_t(b>>8)};
    s.consumer(d);
    Out o; s.reports(o.keys,o.usage);
    return o;
}
// The bit of input report 5 that the descriptor gives USAGE of PAGE, counted from the byte after the report ID.
static unsigned fieldBit(uint16_t page, uint16_t usage) {
    unsigned size=0, count=0, bit=0; uint32_t currentPage=0, first=0;
    const auto &d=erhaikbd::kKeyboardDescriptor;
    for(unsigned i=0;i<sizeof(d);) {
        const unsigned length=d[i]&3; uint32_t v=0;
        for(unsigned b=0;b<length;++b) v|=uint32_t(d[i+1+b])<<(8*b);
        switch(d[i]&0xfc) {
        case 0x04: currentPage=v; break;
        case 0x08: case 0x18: first=v; break;
        case 0x74: size=v; break;
        case 0x94: count=v; break;
        case 0x80:
            if(size==1 && !(v&1) && currentPage==page && usage>=first && usage<first+count) return bit+usage-first;
            bit+=size*count;
            break;
        }
        i+=1+length;
    }
    assert(!"usage not in the descriptor");
    return 0;
}
// Apple's top case page, the fn or Globe key: held fn reaches macOS there and nowhere else.
static const unsigned fnBit=fieldBit(0xff,0x03);
constexpr bool fnDown=true;
static bool keys(const Out &o, uint8_t modifiers, std::initializer_list<uint8_t> expected, bool fn=false) {
    uint8_t want[9]={5,modifiers,0};
    if(fn) want[1+fnBit/8]|=uint8_t(1u<<fnBit%8);
    unsigned i=3;
    for(auto k:expected) want[i++]=k;
    return !memcmp(o.keys,want,sizeof(want));
}
static unsigned consumer(const Out &o, unsigned slot=0) {
    return o.usage[1+2*slot]|unsigned(o.usage[2+2*slot])<<8;
}

int main() {
    // Modifier bits: 0 LCtrl, 1 LShift, 2 LAlt, 3 LGUI, 4 RCtrl, 5 RShift, 6 RAlt, 7 RGUI.
    {
        KeyState s{};
        assert(keys(boot(s,0x04,{}),0x08,{}));   // Alt next to the space bar: Left Command
        assert(keys(boot(s,0x08,{}),0x04,{}));   // OS/GUI key further out: Left Option
        assert(keys(boot(s,0x40,{}),0x80,{}));   // right Alt: Right Command
        assert(keys(boot(s,0x10,{}),0x40,{}));   // right Control: Right Option
        assert(keys(boot(s,0x80,{}),0x40,{}));   // right GUI (if any): Right Option
        assert(keys(boot(s,0x90,{}),0x40,{}));   // both RCtrl and RGUI merge cleanly into Right Option
        assert(keys(boot(s,0x01,{}),0x01,{}));   // Control stays at the far left
        assert(keys(boot(s,0x22,{}),0x22,{}));   // Shift unchanged
        assert(keys(boot(s,0x0c,{0x06}),0x0c,{0x06})); // Alt+GUI+C: Command+Option+C
        assert(keys(boot(s,0x04,{0x14}),0x08,{0x14})); // Alt+Q quits as Command+Q
        assert(keys(boot(s,0x42,{0x50}),0x82,{0x50})); // RAlt+LShift+Left: RCommand+LShift+Left
        assert(keys(boot(s,0,{}),0,{}));
    }
    // Fn (the magnifier key, erhaiboard::fn_key = 0x72): navigation and top-row keys;
    // a held key keeps its press-time usage regardless of Fn changes.
    {
        KeyState s{};
        assert(keys(boot(s,0,{0x50}),0,{0x50}));
        assert(keys(boot(s,0,{0x50,0x72}),0,{0x50},fnDown)); // Fn pressed after Left: still Left
        assert(keys(boot(s,0,{}),0,{}));
        assert(keys(boot(s,0,{0x72}),0,{},fnDown));          // Fn alone: the Globe key, and no F23
        assert(keys(boot(s,0,{0x72,0x50}),0,{0x4a},fnDown)); // Home
        assert(keys(boot(s,0,{0x50}),0,{0x4a}));             // Fn released first: still Home
        assert(keys(boot(s,0,{}),0,{}));
        assert(keys(boot(s,0,{0x50,0x72}),0,{0x4a},fnDown)); // Left and Fn pressed in same report: Home
        assert(keys(boot(s,0,{}),0,{}));
        const uint8_t nav[][2]={{0x4f,0x4d},{0x52,0x4b},{0x51,0x4e},{0x2a,0x4c},{0x68,0x3c},{0x6b,0x3d},
                                {0x6c,0x3d},{0x46,0x3e},{0x73,0x3f},{0x04,0x04}};
        for(auto &e:nav) {
            assert(keys(boot(s,0,{0x72,e[0]}),0,{e[1]},fnDown));
            assert(keys(boot(s,0,{}),0,{}));
            assert(keys(boot(s,0,{e[0]}),0,{e[0]}));         // without Fn: unchanged
            assert(keys(boot(s,0,{}),0,{}));
        }
        assert(keys(boot(s,0x04,{0x72,0x2a}),0x08,{0x4c},fnDown)); // modifiers still remapped under Fn
        assert(keys(boot(s,0,{0x39}),0,{0x39}));             // Caps Lock unchanged
        assert(keys(boot(s,0,{0x4c}),0,{0x4c}));             // dedicated Forward Delete unchanged
        assert(keys(boot(s,0,{}),0,{}));
    }
    // Top row consumer usages: media without Fn, F keys with Fn; Escape and private usages.
    {
        KeyState s{};
        Out o=media(s,0x70);
        assert(consumer(o)==0x70 && keys(o,0,{}));
        assert(consumer(media(s,0))==0);
        const uint16_t row[]={0x70,0x6f,0x391,0x392,0x38e,0xb6,0xcd,0xb5,0xe2,0xea,0xe9};
        for(unsigned i=0;i<11;++i) {
            boot(s,0,{0x72});
            const uint8_t f=uint8_t(i<4?0x3a+i:0x3b+i); // F1..F4, then the lock key is F6
            o=media(s,row[i]);
            assert(keys(o,0,{f},fnDown) && consumer(o)==0);
            o=boot(s,0,{});
            assert(keys(o,0,{f}) && consumer(o)==0);         // Fn released first: F key stays held
            assert(keys(media(s,0),0,{}));
        }
        // Consumer slot swap keeps press-time F-key mapping across Fn release.
        boot(s,0,{0x72});
        o=media(s,0x70,0x6f);
        assert(keys(o,0,{0x3a,0x3b},fnDown) && consumer(o)==0);
        boot(s,0,{});
        o=media(s,0x6f,0);
        assert(keys(o,0,{0x3b}) && consumer(o)==0);
        assert(keys(media(s,0),0,{}));
        // Physical Escape (consumer Back 0x224) stays Escape with and without Fn.
        o=media(s,0x224);
        assert(keys(o,0,{0x29}) && consumer(o)==0);
        assert(keys(media(s,0),0,{}));
        boot(s,0,{0x72});
        o=media(s,0x224);
        assert(keys(o,0,{0x29},fnDown) && consumer(o)==0);
        boot(s,0,{});
        assert(keys(media(s,0),0,{}));
        // Private consumer usages without Fn (sourced from [keyboard.layout] consumer_map).
        assert(consumer(media(s,0x38e))==0x19e);             // AL Terminal Lock
        assert(consumer(media(s,0x393))==0x221);             // AC Search
        o=media(s,0x394);
        assert(consumer(o)==0x29f && keys(o,0,{}));          // AC Desktop Show All Windows (Mission Control)
        o=media(s,0x390);
        assert(consumer(o)==0x29d && keys(o,0,{}));          // AC Next Keyboard Layout Select (Globe)
        // Two native top-row consumer keys pressed simultaneously keep both mapped usages.
        o=media(s,0x394,0x390);
        assert(consumer(o,0)==0x29f && consumer(o,1)==0x29d && keys(o,0,{}));
        assert(keys(media(s,0),0,{}));
    }
    // Dev-only inject parser takes whole reports 1 to 3 and rejects malformed input.
    {
        uint8_t r[30];
        auto parses=[&](const char *text){return erhaiwire::parseInjectReport(text,strlen(text),r);};
        assert(parses("01 04 00 14 00 00 00 00 00") && r[0]==1 && r[1]==0x04 && r[3]==0x14 && r[8]==0);
        assert(parses("02 70 00 00 00\n") && r[0]==2 && r[1]==0x70 && r[2]==0);
        std::string zeros; for(int i=0;i<20;++i) zeros+=" 00";
        const std::string touch="03 03 34 02 78 01"+zeros+" 64 00 01 01";
        assert(parses(touch.c_str()) && r[0]==3 && r[2]==0x34 && r[26]==0x64 && r[29]==1);
        for(const char *bad:{"","01 04 00","03 00 00 00 00","02 zz 00 00 00","02 700 00 00 00"}) assert(!parses(bad));
        assert(!parses((touch+" 00").c_str()));
    }
    // Lid closed: release clears held keys/media, and closed-lid reports are gated.
    {
        KeyState s{};
        const uint8_t keyDown[8]={0x04,0,0x04,0,0,0,0,0};   // Alt+A (Left Command + A)
        const uint8_t volUp[4]={0xe9,0x00,0,0};
        assert(s.applyKeyboard(keyDown,false));
        assert(s.applyConsumer(volUp,false));
        Out o{}; s.reports(o.keys,o.usage);
        assert(keys(o,0x08,{0x04}) && consumer(o)==0xe9);
        // Closing the cover clears all held keyboard and consumer state.
        s.release();
        s.reports(o.keys,o.usage);
        assert(keys(o,0,{}) && consumer(o)==0);
        // While closed, both keyboard and consumer reports are ignored.
        assert(!s.applyKeyboard(keyDown,true));
        assert(!s.applyConsumer(volUp,true));
        s.reports(o.keys,o.usage);
        assert(keys(o,0,{}) && consumer(o)==0);
        // Reopening restores normal reporting.
        assert(s.applyKeyboard(keyDown,false));
        s.reports(o.keys,o.usage);
        assert(keys(o,0x08,{0x04}));
    }
    // A failed release must not suppress the next identical report or
    // force an already accepted report to be delivered again.
    for (unsigned fail : {1u, 2u, 3u}) {
        KeyState s{};
        boot(s,0,{0x39});
        Out down=media(s,0xe9);
        s.release();
        Out up; s.reports(up.keys,up.usage);
        erhaiwire::KeyDelivery child{};
        unsigned received=0;
        auto publish=[&](const Out &now, unsigned reject=0) {
            unsigned attempts=0;
            child.publish(now.keys,now.usage,[&](const uint8_t *data, unsigned n) {
                assert((data[0]==5 && n==9) || (data[0]==6 && n==5));
                unsigned bit=1u<<(data[0]-5);
                assert(!(attempts&bit));
                attempts|=bit;
                if (reject&bit) return false;
                if (data[data[0]==5 ? 3 : 1]) received|=bit;
                else received&=~bit;
                return true;
            });
            return attempts;
        };
        assert(publish(down)==3 && received==3);
        assert(publish(up,fail)==3 && received==fail);
        assert(publish(up)==fail && !received);
        assert(!publish(up));
        // A rejected press which is no longer held must not be replayed.
        assert(publish(down,fail)==3 && received==(3u^fail));
        assert(publish(up)==(3u^fail) && !received);
    }
    // Detached BLE cover: reports 1 and 2 take the attached path's layout.
    // The magnifier and magnifier + microphone reports are captures from 22d9:3869;
    // the others follow the same report 1 and report 2 layouts of the BLE map.
    {
        KeyState s{};
        auto ble=[&s](std::initializer_list<uint8_t> raw) {
            uint8_t r[9]={}; unsigned i=0;
            for(auto b:raw) r[i++]=b;
            assert(r[0]==1 && i==erhaible::reportSize(1));
            assert(erhaible::applyKeys(s,r));
            Out o; s.reports(o.keys,o.usage);
            return o;
        };
        auto bleMedia=[&s](uint8_t lo, uint8_t hi) {
            const uint8_t r[3]={2,lo,hi};
            assert(erhaible::applyKeys(s,r));
            Out o; s.reports(o.keys,o.usage);
            return o;
        };
        // Magnifier alone is the Globe key, as attached.
        assert(keys(ble({1,0,0,0x72,0,0,0,0,0}),0,{},fnDown));
        // Magnifier + microphone (0x68) is F3, as attached; it stays F3 until released.
        assert(keys(ble({1,0,0,0x72,0x68,0,0,0,0}),0,{0x3c},fnDown));
        assert(keys(ble({1,0,0,0,0x68,0,0,0,0}),0,{0x3c}));
        assert(keys(ble({1,0,0,0,0,0,0,0,0}),0,{}));
        // Magnifier + Up is Page Up.
        ble({1,0,0,0x72,0,0,0,0,0});
        assert(keys(ble({1,0,0,0x72,0x52,0,0,0,0}),0,{0x4b},fnDown));
        assert(keys(ble({1,0,0,0,0,0,0,0,0}),0,{}));
        // Left Alt (bit 2) is Command (bit 3) and Left GUI is Option, as attached.
        assert(keys(ble({1,0x04,0,0x04,0,0,0,0,0}),0x08,{0x04}));
        assert(keys(ble({1,0x08,0,0,0,0,0,0,0}),0x04,{}));
        assert(keys(ble({1,0,0,0,0,0,0,0,0}),0,{}));
        // Report 2 bits follow the map: bit 6 is Volume Up 0xe9, bit 8 is Back 0x224 (Escape).
        assert(consumer(bleMedia(0x40,0))==0xe9);
        assert(consumer(bleMedia(0,0))==0);
        Out o=bleMedia(0,1);
        assert(keys(o,0,{0x29}) && consumer(o)==0);
        assert(keys(bleMedia(0,0),0,{}));
        // Two bits give both usages; bits past the ninth are padding.
        o=bleMedia(0x03,0xfe);
        assert(consumer(o,0)==0x6f && consumer(o,1)==0x70);
        assert(consumer(bleMedia(0,0))==0);
        // With the magnifier held the top-row consumer keys become F keys by position.
        ble({1,0,0,0x72,0,0,0,0,0});
        o=bleMedia(0x02,0);
        assert(keys(o,0,{0x3a},fnDown) && consumer(o)==0);
        bleMedia(0,0);
        assert(keys(ble({1,0,0,0,0,0,0,0,0}),0,{}));
    }
    puts("key-layout: ok");
}
