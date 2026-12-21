#pragma once
// Bluetooth Low Energy advertising receiver (LE 1M PHY). Pure C++, no Qt or libhackrf, so it can be
// unit-tested (tests/ble_test.cpp).
//
//   int8 I/Q at 8 MS/s -> mix the channel to 0 Hz -> FIR /2 (4 MS/s, keeps +-600 kHz) ->
//   FM discriminator -> sum 4 samples per bit -> search each of the 4 sample phases for the
//   preamble + advertising access address -> slice the PDU bits -> de-whiten -> check CRC-24
//
// Advertisers repeat each advertisement on channels 37, 38 and 39 in turn, so listening on any one
// of them sees every advertising device nearby.

#include "demod.h"  // FirDecimator, lowpassTaps

#include <array>
#include <bitset>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ble {

constexpr uint32_t kAdvAccessAddress = 0x8E89BED6;
constexpr uint32_t kAdvCrcInit = 0x555555;

// Centre frequency of an LE channel index (37-39 advertising, 0-36 data).
inline double channelHz(int ch)
{
    if (ch == 37) return 2402e6;
    if (ch == 38) return 2426e6;
    if (ch == 39) return 2480e6;
    return ch <= 10 ? 2404e6 + ch * 2e6 : 2428e6 + (ch - 11) * 2e6;
}

// Data whitening: LFSR x^7 + x^4 + 1 seeded with the channel index (Core spec Vol 6 Part B 3.2).
// The register is held bit-reversed: bit 6 is LFSR position 0, bit 0 is position 6 (the output).
class Whitener {
public:
    explicit Whitener(int channel) : s_(uint8_t((channel & 0x3F) | 0x40)) {}
    int next()
    {
        const int out = s_ & 1;
        s_ >>= 1;
        if (out) s_ ^= 0x44;  // feeds position 0 and position 4
        return out;
    }

private:
    uint8_t s_;
};

// CRC-24, polynomial x^24 + x^10 + x^9 + x^6 + x^4 + x^3 + x + 1, over bytes sent LSB first.
// Returned in on-air order: the low byte is the first CRC byte transmitted.
inline uint32_t crc24(const uint8_t* data, size_t n, uint32_t init = kAdvCrcInit)
{
    uint32_t state = 0;  // bit-reversed register: bit 23 is LFSR position 0
    for (int i = 0; i < 24; ++i)
        if ((init >> i) & 1u) state |= 1u << (23 - i);
    for (size_t i = 0; i < n; ++i) {
        for (int b = 0; b < 8; ++b) {
            const uint32_t in = (state ^ (uint32_t(data[i]) >> b)) & 1u;
            state >>= 1;
            if (in) state ^= 0xDA6000;  // position 0 plus taps 1, 3, 4, 6, 9, 10
        }
    }
    return state;
}

struct Packet {
    int channel = 37;
    std::vector<uint8_t> pdu;  // 2-byte header + payload, de-whitened, CRC removed
    float rssiDb = -120.0f;    // channel power during the packet, dBFS (uncalibrated)
    float freqOffsetHz = 0;    // transmitter's carrier error relative to the HackRF

    int type() const { return pdu.empty() ? -1 : pdu[0] & 0x0F; }
    bool txRandom() const { return !pdu.empty() && (pdu[0] & 0x40); }
    bool rxRandom() const { return !pdu.empty() && (pdu[0] & 0x80); }
    const uint8_t* payload() const { return pdu.data() + 2; }
    size_t payloadSize() const { return pdu.size() >= 2 ? pdu.size() - 2 : 0; }
};

inline const char* pduTypeName(int type)
{
    static const char* const names[] = {"ADV_IND",  "ADV_DIRECT_IND", "ADV_NONCONN_IND", "SCAN_REQ",
                                        "SCAN_RSP", "CONNECT_IND",    "ADV_SCAN_IND",    "ADV_EXT_IND"};
    return type >= 0 && type < 8 ? names[type] : "RESERVED";
}

using Address = std::array<uint8_t, 6>;  // as sent: least significant byte first

inline std::string addressString(const Address& a)
{
    char s[18];
    std::snprintf(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
    return s;
}

// What an advertising packet says about its sender.
struct AdvInfo {
    bool hasAddress = false;
    Address address{};          // the transmitter (AdvA, or ScanA / InitA for requests)
    bool randomAddress = false;
    bool hasTarget = false;
    Address target{};           // who a directed advert, scan request or connection is aimed at
    std::string name;
    int companyId = -1;
    std::vector<uint8_t> manufacturerData;  // after the company ID
    std::vector<uint16_t> services16;       // 16-bit service UUIDs and service data UUIDs
    int txPower = INT_MIN;
    int flags = -1;
};

inline void parseAdData(const uint8_t* p, size_t n, AdvInfo& info)
{
    size_t i = 0;
    while (i < n) {
        const size_t len = p[i];
        if (len == 0 || i + 1 + len > n) break;
        const uint8_t type = p[i + 1];
        const uint8_t* v = p + i + 2;
        const size_t vn = len - 1;
        switch (type) {
        case 0x01: if (vn >= 1) info.flags = v[0]; break;
        case 0x02: case 0x03:  // incomplete / complete list of 16-bit service UUIDs
            for (size_t k = 0; k + 1 < vn; k += 2) info.services16.push_back(uint16_t(v[k] | v[k + 1] << 8));
            break;
        case 0x08: case 0x09:  // shortened / complete local name
            if (info.name.empty() || type == 0x09) info.name.assign(reinterpret_cast<const char*>(v), vn);
            break;
        case 0x0A: if (vn >= 1) info.txPower = int8_t(v[0]); break;
        case 0x16:  // service data, 16-bit UUID
            if (vn >= 2) info.services16.push_back(uint16_t(v[0] | v[1] << 8));
            break;
        case 0xFF:
            if (vn >= 2) {
                info.companyId = v[0] | v[1] << 8;
                info.manufacturerData.assign(v + 2, v + vn);
            }
            break;
        default: break;
        }
        i += 1 + len;
    }
}

inline AdvInfo parse(const Packet& pkt)
{
    AdvInfo info;
    const uint8_t* p = pkt.payload();
    const size_t n = pkt.payloadSize();
    auto addr = [&](size_t at, Address& out) {
        for (int k = 0; k < 6; ++k) out[size_t(k)] = p[at + size_t(k)];
    };
    switch (pkt.type()) {
    case 0: case 2: case 4: case 6:  // AdvA + advertising data
        if (n >= 6) {
            info.hasAddress = true;
            addr(0, info.address);
            info.randomAddress = pkt.txRandom();
            parseAdData(p + 6, n - 6, info);
        }
        break;
    case 1:  // ADV_DIRECT_IND: AdvA + TargetA
    case 3:  // SCAN_REQ: ScanA + AdvA
    case 5:  // CONNECT_IND: InitA + AdvA + link parameters
        if (n >= 12) {
            info.hasAddress = info.hasTarget = true;
            addr(0, info.address);
            addr(6, info.target);
            info.randomAddress = pkt.txRandom();
        }
        break;
    case 7:  // ADV_EXT_IND: common extended header; AdvA is usually on the secondary channel instead
        if (n >= 2 && (p[0] & 0x3F) >= 1) {
            const size_t hdrEnd = 1 + (p[0] & 0x3F);
            const uint8_t fl = p[1];
            size_t at = 2;
            if ((fl & 0x01) && at + 6 <= hdrEnd && hdrEnd <= n) {
                info.hasAddress = true;
                addr(at, info.address);
                info.randomAddress = pkt.txRandom();
                at += 6;
            }
            if ((fl & 0x02) && at + 6 <= hdrEnd && hdrEnd <= n) {
                info.hasTarget = true;
                addr(at, info.target);
            }
        }
        break;
    default: break;
    }
    return info;
}

inline const char* companyName(int id)
{
    switch (id) {
    case 0x0001: return "Nokia";
    case 0x0002: return "Intel";
    case 0x0006: return "Microsoft";
    case 0x000D: return "Texas Instruments";
    case 0x000F: return "Broadcom";
    case 0x0030: return "STMicroelectronics";
    case 0x004C: return "Apple";
    case 0x0059: return "Nordic Semiconductor";
    case 0x0075: return "Samsung";
    case 0x0087: return "Garmin";
    case 0x00E0: return "Google";
    case 0x0171: return "Amazon";
    case 0x02E5: return "Espressif";
    case 0x038F: return "Xiaomi";
    case 0x0499: return "Ruuvi";
    default: return nullptr;
    }
}

inline const char* serviceName(uint16_t uuid)
{
    switch (uuid) {
    case 0x180D: return "Heart Rate";
    case 0x180F: return "Battery";
    case 0x1812: return "HID (keyboard/mouse)";
    case 0x181A: return "Environmental sensor";
    case 0xFD5A: return "Samsung SmartTag";
    case 0xFD6F: return "Exposure Notification";
    case 0xFE2C: return "Google Fast Pair";
    case 0xFEAA: return "Eddystone beacon";
    case 0xFEEC: case 0xFEED: return "Tile tracker";
    default: return nullptr;
    }
}

// Short human description, e.g. "Apple · Find My" or "Google Fast Pair".
inline std::string describe(const AdvInfo& info)
{
    std::string s;
    auto add = [&](const std::string& part) {
        if (part.empty()) return;
        if (!s.empty()) s += " · ";
        s += part;
    };
    if (info.companyId >= 0) {
        const char* c = companyName(info.companyId);
        char buf[16];
        std::snprintf(buf, sizeof buf, "0x%04X", info.companyId);
        add(c ? c : buf);
        const auto& m = info.manufacturerData;
        if (info.companyId == 0x004C && !m.empty()) {
            switch (m[0]) {
            case 0x02: add("iBeacon"); break;
            case 0x05: add("AirDrop"); break;
            case 0x07: add("AirPods / Beats"); break;
            case 0x09: add("AirPlay target"); break;
            case 0x0C: add("Handoff"); break;
            case 0x0F: add("Nearby Action"); break;
            case 0x10: add("Nearby Info"); break;
            case 0x12: add("Find My"); break;
            default: break;
            }
        } else if (info.companyId == 0x0006 && !m.empty() && m[0] == 0x03) {
            add("Swift Pair");
        }
    }
    for (uint16_t u : info.services16)
        if (const char* n = serviceName(u)) {
            if (s.find(n) == std::string::npos) add(n);
        }
    return s;
}

// Finds and decodes advertising packets in a continuous I/Q stream.
class Decoder {
public:
    static constexpr double kInputRate = 8e6;
    static constexpr double kRate = 4e6;  // after decimation
    static constexpr int kSps = 4;        // samples per bit at 1 Mbit/s

    Decoder() : taps_(dsp::lowpassTaps(kInputRate, 600e3, 1.4e6)) { reset(); }

    // Clears all stream state (call when retuning).
    void reset()
    {
        decI_.setup(taps_, 2);
        decQ_.setup(taps_, 2);
        d_.assign(kHist, 0.0f);
        p_.assign(kHist, 0.0f);
        scan_ = kHist;
        run_ = 0;
        sr_.fill(0);
        prevI_ = prevQ_ = 0;
    }

    void setChannel(int ch) { channel_ = ch; }  // advertising channel index, for de-whitening
    int channel() const { return channel_; }

    // Frequency of the BLE channel relative to the radio's tuning.
    void setOffset(double hz)
    {
        const double w = -2.0 * dsp::kPi * hz / kInputRate;
        stepRe_ = std::cos(w);
        stepIm_ = std::sin(w);
    }

    uint64_t syncCount() const { return syncs_; }      // access-address matches
    uint64_t crcErrors() const { return crcErrors_; }  // matches that failed the CRC

    // iq: interleaved int8 I/Q at 8 MS/s. Appends decoded packets to `out`.
    void process(const int8_t* iq, size_t n, std::vector<Packet>& out)
    {
        if (n == 0) return;
        mixI_.resize(n);
        mixQ_.resize(n);
        float* mi = mixI_.data();
        float* mq = mixQ_.data();
        double pr = phRe_, pi = phIm_;
        const double sr = stepRe_, si = stepIm_;
        for (size_t k = 0; k < n; ++k) {
            const float x = iq[2 * k] * (1.0f / 128.0f), y = iq[2 * k + 1] * (1.0f / 128.0f);
            mi[k] = float(x * pr - y * pi);
            mq[k] = float(x * pi + y * pr);
            const double t = pr * sr - pi * si;
            pi = pr * si + pi * sr;
            pr = t;
        }
        const double mag = std::sqrt(pr * pr + pi * pi);
        phRe_ = pr / mag;
        phIm_ = pi / mag;

        bI_.resize(decI_.maxOutput(n));
        bQ_.resize(decQ_.maxOutput(n));
        const size_t nc = decI_.process(mi, n, bI_.data());
        decQ_.process(mq, n, bQ_.data());

        // FM discriminator (phase change per sample) and instantaneous power.
        const size_t base = d_.size();
        d_.resize(base + nc);
        p_.resize(base + nc);
        float* d = d_.data() + base;
        float* pw = p_.data() + base;
        const float* ci = bI_.data();
        const float* cq = bQ_.data();
        float ppi = prevI_, ppq = prevQ_;
        for (size_t k = 0; k < nc; ++k) {
            const float re = ci[k] * ppi + cq[k] * ppq;
            const float im = cq[k] * ppi - ci[k] * ppq;
            d[k] = std::atan2(im, re);
            pw[k] = ci[k] * ci[k] + cq[k] * cq[k];
            ppi = ci[k];
            ppq = cq[k];
        }
        prevI_ = ppi;
        prevQ_ = ppq;

        scan(out);
    }

private:
    static constexpr size_t kSyncBits = 40;  // 8-bit preamble + 32-bit access address
    static constexpr size_t kHist = kSyncBits * kSps;
    static constexpr size_t kMaxPacketSamples = (2 + 255 + 3) * 8 * kSps + 8;
    // Preamble 0x55 then the access address, both sent LSB first; bit i = i-th bit on air.
    static constexpr uint64_t kSyncWord = 0x55ull | (uint64_t(kAdvAccessAddress) << 8);

    static int bitcount(uint64_t x) { return int(std::bitset<64>(x).count()); }

    void scan(std::vector<Packet>& out)
    {
        const float* d = d_.data();
        size_t k = scan_;
        const size_t end = d_.size() > kMaxPacketSamples ? d_.size() - kMaxPacketSamples : 0;
        double run = run_;  // sum of d over the 160 samples ending at k-1
        for (; k < end; ++k) {
            run += double(d[k]) - double(d[k - kHist]);
            // One bit = the phase change summed over 4 samples; the threshold is the mean over the
            // last 40 bits, which removes the transmitter's carrier offset.
            const float s4 = d[k] + d[k - 1] + d[k - 2] + d[k - 3];
            const float thr = float(run * (double(kSps) / double(kHist)));
            uint64_t& r = sr_[k & 3];
            r = (r >> 1) | (uint64_t(s4 > thr) << 39);
            // Loose first pass: the running threshold lags at the start of a packet (it still
            // reflects the noise before it), so early bits can be wrong. Candidates are re-checked
            // against a threshold measured on the access address itself.
            if (bitcount((r ^ kSyncWord) >> 8) <= 6) {
                size_t at = k;
                float dc = 0;
                if (!verifySync(at, dc))
                    continue;
                ++syncs_;
                size_t endSample = 0;
                if (decodeAt(at, dc, endSample, out)) {
                    k = endSample - 1;  // resume after the packet
                    run = 0;
                    for (size_t i = k + 1 - kHist; i <= k; ++i) run += d[i];
                    sr_.fill(0);
                }
            }
        }
        // Keep the 160 samples before k (needed by the running sum) and everything after.
        const size_t drop = k - kHist;
        d_.erase(d_.begin(), d_.begin() + std::ptrdiff_t(drop));
        p_.erase(p_.begin(), p_.begin() + std::ptrdiff_t(drop));
        scan_ = kHist;
        // Recompute the running sum now and then so rounding can't accumulate.
        run = 0;
        for (size_t i = 0; i < kHist; ++i) run += d_[i];
        run_ = run;
    }

    // Re-slices the access address ending at sample k (and the next three sample phases) with a
    // threshold halfway between its mean 1 and mean 0 levels, which is unbiased by the address's
    // uneven mix of ones and zeros. Picks the phase with the widest eye. On success, k is that
    // phase and dc is the carrier offset in radians per sample.
    bool verifySync(size_t& k, float& dc) const
    {
        const float* d = d_.data();
        float bestEye = 0;
        bool found = false;
        for (size_t c = k; c < k + size_t(kSps); ++c) {
            float s[kSyncBits];
            double sum1 = 0, sum0 = 0;
            int n1 = 0, n0 = 0;
            for (size_t i = 0; i < kSyncBits; ++i) {
                const size_t idx = c - size_t(kSps) * (kSyncBits - 1 - i);
                s[i] = d[idx] + d[idx - 1] + d[idx - 2] + d[idx - 3];
                if (i < 8) continue;  // the preamble overlaps the transmitter's start-up
                if ((kSyncWord >> i) & 1) { sum1 += s[i]; ++n1; } else { sum0 += s[i]; ++n0; }
            }
            const float m1 = float(sum1 / n1), m0 = float(sum0 / n0);
            const float eye = m1 - m0;
            if (eye <= 0) continue;
            const float thr = 0.5f * (m1 + m0);
            int errors = 0;
            for (size_t i = 8; i < kSyncBits; ++i)
                errors += int(s[i] > thr) != int((kSyncWord >> i) & 1);
            if (errors <= 1 && eye > bestEye) {
                bestEye = eye;
                found = true;
                k = c;
                dc = thr / float(kSps);
            }
        }
        return found;
    }

    // k: sample index of the last access-address bit. dc: carrier offset in radians/sample.
    bool decodeAt(size_t k, float dc, size_t& endSample, std::vector<Packet>& out)
    {
        const float* d = d_.data();
        const float thr = dc * float(kSps);
        auto bitAt = [&](size_t j) {  // j-th bit after the access address
            const size_t i = k + size_t(kSps) * (j + 1);
            return (d[i] + d[i - 1] + d[i - 2] + d[i - 3]) > thr ? 1 : 0;
        };
        Whitener w(channel_);
        size_t j = 0;
        auto readByte = [&] {
            int v = 0;
            for (int b = 0; b < 8; ++b) v |= (bitAt(j++) ^ w.next()) << b;
            return uint8_t(v);
        };
        Packet pkt;
        pkt.channel = channel_;
        pkt.pdu.reserve(40);
        pkt.pdu.push_back(readByte());
        pkt.pdu.push_back(readByte());
        const size_t len = pkt.pdu[1];
        for (size_t i = 0; i < len + 3; ++i) pkt.pdu.push_back(readByte());
        const uint32_t crc = crc24(pkt.pdu.data(), 2 + len);
        const uint8_t* rx = pkt.pdu.data() + 2 + len;
        if (rx[0] != (crc & 0xFF) || rx[1] != ((crc >> 8) & 0xFF) || rx[2] != ((crc >> 16) & 0xFF)) {
            ++crcErrors_;
            return false;
        }
        pkt.pdu.resize(2 + len);
        endSample = k + size_t(kSps) * j;

        double p = 0;
        const size_t from = k + 1 - kHist;
        for (size_t i = from; i <= endSample; ++i) p += p_[i];
        pkt.rssiDb = float(10.0 * std::log10(p / double(endSample - from + 1) + 1e-20));
        pkt.freqOffsetHz = float(dc * kRate / (2.0 * dsp::kPi));
        out.push_back(std::move(pkt));
        return true;
    }

    std::vector<float> taps_;
    dsp::FirDecimator decI_, decQ_;
    std::vector<float> mixI_, mixQ_, bI_, bQ_;
    std::vector<float> d_, p_;  // discriminator output and power at 4 MS/s, not yet scanned past
    size_t scan_ = kHist;
    double run_ = 0;
    std::array<uint64_t, kSps> sr_{};  // last 40 bit decisions, one register per sample phase
    double phRe_ = 1, phIm_ = 0, stepRe_ = 1, stepIm_ = 0;
    float prevI_ = 0, prevQ_ = 0;
    int channel_ = 37;
    uint64_t syncs_ = 0, crcErrors_ = 0;
};

} // namespace ble
