#ifndef STORED_SMS_POLICY_H
#define STORED_SMS_POLICY_H

#include <stddef.h>
#include <stdint.h>

// Pure (no Arduino) classification of a stored-SMS read (+CMGR, PDU mode) and
// of the TPDU it contains. It decides whether a stored record is an incoming
// SMS-DELIVER that pdulib 0.5.11 can decode, an incoming message that must be
// forwarded raw, or something that is not an incoming message at all.
namespace storedsms {

// Consecutive unusable reads of one index before it is parked for this boot.
constexpr uint8_t MAX_PARSE_FAILURES = 5;
// A +CMTI-announced index that still reads empty is dropped after this many reads.
constexpr uint8_t MAX_EMPTY_READS = 3;

enum class CmgrShape : uint8_t {
  NoHeader,        // final OK without any +CMGR line
  EmptyRecord,     // +CMGR: <stat>,,0 (or no PDU line and <length> absent/0)
  BadPduLine,      // first non-empty line after the header is not even-length hex
  LengthMismatch,  // hex octets disagree with <length> (+ SCA)
  Pdu              // usable PDU line
};

enum class TpduKind : uint8_t {
  Deliver,          // TP-MTI 00 received from the SC
  Submit,           // TP-MTI 01: draft/sent message stored by a phone
  ReportOrCommand,  // TP-MTI 10: SMS-STATUS-REPORT or SMS-COMMAND
  Reserved,         // TP-MTI 11
  Truncated         // too short for its own header fields
};

enum class Alphabet : uint8_t { Gsm7, Data8, Ucs2 };

enum class Action : uint8_t {
  DropEmpty,        // nothing stored at the index: forget it, never CMGD
  RetryMalformed,   // retry with a cap, then park for this boot
  SkipNotIncoming,  // not an incoming message: park, keep on SIM, never forward
  Decode,           // pdulib decodes it correctly (after DCS normalisation)
  ForwardRaw        // incoming DELIVER pdulib cannot decode: forward raw hex
};

struct CmgrView {
  CmgrShape shape = CmgrShape::NoHeader;
  int stat = -1;              // <stat>; -1 when absent
  int length = -1;            // <length> (TPDU octets, SCA excluded); -1 when absent
  const char* pdu = nullptr;  // points into the caller's buffer, not terminated
  size_t pduHexLength = 0;
};

struct TpduView {
  TpduKind kind = TpduKind::Truncated;
  uint8_t scaOctets = 0;  // value of the SCA length octet (0 = no SCA)
  uint8_t scaToa = 0;
  uint8_t firstOctet = 0;
  bool udhi = false;
  // The remaining fields are only filled for SMS-DELIVER.
  uint8_t oaDigits = 0;   // TP-OA length in semi-octets
  uint8_t oaToa = 0;
  uint8_t pid = 0;
  uint8_t dcs = 0;
  uint8_t udl = 0;
  uint8_t udhl = 0;
  uint8_t firstIei = 0xFF;
  uint8_t firstIeiLength = 0;
  // First text septet behind an 8-bit concatenation header (GSM 7-bit fill
  // octet >> 1); 0xFF when there is no such header or octet.
  uint8_t concatFirstSeptet = 0xFF;
  bool udOverrun = false;  // TP-UDL claims more data than the PDU carries
  bool oaFitsPdulib = true;  // decoded TP-OA fits pdulib's 21-byte addressBuff
  size_t tpduHexOffset = 0;
  size_t tpduOctets = 0;
  size_t oaHexOffset = 0;    // TP-OA length octet
  size_t dcsHexOffset = 0;
  size_t sctsHexOffset = 0;
};

CmgrView parseCmgrResponse(const char* response, size_t length);
TpduView inspectPdu(const char* hex, size_t hexLength);
Alphabet alphabetFor(uint8_t dcs, bool* compressed);
// True when pdulib 0.5.11 decodes the DELIVER correctly once its DCS octet has
// been replaced by pdulibDcs(). Mirrors decodePDU()/decodeAddress() limits.
bool pdulibSafe(const TpduView& tpdu);
uint8_t pdulibDcs(const TpduView& tpdu);  // 0x00 (GSM 7-bit) or 0x08 (UCS2)
// Rewrites a copy of the PDU hex in place so pdulib 0.5.11 decodes it exactly:
// the canonical DCS from pdulibDcs(), and one septet less TP-UDL for GSM 7-bit
// text behind a 16-bit concatenation header (pdulib skips 7 septets for the
// header, which is 8) or behind an 8-bit one whose text starts with '@' (see
// pdulibDropsLeadingAt). Only for records where pdulibSafe() is true.
void prepareForPdulib(const TpduView& tpdu, char* hex, size_t hexLength);
// GSM 7-bit text behind an 8-bit concatenation header that starts with '@'
// (septet 0): pdulib takes that septet for "none". After prepareForPdulib()
// it decodes the rest exactly and the caller puts the '@' back in front.
bool pdulibDropsLeadingAt(const TpduView& tpdu);
Action classify(const CmgrView& cmgr, const TpduView& tpdu);

// TP-OA as text: "+8613...", "10086" or GSM 7-bit alphanumeric; empty when
// unknown. Returns the number of bytes written (excluding the terminator).
size_t originatingAddress(const char* hex, size_t hexLength, const TpduView& tpdu,
                          char* out, size_t outSize);
// SCTS in pdulib's getTimeStamp() format (14 digits); empty when absent.
size_t serviceCentreTimestamp(const char* hex, size_t hexLength, const TpduView& tpdu,
                              char* out, size_t outSize);
// Human-readable fallback body. Always starts with '[' so it can never be
// mistaken for an administrator command ("SMS:..." / "RESET").
size_t rawNotice(const char* hex, size_t hexLength, const TpduView& tpdu,
                 char* out, size_t outSize);

const char* shapeName(CmgrShape shape);
const char* kindName(TpduKind kind);
const char* statName(int stat);

}  // namespace storedsms

#endif
