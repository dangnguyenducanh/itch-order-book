#pragma once
// ITCH 5.0 message views. One struct per message type, offsets and lengths read off the tables in
// "Nasdaq TotalView-ITCH 5.0" (spec PDF, revision 2023-04-28); each struct cites its section.
//
// Why views and not decoded structs: a view is one pointer into the mmapped file. Accessors decode a field only
// when it is read, so the book reads 3-4 fields of an Add and never pays for the other ones. All accessors are
// inline and compile to a load + bswap at a constant offset.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "itch/endian.hpp"

namespace itch {

// Common header, every type (spec §1, each table's first four rows).
struct Msg {
  static constexpr size_t kLocate = 1, kTracking = 3, kTimestamp = 5, kBody = 11;
  const char* p;
  explicit Msg(const char* m) : p(m) {}
  char type() const { return p[0]; }
  uint16_t locate() const { return be16(p + kLocate); }      // stock locate, 0 for market-wide messages
  uint16_t tracking() const { return be16(p + kTracking); }  // Nasdaq internal tracking number
  uint64_t timestamp() const { return be48(p + kTimestamp); } // ns since midnight, 6 bytes
};

// §1.1 System Event Message, 12 bytes.
struct SystemEvent : Msg {
  using Msg::Msg;
  static constexpr char kType = 'S';
  static constexpr size_t kLength = 12, kEventCode = 11;
  char event_code() const { return p[kEventCode]; }  // O S Q M E C
};
static_assert(SystemEvent::kEventCode + 1 == SystemEvent::kLength);

// §1.2.1 Stock Directory, 39 bytes.
struct StockDirectory : Msg {
  using Msg::Msg;
  static constexpr char kType = 'R';
  static constexpr size_t kLength = 39, kStock = 11, kMarketCategory = 19, kFinancialStatus = 20,
                          kRoundLotSize = 21, kRoundLotsOnly = 25, kIssueClassification = 26,
                          kIssueSubType = 27, kAuthenticity = 29, kShortSaleThreshold = 30, kIpoFlag = 31,
                          kLuldTier = 32, kEtpFlag = 33, kEtpLeverageFactor = 34, kInverse = 38;
  std::string_view stock() const { return {p + kStock, 8}; }
  char market_category() const { return p[kMarketCategory]; }
  char financial_status() const { return p[kFinancialStatus]; }
  uint32_t round_lot_size() const { return be32(p + kRoundLotSize); }
  char round_lots_only() const { return p[kRoundLotsOnly]; }
  char issue_classification() const { return p[kIssueClassification]; }
  std::string_view issue_sub_type() const { return {p + kIssueSubType, 2}; }
  char authenticity() const { return p[kAuthenticity]; }
  char short_sale_threshold() const { return p[kShortSaleThreshold]; }
  char ipo_flag() const { return p[kIpoFlag]; }
  char luld_tier() const { return p[kLuldTier]; }
  char etp_flag() const { return p[kEtpFlag]; }
  uint32_t etp_leverage_factor() const { return be32(p + kEtpLeverageFactor); }
  char inverse() const { return p[kInverse]; }
};
static_assert(StockDirectory::kInverse + 1 == StockDirectory::kLength);

// §1.2.2 Stock Trading Action, 25 bytes.
struct StockTradingAction : Msg {
  using Msg::Msg;
  static constexpr char kType = 'H';
  static constexpr size_t kLength = 25, kStock = 11, kTradingState = 19, kReserved = 20, kReason = 21;
  std::string_view stock() const { return {p + kStock, 8}; }
  char trading_state() const { return p[kTradingState]; }  // H halted, P paused, Q quotation only, T trading
  char reserved() const { return p[kReserved]; }
  std::string_view reason() const { return {p + kReason, 4}; }
};
static_assert(StockTradingAction::kReason + 4 == StockTradingAction::kLength);

// §1.2.3 Reg SHO Short Sale Price Test Restricted Indicator, 20 bytes.
struct RegSho : Msg {
  using Msg::Msg;
  static constexpr char kType = 'Y';
  static constexpr size_t kLength = 20, kStock = 11, kAction = 19;
  std::string_view stock() const { return {p + kStock, 8}; }
  char action() const { return p[kAction]; }
};
static_assert(RegSho::kAction + 1 == RegSho::kLength);

// §1.2.4 Market Participant Position, 26 bytes.
struct MarketParticipantPosition : Msg {
  using Msg::Msg;
  static constexpr char kType = 'L';
  static constexpr size_t kLength = 26, kMpid = 11, kStock = 15, kPrimaryMarketMaker = 23, kMarketMakerMode = 24,
                          kParticipantState = 25;
  std::string_view mpid() const { return {p + kMpid, 4}; }
  std::string_view stock() const { return {p + kStock, 8}; }
  char primary_market_maker() const { return p[kPrimaryMarketMaker]; }
  char market_maker_mode() const { return p[kMarketMakerMode]; }
  char participant_state() const { return p[kParticipantState]; }
};
static_assert(MarketParticipantPosition::kParticipantState + 1 == MarketParticipantPosition::kLength);

// §1.2.5.1 MWCB Decline Level, 35 bytes. Levels are Price(8): 8 implied decimals.
struct MwcbDeclineLevel : Msg {
  using Msg::Msg;
  static constexpr char kType = 'V';
  static constexpr size_t kLength = 35, kLevel1 = 11, kLevel2 = 19, kLevel3 = 27;
  uint64_t level1() const { return be64(p + kLevel1); }
  uint64_t level2() const { return be64(p + kLevel2); }
  uint64_t level3() const { return be64(p + kLevel3); }
};
static_assert(MwcbDeclineLevel::kLevel3 + 8 == MwcbDeclineLevel::kLength);

// §1.2.5.2 MWCB Status, 12 bytes.
struct MwcbStatus : Msg {
  using Msg::Msg;
  static constexpr char kType = 'W';
  static constexpr size_t kLength = 12, kBreachedLevel = 11;
  char breached_level() const { return p[kBreachedLevel]; }
};
static_assert(MwcbStatus::kBreachedLevel + 1 == MwcbStatus::kLength);

// §1.2.6 IPO Quoting Period Update, 28 bytes.
struct IpoQuotingPeriod : Msg {
  using Msg::Msg;
  static constexpr char kType = 'K';
  static constexpr size_t kLength = 28, kStock = 11, kReleaseTime = 19, kReleaseQualifier = 23, kIpoPrice = 24;
  std::string_view stock() const { return {p + kStock, 8}; }
  uint32_t release_time() const { return be32(p + kReleaseTime); }  // seconds since midnight
  char release_qualifier() const { return p[kReleaseQualifier]; }
  uint32_t ipo_price() const { return be32(p + kIpoPrice); }  // Price(4)
};
static_assert(IpoQuotingPeriod::kIpoPrice + 4 == IpoQuotingPeriod::kLength);

// §1.2.7 LULD Auction Collar, 35 bytes.
struct LuldAuctionCollar : Msg {
  using Msg::Msg;
  static constexpr char kType = 'J';
  static constexpr size_t kLength = 35, kStock = 11, kReferencePrice = 19, kUpperPrice = 23, kLowerPrice = 27,
                          kExtension = 31;
  std::string_view stock() const { return {p + kStock, 8}; }
  uint32_t reference_price() const { return be32(p + kReferencePrice); }
  uint32_t upper_price() const { return be32(p + kUpperPrice); }
  uint32_t lower_price() const { return be32(p + kLowerPrice); }
  uint32_t extension() const { return be32(p + kExtension); }
};
static_assert(LuldAuctionCollar::kExtension + 4 == LuldAuctionCollar::kLength);

// §1.2.8 Operational Halt, 21 bytes.
struct OperationalHalt : Msg {
  using Msg::Msg;
  static constexpr char kType = 'h';
  static constexpr size_t kLength = 21, kStock = 11, kMarketCode = 19, kAction = 20;
  std::string_view stock() const { return {p + kStock, 8}; }
  char market_code() const { return p[kMarketCode]; }  // Q Nasdaq, B BX, X PSX
  char action() const { return p[kAction]; }            // H halted, T resumed
};
static_assert(OperationalHalt::kAction + 1 == OperationalHalt::kLength);

// §1.3.1 Add Order, no MPID attribution, 36 bytes. §1.3.2 (type F) is the same plus a 4-byte attribution.
struct AddOrder : Msg {
  using Msg::Msg;
  static constexpr char kType = 'A';
  static constexpr size_t kLength = 36, kRef = 11, kSide = 19, kShares = 20, kStock = 24, kPrice = 32;
  uint64_t ref() const { return be64(p + kRef); }
  char side() const { return p[kSide]; }  // B buy, S sell
  uint32_t shares() const { return be32(p + kShares); }
  std::string_view stock() const { return {p + kStock, 8}; }
  uint32_t price() const { return be32(p + kPrice); }  // Price(4)
};
static_assert(AddOrder::kPrice + 4 == AddOrder::kLength);

// §1.3.2 Add Order with MPID attribution, 40 bytes.
struct AddOrderMpid : AddOrder {
  using AddOrder::AddOrder;
  static constexpr char kType = 'F';
  static constexpr size_t kLength = 40, kAttribution = 36;
  std::string_view attribution() const { return {p + kAttribution, 4}; }
};
static_assert(AddOrderMpid::kAttribution + 4 == AddOrderMpid::kLength);

// §1.4.1 Order Executed, 31 bytes.
struct OrderExecuted : Msg {
  using Msg::Msg;
  static constexpr char kType = 'E';
  static constexpr size_t kLength = 31, kRef = 11, kShares = 19, kMatch = 23;
  uint64_t ref() const { return be64(p + kRef); }
  uint32_t shares() const { return be32(p + kShares); }  // executed shares
  uint64_t match() const { return be64(p + kMatch); }
};
static_assert(OrderExecuted::kMatch + 8 == OrderExecuted::kLength);

// §1.4.2 Order Executed With Price, 36 bytes. The book reduces the order at its resting price; the execution
// price here only matters for trade statistics.
struct OrderExecutedPrice : OrderExecuted {
  using OrderExecuted::OrderExecuted;
  static constexpr char kType = 'C';
  static constexpr size_t kLength = 36, kPrintable = 31, kPrice = 32;
  char printable() const { return p[kPrintable]; }
  uint32_t price() const { return be32(p + kPrice); }  // execution price, Price(4)
};
static_assert(OrderExecutedPrice::kPrice + 4 == OrderExecutedPrice::kLength);

// §1.4.3 Order Cancel (partial), 23 bytes.
struct OrderCancel : Msg {
  using Msg::Msg;
  static constexpr char kType = 'X';
  static constexpr size_t kLength = 23, kRef = 11, kShares = 19;
  uint64_t ref() const { return be64(p + kRef); }
  uint32_t shares() const { return be32(p + kShares); }  // cancelled shares
};
static_assert(OrderCancel::kShares + 4 == OrderCancel::kLength);

// §1.4.4 Order Delete, 19 bytes.
struct OrderDelete : Msg {
  using Msg::Msg;
  static constexpr char kType = 'D';
  static constexpr size_t kLength = 19, kRef = 11;
  uint64_t ref() const { return be64(p + kRef); }
};
static_assert(OrderDelete::kRef + 8 == OrderDelete::kLength);

// §1.4.5 Order Replace, 35 bytes. Side and stock are not in the message: keep them from the original order.
struct OrderReplace : Msg {
  using Msg::Msg;
  static constexpr char kType = 'U';
  static constexpr size_t kLength = 35, kRef = 11, kNewRef = 19, kShares = 27, kPrice = 31;
  uint64_t ref() const { return be64(p + kRef); }  // original order reference number
  uint64_t new_ref() const { return be64(p + kNewRef); }
  uint32_t shares() const { return be32(p + kShares); }  // new total displayed shares
  uint32_t price() const { return be32(p + kPrice); }
};
static_assert(OrderReplace::kPrice + 4 == OrderReplace::kLength);

// §1.5.1 Trade (non-cross), 44 bytes. Executions of non-displayed orders: never in the book.
struct Trade : Msg {
  using Msg::Msg;
  static constexpr char kType = 'P';
  static constexpr size_t kLength = 44, kRef = 11, kSide = 19, kShares = 20, kStock = 24, kPrice = 32, kMatch = 36;
  uint64_t ref() const { return be64(p + kRef); }
  char side() const { return p[kSide]; }
  uint32_t shares() const { return be32(p + kShares); }
  std::string_view stock() const { return {p + kStock, 8}; }
  uint32_t price() const { return be32(p + kPrice); }
  uint64_t match() const { return be64(p + kMatch); }
};
static_assert(Trade::kMatch + 8 == Trade::kLength);

// §1.5.2 Cross Trade, 40 bytes. Note shares is 8 bytes here, unlike every other message.
struct CrossTrade : Msg {
  using Msg::Msg;
  static constexpr char kType = 'Q';
  static constexpr size_t kLength = 40, kShares = 11, kStock = 19, kPrice = 27, kMatch = 31, kCrossType = 39;
  uint64_t shares() const { return be64(p + kShares); }
  std::string_view stock() const { return {p + kStock, 8}; }
  uint32_t price() const { return be32(p + kPrice); }  // cross price
  uint64_t match() const { return be64(p + kMatch); }
  char cross_type() const { return p[kCrossType]; }
};
static_assert(CrossTrade::kCrossType + 1 == CrossTrade::kLength);

// §1.5.3 Broken Trade / Order Execution, 19 bytes.
struct BrokenTrade : Msg {
  using Msg::Msg;
  static constexpr char kType = 'B';
  static constexpr size_t kLength = 19, kMatch = 11;
  uint64_t match() const { return be64(p + kMatch); }
};
static_assert(BrokenTrade::kMatch + 8 == BrokenTrade::kLength);

// §1.6 Net Order Imbalance Indicator (NOII), 50 bytes.
struct Noii : Msg {
  using Msg::Msg;
  static constexpr char kType = 'I';
  static constexpr size_t kLength = 50, kPairedShares = 11, kImbalanceShares = 19, kImbalanceDirection = 27,
                          kStock = 28, kFarPrice = 36, kNearPrice = 40, kReferencePrice = 44, kCrossType = 48,
                          kPriceVariation = 49;
  uint64_t paired_shares() const { return be64(p + kPairedShares); }
  uint64_t imbalance_shares() const { return be64(p + kImbalanceShares); }
  char imbalance_direction() const { return p[kImbalanceDirection]; }
  std::string_view stock() const { return {p + kStock, 8}; }
  uint32_t far_price() const { return be32(p + kFarPrice); }
  uint32_t near_price() const { return be32(p + kNearPrice); }
  uint32_t reference_price() const { return be32(p + kReferencePrice); }
  char cross_type() const { return p[kCrossType]; }
  char price_variation() const { return p[kPriceVariation]; }
};
static_assert(Noii::kPriceVariation + 1 == Noii::kLength);

// §1.7 Retail Price Improvement Indicator (RPII), 20 bytes.
struct Rpii : Msg {
  using Msg::Msg;
  static constexpr char kType = 'N';
  static constexpr size_t kLength = 20, kStock = 11, kInterestFlag = 19;
  std::string_view stock() const { return {p + kStock, 8}; }
  char interest_flag() const { return p[kInterestFlag]; }
};
static_assert(Rpii::kInterestFlag + 1 == Rpii::kLength);

// §1.8 Direct Listing with Capital Raise Price Discovery, 48 bytes (added 2023; absent from 2019 files).
struct Dlcr : Msg {
  using Msg::Msg;
  static constexpr char kType = 'O';
  static constexpr size_t kLength = 48, kStock = 11, kOpenEligibility = 19, kMinPrice = 20, kMaxPrice = 24,
                          kNearPrice = 28, kNearTime = 32, kLowerCollar = 40, kUpperCollar = 44;
  std::string_view stock() const { return {p + kStock, 8}; }
  char open_eligibility() const { return p[kOpenEligibility]; }
  uint32_t min_price() const { return be32(p + kMinPrice); }
  uint32_t max_price() const { return be32(p + kMaxPrice); }
  uint32_t near_price() const { return be32(p + kNearPrice); }
  uint64_t near_time() const { return be64(p + kNearTime); }
  uint32_t lower_collar() const { return be32(p + kLowerCollar); }
  uint32_t upper_collar() const { return be32(p + kUpperCollar); }
};
static_assert(Dlcr::kUpperCollar + 4 == Dlcr::kLength);

// All 23 types, in spec order.
inline constexpr std::string_view kTypes = "SRHYLVWKJhAFECXDUPQBINO";

// Payload length by type byte; 0 = not an ITCH 5.0 type. A 256-entry table is one indexed load, no branches.
inline constexpr std::array<uint8_t, 256> kSize = [] {
  std::array<uint8_t, 256> t{};
  auto set = [&t](char type, size_t len) { t[static_cast<uint8_t>(type)] = static_cast<uint8_t>(len); };
  set(SystemEvent::kType, SystemEvent::kLength);
  set(StockDirectory::kType, StockDirectory::kLength);
  set(StockTradingAction::kType, StockTradingAction::kLength);
  set(RegSho::kType, RegSho::kLength);
  set(MarketParticipantPosition::kType, MarketParticipantPosition::kLength);
  set(MwcbDeclineLevel::kType, MwcbDeclineLevel::kLength);
  set(MwcbStatus::kType, MwcbStatus::kLength);
  set(IpoQuotingPeriod::kType, IpoQuotingPeriod::kLength);
  set(LuldAuctionCollar::kType, LuldAuctionCollar::kLength);
  set(OperationalHalt::kType, OperationalHalt::kLength);
  set(AddOrder::kType, AddOrder::kLength);
  set(AddOrderMpid::kType, AddOrderMpid::kLength);
  set(OrderExecuted::kType, OrderExecuted::kLength);
  set(OrderExecutedPrice::kType, OrderExecutedPrice::kLength);
  set(OrderCancel::kType, OrderCancel::kLength);
  set(OrderDelete::kType, OrderDelete::kLength);
  set(OrderReplace::kType, OrderReplace::kLength);
  set(Trade::kType, Trade::kLength);
  set(CrossTrade::kType, CrossTrade::kLength);
  set(BrokenTrade::kType, BrokenTrade::kLength);
  set(Noii::kType, Noii::kLength);
  set(Rpii::kType, Rpii::kLength);
  set(Dlcr::kType, Dlcr::kLength);
  return t;
}();

inline size_t expected_length(char type) { return kSize[static_cast<uint8_t>(type)]; }

}  // namespace itch
