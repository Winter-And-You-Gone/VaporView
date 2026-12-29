#pragma once

#include <QByteArray>
#include <QtGlobal>

namespace VaporView::FpgaExtensions {
constexpr quint32 RawSchema2 = 1u;
constexpr quint32 Ai8Scan = 2u;
constexpr quint32 Ai8Parameters = 4u;
constexpr quint32 EpsilonMailbox = 8u;
constexpr quint32 Rd105 = 16u;
constexpr quint32 DliaCutoff = 32u;
constexpr quint32 DliaNative = 64u;
// Protocol decoders also recognize historical sources. Live control is narrower.
inline bool liveSensor(quint16 source) { return source >= 0x40 && source <= 0x44; }
inline bool retiredSource(quint16 source) {
    return source==0x11 || source==0x13 || source==0x21 || source==0x31 || source==0x45
        || source==0x46 || source==0x49 || source==0x4a;
}
inline bool retiredRegister(quint32 address) {
    const auto page=address>>8;
    return page==0x21 || page==0x31 || page==0x41 || page==0x51 || page==0x65
        || page==0x66 || page==0x67 || page==0x69 || page==0x6a;
}
constexpr quint64 AcquisitionMask=(1ULL<<16)|(1ULL<<32)|(1ULL<<48);
constexpr quint32 StreamLow=0xffffffffu & ~0x000a06e0u; // No retired peripherals or WMS1/DAC1.
constexpr quint32 StreamHigh=0xffffffffu & ~0x00020002u; // No ADC1/DLIA1.
inline bool allowedWrite(quint32 address, quint32 value) {
    if(retiredRegister(address))return false;
    if(address==0x50)return !(value&2u);
    if(address==0x2c)return !(value&~StreamLow);
    if(address==0x30)return !(value&~StreamHigh);
    return true;
}
inline bool sensor(quint16 source) { return (source >= 0x40 && source <= 0x46) || source == 0x4a; }
inline bool cutoff(quint32 hz) {
    return hz==100 || hz==250 || hz==500 || hz==1000 || hz==2000 || hz==5000 || hz==10000;
}
inline bool rtcmFrame(const QByteArray& bytes) {
    if(bytes.size()<6 || bytes.size()>1029 || quint8(bytes[0])!=0xd3 || (quint8(bytes[1])&0xfc)
        || (((quint8(bytes[1])&3)<<8)|quint8(bytes[2]))+6!=bytes.size())return false;
    quint32 crc=0;
    for(int i=0;i<bytes.size()-3;++i) {
        crc^=quint32(quint8(bytes[i]))<<16;
        for(int j=0;j<8;++j) {crc<<=1;if(crc&0x1000000)crc^=0x1864cfb;}
    }
    const int n=int(bytes.size());
    return (crc&0xffffff)==((quint32(quint8(bytes[n-3]))<<16)|(quint32(quint8(bytes[n-2]))<<8)|quint8(bytes[n-1]));
}
}
