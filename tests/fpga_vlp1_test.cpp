#include "FpgaVlp1.h"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
using namespace VaporView::FpgaVlp1;
static void check(bool x,const char *m){if(!x){std::cerr<<"FAIL: "<<m<<'\n';std::exit(1);}}

namespace VaporView::FpgaVlp1 {
struct StreamParserTestAccess {
    static std::size_t bufferedBytes(const StreamParser& parser) { return parser.buffer_.size(); }
};
}

static void testBurstAndPartialFrames()
{
    const auto frame = buildPing(4, {1, 2, 3});
    constexpr std::size_t frameCount = 600;
    std::vector<std::uint8_t> burst;
    burst.reserve(frameCount * frame.size() + 6);
    for (std::size_t i = 0; i < frameCount; ++i) burst.insert(burst.end(), frame.begin(), frame.end());
    burst.insert(burst.end(), {0xaa, 0xbb, 0xcc, 0xdd, 'V', 'L'});

    StreamParser parser;
    const auto frames = parser.feed(burst);
    check(frames.size() == frameCount && parser.frameCount() == frameCount, "all frames in burst decoded");
    for (std::size_t i = 0; i < frameCount; ++i)
        check(frames[i].streamOffset == i * frame.size() && frames[i].bytes.size() == frame.size() - 1,
              "burst offsets include padding while frame bytes exclude it");
    check(parser.pendingBytes() == 3 && parser.discardedBytes() == 3, "compaction preserves partial magic and resync counts");
    check(parser.feed(frame.data() + 2, frame.size() - 3).empty(), "frame waits for last padding byte");
    check(parser.pendingBytes() == frame.size() - 1 && parser.discardedBytes() == 4,
          "split magic consumes only the leading garbage");
    auto completed = parser.feed(frame.data() + frame.size() - 1, 1);
    check(completed.size() == 1 && completed[0].streamOffset == frameCount * frame.size() + 4 &&
          parser.frameCount() == frameCount + 1 && parser.pendingBytes() == 0, "split frame preserves absolute offset");

    check(parser.feed(frame.data(), 2).empty() && parser.expirePartial().empty() && parser.pendingBytes() == 1,
          "expiration consumes exactly one byte of a partial magic");
    check(parser.finish().empty() && parser.pendingBytes() == 0 && parser.discardedBytes() == 6,
          "EOF consumes the remaining partial frame bytes");

    StreamParser limited(kMaxFrame, 3);
    check(limited.feed({0xab, 0xab, 0xab, 0xab, 0xab, 0xab}).empty() && limited.discardedBytes() == 3,
          "exact resync limit is accepted");
    bool exceeded = false;
    try { limited.expirePartial(); } catch (const std::runtime_error&) { exceeded = true; }
    check(exceeded && limited.discardedBytes() == 4 && limited.pendingBytes() == 2,
          "resync throws after updating counters for the discard that exceeded the limit");
}

static void testRecoveryAfterResyncLimit()
{
    StreamParser parser(kMaxFrame, 4096);
    const auto frame = buildPing(10, {1, 2, 3});
    constexpr std::size_t garbageBytes = 8192;
    std::vector<std::uint8_t> bytes(garbageBytes, 0xab);
    bytes.insert(bytes.end(), frame.begin(), frame.begin() + 4);
    bool exceeded = false;
    try { parser.feed(bytes); } catch (const std::runtime_error&) { exceeded = true; }
    check(exceeded && parser.discardedBytes() == garbageBytes && parser.pendingBytes() == 4 &&
          StreamParserTestAccess::bufferedBytes(parser) == 4, "resync exception compacts away the discarded prefix");

    const auto recovered = parser.feed(frame.data() + 4, frame.size() - 4);
    check(recovered.size() == 1 && recovered.front().streamOffset == garbageBytes &&
          recovered.front().header.sequence == 10 && parser.frameCount() == 1 &&
          parser.pendingBytes() == 0 && StreamParserTestAccess::bufferedBytes(parser) == 0,
          "parser resumes with the retained frame and correct absolute offset");
    check(parser.feed(std::vector<std::uint8_t>(4099, 0xab)).empty() && parser.pendingBytes() == 3,
          "the recovered frame resets the consecutive discard count");
}

int main(){
    testBurstAndPartialFrames();
    testRecoveryAfterResyncLimit();
    check(crc32(reinterpret_cast<const std::uint8_t*>("123456789"),9)==0xcbf43926u,"CRC vector");
    std::vector<std::uint8_t> raw(8232);
    for(std::size_t i=0;i<raw.size();++i)raw[i]=static_cast<std::uint8_t>(i);
    check(crc32(raw)==0x71fe7a73u && crc32(nullptr,0)==0,"full-sized RAW fragment and empty CRC");
    auto ping=buildPing(1,{ 'P','I','N','G' });
    check(ping.size()==48 && ping[8]==48 && ping[40]=='P' && ping[43]=='G',"PING layout and padding");
    auto read=buildReadReg(2,0,5); check(read.size()==52 && read[18]==2 && read[40]==0 && read[44]==5,"READ layout");
    auto write=buildWriteReg(3,0x6004,{1}); check(write.size()==56 && write[18]==3 && write[44]==1,"WRITE layout");
    StreamParser parser; std::vector<Frame> frames; for(std::size_t i=0;i<ping.size();i+=3){auto n=parser.feed(ping.data()+i,std::min<std::size_t>(3,ping.size()-i));frames.insert(frames.end(),n.begin(),n.end());} check(frames.size()==1 && frames[0].header.sequence==1 && frames[0].payload.size()==4,"incremental parse");
    auto bad=ping; bad[12]^=1; auto good=buildGetCapabilities(9); std::vector<std::uint8_t> stream={0xaa,0x55}; stream.insert(stream.end(),bad.begin(),bad.end()); stream.insert(stream.end(),good.begin(),good.end()); auto got=parser.feed(stream); check(got.size()==1 && got[0].header.sequence==9,"bad frame one-byte resync");
    auto padded=buildPing(4,{1,2,3},1); padded.back()=7; StreamParser p2; check(p2.feed(padded).empty(),"reject nonzero padding");
    ResponseMatch key{9,1,1};
    auto response = buildFrame(FrameType::Response, 9, 1, 1, {0, 0, 0, 0});
    auto responseFrames = parser.feed(response);
    check(responseFrames.size() == 1 && matchesResponse(responseFrames[0],key),"response match type/tuple");
    bool threw=false; try{buildReadReg(1,2,1);}catch(const std::invalid_argument&){threw=true;} check(threw,"reject unaligned register");
    std::cout<<"fpga_vlp1_test passed\n";
}
