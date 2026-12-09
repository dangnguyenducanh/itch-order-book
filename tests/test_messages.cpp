// Message decoding and framing tests. Every byte string is built by hand in big-endian order from the spec
// tables (never copied from the NASDAQ file), so the tests check the decoders against the spec, not against
// themselves. Each view gets distinct values per field, so a swapped or shifted offset changes a result.
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "itch/count.hpp"
#include "itch/messages.hpp"
#include "itch/reader.hpp"

using namespace itch;

namespace {

// Builds one payload field by field, big-endian, exactly as the spec tables list the fields.
class Buf {
 public:
  Buf& u8(uint8_t v) { s_.push_back(char(v)); return *this; }
  Buf& ch(char v) { return u8(uint8_t(v)); }
  Buf& be(uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) s_.push_back(char((v >> (8 * i)) & 0xff));
    return *this;
  }
  Buf& u16(uint64_t v) { return be(v, 2); }
  Buf& u32(uint64_t v) { return be(v, 4); }
  Buf& u48(uint64_t v) { return be(v, 6); }
  Buf& u64(uint64_t v) { return be(v, 8); }
  Buf& alpha(const std::string& t, size_t n) {  // left-justified, space padded (Data Types)
    std::string x = t;
    x.resize(n, ' ');
    s_ += x;
    return *this;
  }
  const std::string& str() const { return s_; }

 private:
  std::string s_;
};

constexpr uint64_t kTs = (uint64_t(1) << 32) + 0x01020304;  // needs more than 32 bits: guards be48
constexpr uint16_t kLocate = 0x0A0B, kTracking = 0x0C0D;

// Common header: type, locate, tracking number, 6-byte timestamp (11 bytes).
Buf header(char type) {
  Buf b;
  b.ch(type).u16(kLocate).u16(kTracking).u48(kTs);
  return b;
}

void check_header(const Msg& m, char type, size_t len, const std::string& payload) {
  EXPECT_EQ(payload.size(), len) << "built payload must have the spec length";
  EXPECT_EQ(m.type(), type);
  EXPECT_EQ(m.locate(), kLocate);
  EXPECT_EQ(m.tracking(), kTracking);
  EXPECT_EQ(m.timestamp(), kTs);
  EXPECT_EQ(expected_length(type), len);
}

}  // namespace

TEST(Header, TimestampUsesAllSixBytes) {
  const std::string s = Buf().ch('S').u16(1).u16(2).u48(0x0000FFFFFFFFFFFFull).ch('O').str();
  EXPECT_EQ(Msg(s.data()).timestamp(), 0xFFFFFFFFFFFFull);
  const std::string t = Buf().ch('S').u16(1).u16(2).u48(0x000100000000ull).ch('O').str();
  EXPECT_EQ(Msg(t.data()).timestamp(), 0x100000000ull);  // 2^32: the first value a 32-bit decoder gets wrong
}

TEST(Header, EndianLoads) {
  const char b[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  EXPECT_EQ(be16(b), 0x0102u);
  EXPECT_EQ(be32(b), 0x01020304u);
  EXPECT_EQ(be64(b), 0x0102030405060708ull);
  EXPECT_EQ(be48(b), 0x010203040506ull);
}

// §1.1
TEST(Messages, SystemEvent) {
  const std::string s = header('S').ch('C').str();
  const SystemEvent m(s.data());
  check_header(m, 'S', SystemEvent::kLength, s);
  EXPECT_EQ(m.event_code(), 'C');
}

// §1.2.1
TEST(Messages, StockDirectory) {
  const std::string s = header('R').alpha("AAPL", 8).ch('Q').ch('N').u32(100).ch('Y').ch('C').alpha("Z ", 2)
                            .ch('P').ch('N').ch('N').ch('1').ch('N').u32(0x00000003).ch('N').str();
  const StockDirectory m(s.data());
  check_header(m, 'R', StockDirectory::kLength, s);
  EXPECT_EQ(m.stock(), "AAPL    ");
  EXPECT_EQ(m.market_category(), 'Q');
  EXPECT_EQ(m.financial_status(), 'N');
  EXPECT_EQ(m.round_lot_size(), 100u);
  EXPECT_EQ(m.round_lots_only(), 'Y');
  EXPECT_EQ(m.issue_classification(), 'C');
  EXPECT_EQ(m.issue_sub_type(), "Z ");
  EXPECT_EQ(m.authenticity(), 'P');
  EXPECT_EQ(m.short_sale_threshold(), 'N');
  EXPECT_EQ(m.ipo_flag(), 'N');
  EXPECT_EQ(m.luld_tier(), '1');
  EXPECT_EQ(m.etp_flag(), 'N');
  EXPECT_EQ(m.etp_leverage_factor(), 3u);
  EXPECT_EQ(m.inverse(), 'N');
}

// §1.2.2
TEST(Messages, StockTradingAction) {
  const std::string s = header('H').alpha("MSFT", 8).ch('T').ch(' ').alpha("LUDP", 4).str();
  const StockTradingAction m(s.data());
  check_header(m, 'H', StockTradingAction::kLength, s);
  EXPECT_EQ(m.stock(), "MSFT    ");
  EXPECT_EQ(m.trading_state(), 'T');
  EXPECT_EQ(m.reserved(), ' ');
  EXPECT_EQ(m.reason(), "LUDP");
}

// §1.2.3
TEST(Messages, RegSho) {
  const std::string s = header('Y').alpha("TSLA", 8).ch('1').str();
  const RegSho m(s.data());
  check_header(m, 'Y', RegSho::kLength, s);
  EXPECT_EQ(m.stock(), "TSLA    ");
  EXPECT_EQ(m.action(), '1');
}

// §1.2.4
TEST(Messages, MarketParticipantPosition) {
  const std::string s = header('L').alpha("GSCO", 4).alpha("IBM", 8).ch('Y').ch('N').ch('A').str();
  const MarketParticipantPosition m(s.data());
  check_header(m, 'L', MarketParticipantPosition::kLength, s);
  EXPECT_EQ(m.mpid(), "GSCO");
  EXPECT_EQ(m.stock(), "IBM     ");
  EXPECT_EQ(m.primary_market_maker(), 'Y');
  EXPECT_EQ(m.market_maker_mode(), 'N');
  EXPECT_EQ(m.participant_state(), 'A');
}

// §1.2.5.1
TEST(Messages, MwcbDeclineLevel) {
  const std::string s = header('V').u64(0x0102030405060708ull).u64(0x1112131415161718ull).u64(0x2122232425262728ull).str();
  const MwcbDeclineLevel m(s.data());
  check_header(m, 'V', MwcbDeclineLevel::kLength, s);
  EXPECT_EQ(m.level1(), 0x0102030405060708ull);
  EXPECT_EQ(m.level2(), 0x1112131415161718ull);
  EXPECT_EQ(m.level3(), 0x2122232425262728ull);
}

// §1.2.5.2
TEST(Messages, MwcbStatus) {
  const std::string s = header('W').ch('2').str();
  const MwcbStatus m(s.data());
  check_header(m, 'W', MwcbStatus::kLength, s);
  EXPECT_EQ(m.breached_level(), '2');
}

// §1.2.6
TEST(Messages, IpoQuotingPeriod) {
  const std::string s = header('K').alpha("NEWCO", 8).u32(34200).ch('A').u32(250000).str();
  const IpoQuotingPeriod m(s.data());
  check_header(m, 'K', IpoQuotingPeriod::kLength, s);
  EXPECT_EQ(m.stock(), "NEWCO   ");
  EXPECT_EQ(m.release_time(), 34200u);
  EXPECT_EQ(m.release_qualifier(), 'A');
  EXPECT_EQ(m.ipo_price(), 250000u);
}

// §1.2.7
TEST(Messages, LuldAuctionCollar) {
  const std::string s = header('J').alpha("AMD", 8).u32(111).u32(222).u32(333).u32(4).str();
  const LuldAuctionCollar m(s.data());
  check_header(m, 'J', LuldAuctionCollar::kLength, s);
  EXPECT_EQ(m.stock(), "AMD     ");
  EXPECT_EQ(m.reference_price(), 111u);
  EXPECT_EQ(m.upper_price(), 222u);
  EXPECT_EQ(m.lower_price(), 333u);
  EXPECT_EQ(m.extension(), 4u);
}

// §1.2.8
TEST(Messages, OperationalHalt) {
  const std::string s = header('h').alpha("NVDA", 8).ch('Q').ch('H').str();
  const OperationalHalt m(s.data());
  check_header(m, 'h', OperationalHalt::kLength, s);
  EXPECT_EQ(m.stock(), "NVDA    ");
  EXPECT_EQ(m.market_code(), 'Q');
  EXPECT_EQ(m.action(), 'H');
}

// §1.3.1. Price 200,000.0000 = 2,000,000,000 = 0x77359400 is the largest legal Price(4); it must stay unsigned.
TEST(Messages, AddOrder) {
  const std::string s = header('A').u64(0x1122334455667788ull).ch('B').u32(0xFEDCBA98).alpha("AAPL", 8).u32(2000000000u).str();
  const AddOrder m(s.data());
  check_header(m, 'A', AddOrder::kLength, s);
  EXPECT_EQ(m.ref(), 0x1122334455667788ull);
  EXPECT_EQ(m.side(), 'B');
  EXPECT_EQ(m.shares(), 0xFEDCBA98u);  // high bit set: would go negative through a signed read
  EXPECT_EQ(m.stock(), "AAPL    ");
  EXPECT_EQ(m.price(), 2000000000u);
}

// §1.3.2
TEST(Messages, AddOrderMpid) {
  const std::string s = header('F').u64(77).ch('S').u32(500).alpha("MSFT", 8).u32(1234567).alpha("NITE", 4).str();
  const AddOrderMpid m(s.data());
  check_header(m, 'F', AddOrderMpid::kLength, s);
  EXPECT_EQ(m.ref(), 77u);
  EXPECT_EQ(m.side(), 'S');
  EXPECT_EQ(m.shares(), 500u);
  EXPECT_EQ(m.stock(), "MSFT    ");
  EXPECT_EQ(m.price(), 1234567u);
  EXPECT_EQ(m.attribution(), "NITE");
}

// §1.4.1
TEST(Messages, OrderExecuted) {
  const std::string s = header('E').u64(0x0A0B0C0D0E0F1011ull).u32(300).u64(0x7766554433221100ull).str();
  const OrderExecuted m(s.data());
  check_header(m, 'E', OrderExecuted::kLength, s);
  EXPECT_EQ(m.ref(), 0x0A0B0C0D0E0F1011ull);
  EXPECT_EQ(m.shares(), 300u);
  EXPECT_EQ(m.match(), 0x7766554433221100ull);
}

// §1.4.2
TEST(Messages, OrderExecutedPrice) {
  const std::string s = header('C').u64(99).u32(40).u64(1234).ch('Y').u32(1608300).str();
  const OrderExecutedPrice m(s.data());
  check_header(m, 'C', OrderExecutedPrice::kLength, s);
  EXPECT_EQ(m.ref(), 99u);
  EXPECT_EQ(m.shares(), 40u);
  EXPECT_EQ(m.match(), 1234u);
  EXPECT_EQ(m.printable(), 'Y');
  EXPECT_EQ(m.price(), 1608300u);
}

// §1.4.3
TEST(Messages, OrderCancel) {
  const std::string s = header('X').u64(5).u32(25).str();
  const OrderCancel m(s.data());
  check_header(m, 'X', OrderCancel::kLength, s);
  EXPECT_EQ(m.ref(), 5u);
  EXPECT_EQ(m.shares(), 25u);
}

// §1.4.4
TEST(Messages, OrderDelete) {
  const std::string s = header('D').u64(0xFFFFFFFFFFFFFFFEull).str();
  const OrderDelete m(s.data());
  check_header(m, 'D', OrderDelete::kLength, s);
  EXPECT_EQ(m.ref(), 0xFFFFFFFFFFFFFFFEull);
}

// §1.4.5
TEST(Messages, OrderReplace) {
  const std::string s = header('U').u64(1001).u64(1002).u32(750).u32(1608700).str();
  const OrderReplace m(s.data());
  check_header(m, 'U', OrderReplace::kLength, s);
  EXPECT_EQ(m.ref(), 1001u);
  EXPECT_EQ(m.new_ref(), 1002u);
  EXPECT_EQ(m.shares(), 750u);
  EXPECT_EQ(m.price(), 1608700u);
}

// §1.5.1
TEST(Messages, Trade) {
  const std::string s = header('P').u64(0).ch('B').u32(100).alpha("SPY", 8).u32(2700000).u64(424242).str();
  const Trade m(s.data());
  check_header(m, 'P', Trade::kLength, s);
  EXPECT_EQ(m.ref(), 0u);
  EXPECT_EQ(m.side(), 'B');
  EXPECT_EQ(m.shares(), 100u);
  EXPECT_EQ(m.stock(), "SPY     ");
  EXPECT_EQ(m.price(), 2700000u);
  EXPECT_EQ(m.match(), 424242u);
}

// §1.5.2: shares is 8 bytes here.
TEST(Messages, CrossTrade) {
  const std::string s = header('Q').u64(0x0000000100000002ull).alpha("QQQ", 8).u32(1700000).u64(31337).ch('O').str();
  const CrossTrade m(s.data());
  check_header(m, 'Q', CrossTrade::kLength, s);
  EXPECT_EQ(m.shares(), 0x0000000100000002ull);
  EXPECT_EQ(m.stock(), "QQQ     ");
  EXPECT_EQ(m.price(), 1700000u);
  EXPECT_EQ(m.match(), 31337u);
  EXPECT_EQ(m.cross_type(), 'O');
}

// §1.5.3
TEST(Messages, BrokenTrade) {
  const std::string s = header('B').u64(555).str();
  const BrokenTrade m(s.data());
  check_header(m, 'B', BrokenTrade::kLength, s);
  EXPECT_EQ(m.match(), 555u);
}

// §1.6
TEST(Messages, Noii) {
  const std::string s = header('I').u64(1000).u64(2000).ch('B').alpha("IWM", 8).u32(11).u32(22).u32(33).ch('C').ch('L').str();
  const Noii m(s.data());
  check_header(m, 'I', Noii::kLength, s);
  EXPECT_EQ(m.paired_shares(), 1000u);
  EXPECT_EQ(m.imbalance_shares(), 2000u);
  EXPECT_EQ(m.imbalance_direction(), 'B');
  EXPECT_EQ(m.stock(), "IWM     ");
  EXPECT_EQ(m.far_price(), 11u);
  EXPECT_EQ(m.near_price(), 22u);
  EXPECT_EQ(m.reference_price(), 33u);
  EXPECT_EQ(m.cross_type(), 'C');
  EXPECT_EQ(m.price_variation(), 'L');
}

// §1.7
TEST(Messages, Rpii) {
  const std::string s = header('N').alpha("DIA", 8).ch('B').str();
  const Rpii m(s.data());
  check_header(m, 'N', Rpii::kLength, s);
  EXPECT_EQ(m.stock(), "DIA     ");
  EXPECT_EQ(m.interest_flag(), 'B');
}

// §1.8 (not in the 2019 file; decoded anyway so the table is complete)
TEST(Messages, Dlcr) {
  const std::string s = header('O').alpha("DLCO", 8).ch('Y').u32(10).u32(20).u32(30).u64(0x0000000200000001ull).u32(40).u32(50).str();
  const Dlcr m(s.data());
  check_header(m, 'O', Dlcr::kLength, s);
  EXPECT_EQ(m.stock(), "DLCO    ");
  EXPECT_EQ(m.open_eligibility(), 'Y');
  EXPECT_EQ(m.min_price(), 10u);
  EXPECT_EQ(m.max_price(), 20u);
  EXPECT_EQ(m.near_price(), 30u);
  EXPECT_EQ(m.near_time(), 0x0000000200000001ull);
  EXPECT_EQ(m.lower_collar(), 40u);
  EXPECT_EQ(m.upper_collar(), 50u);
}

TEST(Messages, SizeTableHas23TypesAndNothingElse) {
  size_t n = 0;
  for (size_t t = 0; t < 256; ++t) n += kSize[t] != 0;
  EXPECT_EQ(n, 23u);
  EXPECT_EQ(kTypes.size(), 23u);
  for (char t : kTypes) EXPECT_NE(expected_length(t), 0u) << t;
  EXPECT_EQ(expected_length('Z'), 0u);
}

// ---------------------------------------------------------------- framing (BinaryFILE §1.1, §1.2)

namespace {

// Writes a BinaryFILE: each payload behind a 2-byte big-endian length. Temp file removed in the destructor.
struct TempFile {
  std::string path;
  explicit TempFile(const std::string& bytes) {
    static int n = 0;
    path = (std::filesystem::temp_directory_path() / ("itch_test_" + std::to_string(::getpid()) + "_" + std::to_string(n++))).string();
    std::ofstream(path, std::ios::binary) << bytes;
  }
  ~TempFile() { std::remove(path.c_str()); }
};

std::string frame(const std::string& payload) { return Buf().u16(payload.size()).str() + payload; }

std::string add(uint64_t ref) {
  return header('A').u64(ref).ch('B').u32(100).alpha("TEST", 8).u32(1000000).str();
}

struct Walked {
  WalkStats st;
  std::vector<std::string> msgs;
};

Walked walk_all(const std::string& bytes, size_t window = kDefaultWindow, uint64_t limit = UINT64_MAX) {
  TempFile f(bytes);
  MappedFile m(f.path);
  Walked w;
  w.st = walk(m, [&](const char* p, uint16_t len) { w.msgs.emplace_back(p, len); }, limit, window);
  return w;
}

}  // namespace

TEST(Framing, WalksFramesInOrder) {
  const std::string bytes = frame(add(1)) + frame(header('S').ch('E').str()) + frame(add(2));
  const Walked w = walk_all(bytes);
  ASSERT_EQ(w.msgs.size(), 3u);
  EXPECT_EQ(w.st.messages, 3u);
  EXPECT_EQ(w.st.bytes, bytes.size());
  EXPECT_EQ(OrderDelete(w.msgs[0].data()).ref(), 1u);  // same ref offset (11) for A and D
  EXPECT_EQ(w.msgs[1][0], 'S');
  EXPECT_EQ(OrderDelete(w.msgs[2].data()).ref(), 2u);
  EXPECT_FALSE(w.st.end_of_session);
  EXPECT_FALSE(w.st.truncated);
}

TEST(Framing, ZeroLengthFrameEndsTheSession) {
  // §1.2: a zero length marks the end; whatever follows is not a message.
  const std::string bytes = frame(add(1)) + Buf().u16(0).str() + frame(add(2));
  const Walked w = walk_all(bytes);
  EXPECT_EQ(w.msgs.size(), 1u);
  EXPECT_TRUE(w.st.end_of_session);
  EXPECT_FALSE(w.st.truncated);
}

TEST(Framing, TruncatedLastFrameIsReportedAndNotDelivered) {
  const std::string good = frame(add(1));
  const std::string bad = frame(add(2)).substr(0, 20);  // length says 36, only 18 payload bytes present
  const Walked w = walk_all(good + bad);
  EXPECT_EQ(w.msgs.size(), 1u);
  EXPECT_TRUE(w.st.truncated);
  EXPECT_FALSE(w.st.end_of_session);
}

TEST(Framing, DanglingSingleByteIsTruncation) {
  const Walked w = walk_all(frame(add(1)) + std::string(1, '\x00'));
  EXPECT_EQ(w.msgs.size(), 1u);
  EXPECT_TRUE(w.st.truncated);
}

TEST(Framing, EmptyFileIsZeroMessages) {
  const Walked w = walk_all("");
  EXPECT_EQ(w.msgs.size(), 0u);
  EXPECT_FALSE(w.st.truncated);
}

TEST(Framing, LimitStopsEarly) {
  std::string bytes;
  for (int i = 0; i < 10; ++i) bytes += frame(add(i));
  const Walked w = walk_all(bytes, kDefaultWindow, 4);
  EXPECT_EQ(w.msgs.size(), 4u);
}

TEST(Framing, FramesCrossingWindowBoundariesAreIntact) {
  // 4096-byte windows against 38-byte frames: many frames straddle a window edge. The populate/release
  // bookkeeping must never hand out a frame from a released page or skip bytes.
  std::string bytes;
  const int n = 5000;
  for (int i = 0; i < n; ++i) bytes += frame(add(uint64_t(i) * 1000003u));
  const Walked w = walk_all(bytes, 4096);
  ASSERT_EQ(w.msgs.size(), size_t(n));
  for (int i = 0; i < n; ++i) ASSERT_EQ(OrderDelete(w.msgs[i].data()).ref(), uint64_t(i) * 1000003u) << i;
  EXPECT_EQ(w.st.bytes, bytes.size());
}

// ---------------------------------------------------------------- counting

TEST(Count, CountsMismatchesAndUnknownTypesWithoutDecodingThem) {
  // 'A' frame with a 10-byte payload (spec says 36) and a type byte 'Z' that does not exist.
  const std::string bytes = frame(add(1)) + frame(std::string("A") + std::string(9, '\x7f')) + frame("Z12345") + frame(add(2));
  TempFile f(bytes);
  MappedFile m(f.path);
  Counts c;
  const WalkStats w = walk(m, Counter<true>{c});
  EXPECT_EQ(c.total, 4u);
  EXPECT_EQ(c.mismatch, 1u);
  EXPECT_EQ(c.unknown, 1u);
  EXPECT_EQ(c.count['A'], 2u);
  EXPECT_EQ(c.sums['A'].ref, 3u);  // only the two good frames contribute
  EXPECT_EQ(c.max_ref, 2u);
  EXPECT_EQ(c.last_type, 'A');
  (void)w;
}

TEST(Count, ChecksumsAndJsonShape) {
  const std::string bytes = frame(add(5)) + frame(header('U').u64(5).u64(9).u32(10).u32(2000000000u).str()) +
                            frame(header('S').ch('C').str()) + Buf().u16(0).str();
  TempFile f(bytes);
  MappedFile m(f.path);
  Counts c;
  const WalkStats w = walk(m, Counter<true>{c});
  EXPECT_EQ(c.max_ref, 9u);  // U's new ref counts as a created reference
  EXPECT_EQ(c.sums['U'].price, 2000000000u);
  EXPECT_EQ(c.sums['A'].timestamp, kTs);
  EXPECT_EQ(c.last_event, 'C');
  EXPECT_TRUE(w.end_of_session);
  std::ostringstream o;
  write_json(o, c, w, true);
  const std::string j = o.str();
  EXPECT_NE(j.find("\"end_of_session\": true"), std::string::npos);
  EXPECT_NE(j.find("\"last_system_event\": \"C\""), std::string::npos);
  EXPECT_NE(j.find("\"sum_new_ref\": 9"), std::string::npos);
  EXPECT_EQ(j.find("\"sum_new_ref\"", j.find("\"sum_new_ref\"") + 1), std::string::npos) << "only U has new_ref";
}
