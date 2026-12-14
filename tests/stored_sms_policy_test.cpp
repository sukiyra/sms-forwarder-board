#include "stored_sms_policy.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

using namespace storedsms;

namespace {

// Synthetic, public numbers only: SMSC +8613800200500, sender +8613800138000.
const std::string SCA = "0891683108200305F0";
const std::string OA = "0D91683108108300F0";
const std::string TS = "12803190446023";

int hexByte(const std::string& hex, size_t octet) {
  return std::stoi(hex.substr(octet * 2, 2), nullptr, 16);
}

// Builds a +CMGR PDU-mode response exactly as ML307 prints it: "+CMGR: <stat>,,<len>".
std::string cmgr(int stat, const std::string& pdu) {
  const int tpduLength = static_cast<int>(pdu.size() / 2) - 1 - hexByte(pdu, 0);
  return "+CMGR: " + std::to_string(stat) + ",," + std::to_string(tpduLength) +
         "\r\n" + pdu + "\r\n\r\nOK\r\n";
}

CmgrView view(const std::string& response) {
  return parseCmgrResponse(response.c_str(), response.size());
}

TpduView tpdu(const std::string& pdu) { return inspectPdu(pdu.c_str(), pdu.size()); }

Action act(const std::string& response) {
  const CmgrView v = view(response);
  const TpduView t = v.shape == CmgrShape::Pdu ? inspectPdu(v.pdu, v.pduHexLength) : TpduView();
  return classify(v, t);
}

std::string deliver(const std::string& firstOctet, const std::string& pidDcs,
                    const std::string& udlUd, const std::string& oa = OA,
                    const std::string& sca = SCA) {
  return sca + firstOctet + oa + pidDcs + TS + udlUd;
}

}  // namespace

int main() {
  // --- +CMGR response shapes -------------------------------------------------
  {
    // OneMO ML307R communication example: "+CMGR: 1,,22" + PDU + OK.
    const std::string r =
        "+CMGR: 1,,22\r\n0881683108200305F0040D91683189737221F400001280319044602302331B\r\n\r\nOK\r\n";
    const CmgrView v = view(r);
    assert(v.shape == CmgrShape::Pdu && v.stat == 1 && v.length == 22);
    assert(v.pduHexLength == 62);
    assert(act(r) == Action::Decode);
  }
  assert(view("+CMGR: 0,,0\r\n\r\nOK\r\n").shape == CmgrShape::EmptyRecord);
  assert(act("+CMGR: 0,,0\r\n\r\nOK\r\n") == Action::DropEmpty);
  assert(view("\r\nOK\r\n").shape == CmgrShape::NoHeader);
  assert(act("\r\nOK\r\n") == Action::DropEmpty);
  // Header claims data but no PDU line follows.
  assert(view("+CMGR: 1,,22\r\n\r\nOK\r\n").shape == CmgrShape::BadPduLine);
  {
    const std::string pdu = deliver("04", "0000", "02331B");
    // Interleaved URC between header and PDU: never scan past it.
    const std::string urc = "+CMGR: 1,,22\r\n+CEREG: 1\r\n" + pdu + "\r\n\r\nOK\r\n";
    assert(view(urc).shape == CmgrShape::BadPduLine);
    assert(act(urc) == Action::RetryMalformed);
    // Odd-length / truncated line.
    const std::string odd = "+CMGR: 1,,22\r\n" + pdu.substr(0, pdu.size() - 1) + "\r\nOK\r\n";
    assert(view(odd).shape == CmgrShape::BadPduLine);
    // Even-length but shorter than <length>: wrapped or truncated PDU.
    const std::string cut = "+CMGR: 1,,22\r\n" + pdu.substr(0, pdu.size() - 4) + "\r\nOK\r\n";
    assert(view(cut).shape == CmgrShape::LengthMismatch);
    assert(act(cut) == Action::RetryMalformed);
    // Firmware that counts the SCA in <length> is tolerated.
    const std::string withSca = "+CMGR: 1,," + std::to_string(pdu.size() / 2) + "\r\n" + pdu +
                                "\r\n\r\nOK\r\n";
    assert(view(withSca).shape == CmgrShape::Pdu);
    // Text-mode body after a header is not hex.
    assert(view("+CMGR: \"REC READ\",\"10086\",,\"24/01/01,00:00:00+32\"\r\nhello\r\nOK\r\n").shape ==
           CmgrShape::BadPduLine);
    // Alpha field containing a comma: <length> is taken after the last comma.
    const std::string alpha = "+CMGR: 1,\"A,B\",22\r\n" + pdu + "\r\n\r\nOK\r\n";
    assert(view(alpha).length == 22 && view(alpha).shape == CmgrShape::Pdu);
  }
  // Lower-case hex is valid (pdulib upper-cases it).
  assert(act(cmgr(1, "0881683108200305f0040d91683189737221f400001280319044602302331b")) ==
         Action::Decode);

  // --- Not incoming messages: never forward, never delete --------------------
  const std::string submit = SCA + "112A0B813108108300F00008AA044F60597D";  // to 13800138000
  assert(tpdu(submit).kind == TpduKind::Submit);
  assert(act(cmgr(3, submit)) == Action::SkipNotIncoming);  // STO SENT
  assert(act(cmgr(2, submit)) == Action::SkipNotIncoming);  // STO UNSENT
  assert(act(cmgr(0, submit)) == Action::SkipNotIncoming);  // MTI wins over stat
  // pdulib returns false for this one (pseudo-DCS 0x04); still not incoming.
  assert(act(cmgr(3, SCA + "11000A810400214365870008AA044F60597D")) == Action::SkipNotIncoming);
  // Phone-saved draft without SCA.
  assert(act(cmgr(2, "0011000B813108108300F00008AA044F60597D")) == Action::SkipNotIncoming);
  const std::string report = SCA + "062A0B813108108300F0" + TS + "1280319044652300";
  assert(tpdu(report).kind == TpduKind::ReportOrCommand);
  assert(act(cmgr(1, report)) == Action::SkipNotIncoming);
  assert(act(cmgr(2, SCA + "020000012A0B813108108300F000")) == Action::SkipNotIncoming);
  assert(act(cmgr(1, SCA + "03" + OA + "0000" + TS + "00")) == Action::SkipNotIncoming);
  // A DELIVER marked as stored MO is still not treated as a new incoming SMS.
  assert(act(cmgr(3, deliver("04", "0000", "02331B"))) == Action::SkipNotIncoming);
  // Short Message Type 0 (silent SMS).
  assert(act(cmgr(1, deliver("04", "4000", "00"))) == Action::SkipNotIncoming);

  // --- Incoming DELIVERs pdulib decodes ---------------------------------------
  assert(act(cmgr(1, deliver("24", "0008", "044F60597D"))) == Action::Decode);  // UCS2
  assert(act(cmgr(0, deliver("04", "0012", "02331B"))) == Action::Decode);      // class 2 GSM7
  assert(act(cmgr(0, deliver("04", "00F2", "02331B"))) == Action::Decode);
  assert(act(cmgr(0, deliver("04", "001A", "044F60597D"))) == Action::Decode);  // class 2 UCS2
  assert(act(cmgr(0, deliver("44", "0000", "0A050003AB0201C8329BFD06"))) == Action::Decode);
  assert(act(cmgr(0, deliver("44", "0008", "0B060804ABCD02014F60597D"))) == Action::Decode);
  {
    // MWI (store) groups are routed to SIM storage by CNMI <mt>=2. pdulib's
    // alphabet mask is wrong for them; the DCS is rewritten before decoding.
    const TpduView gsm = tpdu(deliver("04", "00D8", "02331B"));
    assert(pdulibSafe(gsm) && pdulibDcs(gsm) == 0x00);
    const TpduView ucs = tpdu(deliver("04", "00E0", "044F60597D"));
    assert(pdulibSafe(ucs) && pdulibDcs(ucs) == 0x08);
    const TpduView reserved = tpdu(deliver("04", "000C", "02331B"));  // reserved -> GSM7
    assert(pdulibSafe(reserved) && pdulibDcs(reserved) == 0x00);
    assert(ucs.dcsHexOffset == SCA.size() + 2 + OA.size() + 2);
  }

  // --- Incoming DELIVERs pdulib cannot decode: forward raw --------------------
  assert(act(cmgr(1, deliver("04", "0004", "03010203"))) == Action::ForwardRaw);        // 8-bit
  assert(act(cmgr(0, deliver("04", "7FF6", "03010203"))) == Action::ForwardRaw);        // OTA
  assert(act(cmgr(0, deliver("44", "7F16", "06027000010203"))) == Action::ForwardRaw);  // OTA+UDH
  assert(act(cmgr(1, deliver("44", "0004", "0A0605040B8423F0010203"))) ==
         Action::ForwardRaw);  // WAP push / MMS notification
  assert(act(cmgr(1, deliver("04", "0020", "02331B"))) == Action::ForwardRaw);   // compressed
  assert(act(cmgr(1, deliver("44", "0000", "0803250101C8329B"))) == Action::ForwardRaw);  // lang shift
  assert(act(cmgr(1, deliver("44", "0000", "0A050A03000010C8329B"))) == Action::ForwardRaw);  // EMS
  assert(act(cmgr(1, deliver("04", "0000", "02331B", OA, "00"))) == Action::ForwardRaw);  // SCA 00
  assert(act(cmgr(1, deliver("04", "0000", "02331B", "05C10180F6"))) == Action::ForwardRaw);  // TON 4
  assert(act(cmgr(1, deliver("04", "0000", "02331B",
                             "1591" + std::string("21436587092143658709F1")))) ==
         Action::ForwardRaw);  // 21-digit sender would overflow addressBuff
  assert(act(cmgr(1, deliver("04", "0008", "204F60"))) == Action::ForwardRaw);  // UDL overrun
  // Truncated DELIVER header whose length is still self-consistent.
  assert(act(cmgr(1, SCA + "040D91")) == Action::RetryMalformed);

  // --- Lengths that send pdulib 0.5.11 out of bounds or into a loop -----------
  // UCS2 with an odd text length: decodePDU() never reaches dulength == 0.
  assert(act(cmgr(1, deliver("04", "0008", "034F6059"))) == Action::ForwardRaw);
  // UCS2 behind an 8-bit concatenation header leaving 1 text octet.
  assert(act(cmgr(1, deliver("44", "0008", "07050003AB02014F"))) == Action::ForwardRaw);
  // UCS2 header longer than UDL (negative text length).
  assert(act(cmgr(1, deliver("44", "0008", "06060804ABCD0201"))) == Action::ForwardRaw);
  // GSM 7-bit behind a concatenation header without text: stack array of size <= 0.
  assert(act(cmgr(1, deliver("44", "0000", "06050003AB0201"))) == Action::ForwardRaw);
  assert(act(cmgr(1, deliver("44", "0000", "07050003AB020100"))) == Action::ForwardRaw);
  assert(act(cmgr(1, deliver("44", "0000", "08060804ABCD020100"))) == Action::ForwardRaw);
  // 8-bit concatenation header whose text starts with '@' (septet 0): pdulib
  // takes it for "no first septet". With UDL shortened by one it decodes the
  // rest exactly, and the caller puts the '@' back.
  {
    std::string pdu = deliver("44", "0000", "09050003AB02010041");  // "@A"
    const TpduView at = tpdu(pdu);
    assert(at.concatFirstSeptet == 0 && pdulibSafe(at) && pdulibDropsLeadingAt(at));
    assert(act(cmgr(1, pdu)) == Action::Decode);
    prepareForPdulib(at, &pdu[0], pdu.size());
    assert(pdu.substr(at.sctsHexOffset + 14, 2) == "08");  // pdulib then unpacks just "A"
    const TpduView hello = tpdu(deliver("44", "0000", "0A050003AB0201C8329BFD06"));
    assert(hello.concatFirstSeptet == 0x64 && pdulibSafe(hello) && !pdulibDropsLeadingAt(hello));
    std::string unchanged = deliver("44", "0000", "0A050003AB0201C8329BFD06");
    prepareForPdulib(hello, &unchanged[0], unchanged.size());
    assert(unchanged.substr(hello.sctsHexOffset + 14, 2) == "0A");
    // UCS2 behind an 8-bit header is never touched by the '@' rule.
    assert(!pdulibDropsLeadingAt(tpdu(deliver("44", "0008", "08050003AB0201004F"))));
  }
  // GSM 7-bit behind a 16-bit concatenation header: decodable, with UDL corrected.
  {
    std::string pdu = deliver("44", "0000", "0D060804ABCD0201C8329BFD06");  // "Hello"
    const TpduView t = tpdu(pdu);
    assert(act(cmgr(1, pdu)) == Action::Decode);
    const size_t udl = t.sctsHexOffset + 14;
    assert(pdu.substr(udl, 2) == "0D");
    prepareForPdulib(t, &pdu[0], pdu.size());
    assert(pdu.substr(udl, 2) == "0C");          // 13 - 1: pdulib then unpacks 5 septets
    assert(pdu.substr(t.dcsHexOffset, 2) == "00");
  }
  {
    // The DCS rewrite for message-waiting groups; UCS2 concat16 keeps its UDL.
    std::string mwi = deliver("04", "00D8", "02331B");
    const TpduView m = tpdu(mwi);
    prepareForPdulib(m, &mwi[0], mwi.size());
    assert(mwi.substr(m.dcsHexOffset, 2) == "00");
    std::string ucs = deliver("44", "0008", "0B060804ABCD02014F60597D");
    const TpduView u = tpdu(ucs);
    prepareForPdulib(u, &ucs[0], ucs.size());
    assert(ucs.substr(u.sctsHexOffset + 14, 2) == "0B" && ucs.substr(u.dcsHexOffset, 2) == "08");
  }

  // --- Helpers used to build the fallback notification ------------------------
  {
    const std::string pdu = deliver("04", "7FF6", "03010203");
    const TpduView t = tpdu(pdu);
    char sender[33];
    assert(originatingAddress(pdu.c_str(), pdu.size(), t, sender, sizeof(sender)) == 14);
    assert(std::strcmp(sender, "+8613800138000") == 0);
    char scts[15];
    assert(serviceCentreTimestamp(pdu.c_str(), pdu.size(), t, scts, sizeof(scts)) == 14);
    assert(std::strcmp(scts, "21081309440632") == 0);  // pdulib getTimeStamp() order
    char body[640];
    const size_t n = rawNotice(pdu.c_str(), pdu.size(), t, body, sizeof(body));
    assert(n > 0 && n < sizeof(body));
    assert(body[0] == '[');  // can never match "SMS:" / "RESET" admin commands
    assert(std::strstr(body, pdu.c_str()) != nullptr);
    assert(std::strstr(body, "DCS=0xF6 PID=0x7F") != nullptr);
    // Worst case: 175-octet record still fits the 640-byte inbox body.
    const std::string big = deliver("04", "0004", "8C" + std::string(280, 'A'));
    assert(rawNotice(big.c_str(), big.size(), tpdu(big), body, sizeof(body)) < sizeof(body) - 1);
  }
  {
    const std::string pdu = deliver("04", "0000", "02331B", "05A10180F6");  // 10086 national
    char sender[33];
    originatingAddress(pdu.c_str(), pdu.size(), tpdu(pdu), sender, sizeof(sender));
    assert(std::strcmp(sender, "10086") == 0);
  }
  {
    // Alphanumeric "Design@Home" (TS 23.040 example encoding).
    const std::string pdu = deliver("04", "0000", "02331B", "14D0C4F23C7D760390EF7619");
    const TpduView t = tpdu(pdu);
    char sender[33];
    originatingAddress(pdu.c_str(), pdu.size(), t, sender, sizeof(sender));
    assert(std::strcmp(sender, "Design@Home") == 0);
    assert(t.oaFitsPdulib && pdulibSafe(t));
  }

  std::cout << "Stored SMS policy tests passed\n";
  return 0;
}
