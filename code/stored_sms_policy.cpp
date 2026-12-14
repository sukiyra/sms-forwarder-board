#include "stored_sms_policy.h"

#include <stdio.h>
#include <string.h>

namespace storedsms {
namespace {

int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool isEvenHex(const char* text, size_t length) {
  if (!text || length == 0 || (length & 1U) != 0) return false;
  for (size_t i = 0; i < length; ++i) {
    if (hexNibble(text[i]) < 0) return false;
  }
  return true;
}

// Octet number `index` of a string already validated by isEvenHex().
uint8_t octetAt(const char* hex, size_t index) {
  return static_cast<uint8_t>((hexNibble(hex[2 * index]) << 4) |
                              hexNibble(hex[2 * index + 1]));
}

bool isBlank(char c) { return c == '\r' || c == ' ' || c == '\t'; }

// Parses decimal digits starting at `pos` (leading blanks allowed). Returns -1
// when no digit is present or the value is implausibly large.
int parseNumber(const char* data, size_t pos, size_t end) {
  while (pos < end && isBlank(data[pos])) ++pos;
  int value = -1;
  while (pos < end && data[pos] >= '0' && data[pos] <= '9') {
    value = (value < 0 ? 0 : value) * 10 + (data[pos] - '0');
    if (value > 9999) return -1;
    ++pos;
  }
  return value;
}

void appendChar(char* out, size_t outSize, size_t& written, char c) {
  if (written + 1 < outSize) {
    out[written++] = c;
    out[written] = '\0';
  }
}

bool tonDecodableByPdulib(uint8_t toa) {
  // decodeAddress() only advances correctly for EXT=1 and TON 0/1/2 (BCD) or
  // TON 5 (alphanumeric); any other TON returns 0 and misaligns later fields.
  if ((toa & 0x80) == 0) return false;
  const uint8_t ton = (toa >> 4) & 0x07;
  return ton <= 2 || ton == 5;
}

uint8_t septetAt(const char* hex, size_t firstOctet, size_t lastOctet, size_t index) {
  const size_t bit = index * 7U;
  const size_t octet = firstOctet + bit / 8U;
  const unsigned shift = static_cast<unsigned>(bit % 8U);
  unsigned value = octetAt(hex, octet) >> shift;
  if (shift > 1 && octet + 1 < lastOctet) value |= octetAt(hex, octet + 1) << (8U - shift);
  return static_cast<uint8_t>(value & 0x7FU);
}

// UTF-8 bytes pdulib's convert_7bit_to_unicode() emits for one GSM 7-bit
// septet: 1 for septets that map to ASCII, 2 for Latin-1/Greek and ESC.
unsigned pdulibUtf8Bytes(uint8_t septet) {
  if (septet == 0 || septet == 2 || septet == 10 || septet == 13 || septet == 17) return 1;
  if ((septet >= 32 && septet <= 35) || (septet >= 37 && septet <= 63) ||
      (septet >= 65 && septet <= 90) || (septet >= 97 && septet <= 122)) {
    return 1;
  }
  return 2;
}

char gsm7Printable(uint8_t septet) {
  if (septet == 0) return '@';
  if (septet == 2) return '$';
  if (septet == 17) return '_';
  if ((septet >= 32 && septet <= 35) || (septet >= 37 && septet <= 63) ||
      (septet >= 65 && septet <= 90) || (septet >= 97 && septet <= 122)) {
    return static_cast<char>(septet);
  }
  return '?';
}

}  // namespace

CmgrView parseCmgrResponse(const char* response, size_t length) {
  CmgrView view;
  if (!response) return view;
  bool header = false;
  size_t start = 0;
  while (start < length) {
    size_t end = start;
    while (end < length && response[end] != '\n') ++end;
    size_t s = start;
    size_t e = end;
    while (s < e && isBlank(response[s])) ++s;
    while (e > s && isBlank(response[e - 1])) --e;
    if (!header) {
      if (e - s >= 6 && memcmp(response + s, "+CMGR:", 6) == 0) {
        header = true;
        view.stat = parseNumber(response, s + 6, e);
        size_t comma = e;
        while (comma > s + 6 && response[comma - 1] != ',') --comma;
        if (comma > s + 6) view.length = parseNumber(response, comma, e);
        // Provisional: a header followed directly by OK carries no PDU.
        view.shape = view.length > 0 ? CmgrShape::BadPduLine : CmgrShape::EmptyRecord;
      }
    } else if (e > s) {
      if (e - s == 2 && memcmp(response + s, "OK", 2) == 0) return view;
      // The PDU must be the first non-empty line after the header. Anything
      // else (an interleaved URC, text-mode data, an odd-length line) is never
      // scanned past, so a +CMT payload can not be taken for the stored one.
      if (!isEvenHex(response + s, e - s)) {
        view.shape = CmgrShape::BadPduLine;
        return view;
      }
      view.pdu = response + s;
      view.pduHexLength = e - s;
      if (view.length >= 0) {
        const size_t octets = view.pduHexLength / 2;
        const size_t withSca = static_cast<size_t>(view.length) + 1U + octetAt(view.pdu, 0);
        // 27.005 counts TPDU octets only; tolerate firmware that counts the SCA.
        if (octets != withSca && octets != static_cast<size_t>(view.length)) {
          view.shape = CmgrShape::LengthMismatch;
          return view;
        }
      }
      view.shape = CmgrShape::Pdu;
      return view;
    }
    start = end + 1;
  }
  return view;
}

Alphabet alphabetFor(uint8_t dcs, bool* compressed) {
  bool packed = false;
  Alphabet alphabet = Alphabet::Gsm7;
  switch (dcs >> 4) {
    case 0x0: case 0x1: case 0x2: case 0x3:  // general data coding
    case 0x4: case 0x5: case 0x6: case 0x7:  // automatic deletion group
      packed = (dcs & 0x20) != 0;
      switch ((dcs >> 2) & 0x03) {
        case 1: alphabet = Alphabet::Data8; break;
        case 2: alphabet = Alphabet::Ucs2; break;
        default: alphabet = Alphabet::Gsm7; break;  // 11 reserved -> GSM 7-bit
      }
      break;
    case 0xE:  // message waiting indication, store message, UCS2
      alphabet = Alphabet::Ucs2;
      break;
    case 0xF:  // data coding / message class
      alphabet = (dcs & 0x04) ? Alphabet::Data8 : Alphabet::Gsm7;
      break;
    default:  // 1000..1011 reserved, 1100/1101 MWI with GSM 7-bit
      alphabet = Alphabet::Gsm7;
      break;
  }
  if (compressed) *compressed = packed;
  return alphabet;
}

TpduView inspectPdu(const char* hex, size_t hexLength) {
  TpduView t;
  if (!isEvenHex(hex, hexLength)) return t;
  const size_t total = hexLength / 2;
  t.scaOctets = octetAt(hex, 0);
  const size_t first = 1U + t.scaOctets;
  if (first >= total) return t;
  if (t.scaOctets > 0) t.scaToa = octetAt(hex, 1);
  t.firstOctet = octetAt(hex, first);
  t.udhi = (t.firstOctet & 0x40) != 0;
  t.tpduHexOffset = 2U * first;
  t.tpduOctets = total - first;
  switch (t.firstOctet & 0x03) {
    case 0x01: t.kind = TpduKind::Submit; return t;
    case 0x02: t.kind = TpduKind::ReportOrCommand; return t;
    case 0x03: t.kind = TpduKind::Reserved; return t;
    default: break;
  }

  size_t q = first + 1U;  // TP-OA length octet
  if (q + 2U > total) return t;
  t.oaHexOffset = 2U * q;
  t.oaDigits = octetAt(hex, q);
  t.oaToa = octetAt(hex, q + 1U);
  q += 2U + (t.oaDigits + 1U) / 2U;  // TP-PID
  if (q + 10U > total) return t;     // PID, DCS, SCTS(7), UDL
  t.pid = octetAt(hex, q);
  t.dcs = octetAt(hex, q + 1U);
  t.dcsHexOffset = 2U * (q + 1U);
  t.sctsHexOffset = 2U * (q + 2U);
  t.udl = octetAt(hex, q + 9U);
  const size_t ud = q + 10U;

  if (((t.oaToa >> 4) & 0x07) == 5) {
    const size_t digits = t.oaHexOffset / 2U + 2U;
    const size_t octets = (t.oaDigits + 1U) / 2U;
    unsigned bytes = 0;
    for (size_t i = 0; i < (t.oaDigits * 4U) / 7U; ++i) {
      bytes += pdulibUtf8Bytes(septetAt(hex, digits, digits + octets, i));
    }
    t.oaFitsPdulib = bytes <= 20U;  // addressBuff[21] including the terminator
  }

  bool compressed = false;
  const Alphabet alphabet = alphabetFor(t.dcs, &compressed);
  const size_t udOctets = (alphabet == Alphabet::Gsm7 && !compressed)
                              ? (t.udl * 7U + 7U) / 8U
                              : t.udl;
  t.udOverrun = ud + udOctets > total;
  if (t.udhi) {
    if (t.udl == 0 || ud + 1U > total) {
      t.udOverrun = true;
    } else {
      t.udhl = octetAt(hex, ud);
      if (ud + 1U + t.udhl > total) {
        t.udOverrun = true;
      } else if (t.udhl >= 2) {
        t.firstIei = octetAt(hex, ud + 1U);
        t.firstIeiLength = octetAt(hex, ud + 2U);
        if (t.udhl == 5 && ud + 6U < total) t.concatFirstSeptet = octetAt(hex, ud + 6U) >> 1;
      }
    }
  }
  t.kind = TpduKind::Deliver;
  return t;
}

uint8_t pdulibDcs(const TpduView& tpdu) {
  return alphabetFor(tpdu.dcs, nullptr) == Alphabet::Ucs2 ? 0x08 : 0x00;
}

bool pdulibSafe(const TpduView& t) {
  if (t.kind != TpduKind::Deliver || t.udOverrun) return false;
  // decodePDU() always skips 4 characters after the SCA; with "00" the TPDU
  // starts at character 2 and every later field is read one octet late.
  if (t.scaOctets == 0) return false;
  if (t.scaOctets >= 2 &&
      (!tonDecodableByPdulib(t.scaToa) || (t.scaOctets - 1U) * 2U > 20U)) {
    return false;
  }
  // addressBuff is 21 bytes and BCDtoString()/alphanumeric decoding are unbounded.
  if (!tonDecodableByPdulib(t.oaToa) || t.oaDigits > 20 || !t.oaFitsPdulib) return false;

  bool compressed = false;
  const Alphabet alphabet = alphabetFor(t.dcs, &compressed);
  if (compressed || alphabet == Alphabet::Data8) return false;

  const bool concat8 = t.udhi && t.udhl == 5 && t.firstIei == 0x00 && t.firstIeiLength == 3;
  const bool concat16 = t.udhi && t.udhl == 6 && t.firstIei == 0x08 && t.firstIeiLength == 4;
  // Any other UDH makes decodePDU() return false (UDHL 5/6) or skip the
  // header by udhl+1 characters instead of octets (all other lengths).
  if (t.udhi && !concat8 && !concat16) return false;

  if (alphabet == Alphabet::Ucs2) {
    // decodePDU() runs `while (dulength) { ...; dulength -= 2; }` over the text
    // octets: an odd or negative count never reaches 0 and reads past the PDU.
    const int text = static_cast<int>(t.udl) - (t.udhi ? static_cast<int>(t.udhl) + 1 : 0);
    if (text < 0 || (text & 1) != 0) return false;
  } else if (t.udhi) {
    // GSM 7-bit behind a concatenation header: decodePDU() passes udl-7
    // septets to a stack array of that size; with no text that is <= 0.
    if (t.udl < (concat16 ? 9 : 8)) return false;
  }
  return true;
}

bool pdulibDropsLeadingAt(const TpduView& t) {
  const bool concat8 = t.udhi && t.udhl == 5 && t.firstIei == 0x00 && t.firstIeiLength == 3;
  return t.kind == TpduKind::Deliver && concat8 && t.concatFirstSeptet == 0 &&
         alphabetFor(t.dcs, nullptr) == Alphabet::Gsm7;
}

void prepareForPdulib(const TpduView& t, char* hex, size_t hexLength) {
  static const char kHex[] = "0123456789ABCDEF";
  if (!hex || t.kind != TpduKind::Deliver) return;
  const uint8_t dcs = pdulibDcs(t);
  if (t.dcsHexOffset + 2U <= hexLength) {
    hex[t.dcsHexOffset] = kHex[dcs >> 4];
    hex[t.dcsHexOffset + 1U] = kHex[dcs & 0x0F];
  }
  const bool concat16 = t.udhi && t.udhl == 6 && t.firstIei == 0x08 && t.firstIeiLength == 4;
  const size_t udlOffset = t.sctsHexOffset + 14U;
  if (dcs == 0x00 && (concat16 || pdulibDropsLeadingAt(t)) && t.udl > 0 &&
      udlOffset + 2U <= hexLength) {
    const uint8_t udl = static_cast<uint8_t>(t.udl - 1U);
    hex[udlOffset] = kHex[udl >> 4];
    hex[udlOffset + 1U] = kHex[udl & 0x0F];
  }
}

Action classify(const CmgrView& cmgr, const TpduView& tpdu) {
  switch (cmgr.shape) {
    case CmgrShape::NoHeader:
    case CmgrShape::EmptyRecord:
      return Action::DropEmpty;
    case CmgrShape::BadPduLine:
    case CmgrShape::LengthMismatch:
      return Action::RetryMalformed;
    case CmgrShape::Pdu:
      break;
  }
  // 27.005 <stat>: 2 "STO UNSENT", 3 "STO SENT" (vendor values above 3 are
  // also stored MO variants). These are the user's own drafts/sent messages.
  if (cmgr.stat >= 2) return Action::SkipNotIncoming;
  switch (tpdu.kind) {
    case TpduKind::Truncated:
      return Action::RetryMalformed;
    case TpduKind::Submit:
    case TpduKind::ReportOrCommand:
    case TpduKind::Reserved:
      return Action::SkipNotIncoming;
    case TpduKind::Deliver:
      break;
  }
  // TP-PID 0x40, Short Message Type 0: must be acknowledged and discarded
  // without being shown; never forward it.
  if (tpdu.pid == 0x40) return Action::SkipNotIncoming;
  return pdulibSafe(tpdu) ? Action::Decode : Action::ForwardRaw;
}

size_t originatingAddress(const char* hex, size_t hexLength, const TpduView& t,
                          char* out, size_t outSize) {
  size_t written = 0;
  if (!out || outSize == 0) return 0;
  out[0] = '\0';
  if (t.kind != TpduKind::Deliver || !isEvenHex(hex, hexLength)) return 0;
  const size_t total = hexLength / 2;
  const size_t digits = t.oaHexOffset / 2U + 2U;
  const size_t octets = (t.oaDigits + 1U) / 2U;
  if (digits + octets > total) return 0;
  const uint8_t ton = (t.oaToa >> 4) & 0x07;
  if (ton == 5) {
    const size_t septets = (t.oaDigits * 4U) / 7U;
    for (size_t i = 0; i < septets; ++i) {
      appendChar(out, outSize, written, gsm7Printable(septetAt(hex, digits, digits + octets, i)));
    }
    return written;
  }
  static const char kBcd[] = "0123456789*#abc";
  if (ton == 1) appendChar(out, outSize, written, '+');
  for (size_t i = 0; i < t.oaDigits; ++i) {
    const uint8_t octet = octetAt(hex, digits + i / 2U);
    const uint8_t digit = (i & 1U) ? (octet >> 4) : (octet & 0x0F);
    if (digit > 0x0E) break;  // 0xF filler
    appendChar(out, outSize, written, kBcd[digit]);
  }
  return written;
}

size_t serviceCentreTimestamp(const char* hex, size_t hexLength, const TpduView& t,
                              char* out, size_t outSize) {
  size_t written = 0;
  if (!out || outSize == 0) return 0;
  out[0] = '\0';
  if (t.kind != TpduKind::Deliver || !isEvenHex(hex, hexLength) ||
      t.sctsHexOffset + 14U > hexLength) {
    return 0;
  }
  for (size_t i = 0; i < 7; ++i) {
    const uint8_t octet = octetAt(hex, t.sctsHexOffset / 2U + i);
    // Same digit order as pdulib getTimeStamp(): low nibble first.
    appendChar(out, outSize, written, static_cast<char>('0' + (octet & 0x0F)));
    appendChar(out, outSize, written, static_cast<char>('0' + (octet >> 4)));
  }
  return written;
}

size_t rawNotice(const char* hex, size_t hexLength, const TpduView& t,
                 char* out, size_t outSize) {
  if (!out || outSize == 0) return 0;
  out[0] = '\0';
  if (!hex) return 0;
  const bool simDownload = t.pid == 0x7F;
  const int n = snprintf(out, outSize,
                         "[无法解码的短信] 设备无法把这条短信转换为文字，已原样保存。%s\n"
                         "DCS=0x%02X PID=0x%02X UDHI=%u TPDU=%u字节\n"
                         "PDU=%.*s",
                         simDownload ? "（发往SIM卡的数据短信，通常是运营商OTA）" : "",
                         static_cast<unsigned>(t.dcs), static_cast<unsigned>(t.pid),
                         t.udhi ? 1U : 0U, static_cast<unsigned>(t.tpduOctets),
                         static_cast<int>(hexLength), hex);
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return static_cast<size_t>(n) < outSize ? static_cast<size_t>(n) : outSize - 1;
}

const char* shapeName(CmgrShape shape) {
  switch (shape) {
    case CmgrShape::NoHeader: return "无+CMGR";
    case CmgrShape::EmptyRecord: return "空记录";
    case CmgrShape::BadPduLine: return "PDU行无效";
    case CmgrShape::LengthMismatch: return "PDU长度不符";
    case CmgrShape::Pdu: return "PDU有效";
  }
  return "未知";
}

const char* kindName(TpduKind kind) {
  switch (kind) {
    case TpduKind::Deliver: return "SMS-DELIVER";
    case TpduKind::Submit: return "SMS-SUBMIT";
    case TpduKind::ReportOrCommand: return "STATUS-REPORT/COMMAND";
    case TpduKind::Reserved: return "保留类型";
    case TpduKind::Truncated: return "不完整";
  }
  return "未知";
}

const char* statName(int stat) {
  switch (stat) {
    case 0: return "未读来信";
    case 1: return "已读来信";
    case 2: return "未发送";
    case 3: return "已发送";
    default: return "未知";
  }
}

}  // namespace storedsms
