// Synthesises HackRF-style int8 I/Q at 8 MS/s containing GFSK Bluetooth LE advertisements (with
// noise, a carrier frequency error and the channel 1.5 MHz below the tuning, as the app records
// it), runs ble::Decoder over it in transfer-sized blocks and checks every packet comes back intact.
#include "../src/ble.h"

#include <cstdio>
#include <cstring>
#include <random>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

// Builds an on-air bit sequence: preamble, access address, whitened PDU + CRC (all LSB first).
static std::vector<int> airBits(const std::vector<uint8_t>& pdu, int channel)
{
    std::vector<int> bits;
    auto pushByte = [&](uint8_t b) { for (int i = 0; i < 8; ++i) bits.push_back((b >> i) & 1); };
    pushByte(0x55);
    for (int i = 0; i < 4; ++i) pushByte(uint8_t(ble::kAdvAccessAddress >> (8 * i)));
    std::vector<uint8_t> body = pdu;
    const uint32_t crc = ble::crc24(pdu.data(), pdu.size());
    body.push_back(uint8_t(crc));
    body.push_back(uint8_t(crc >> 8));
    body.push_back(uint8_t(crc >> 16));
    ble::Whitener w(channel);
    for (uint8_t b : body) {
        uint8_t o = 0;
        for (int i = 0; i < 8; ++i) o |= uint8_t((((b >> i) & 1) ^ w.next()) << i);
        pushByte(o);
    }
    return bits;
}

static std::vector<uint8_t> advInd(const ble::Address& addr, const char* name, uint8_t appleType)
{
    std::vector<uint8_t> payload(addr.begin(), addr.end());
    const uint8_t flags[] = {0x02, 0x01, 0x06};
    payload.insert(payload.end(), flags, flags + 3);
    const size_t nl = std::strlen(name);
    payload.push_back(uint8_t(nl + 1));
    payload.push_back(0x09);
    payload.insert(payload.end(), name, name + nl);
    const uint8_t mfr[] = {0x05, 0xFF, 0x4C, 0x00, appleType, 0x00};
    payload.insert(payload.end(), mfr, mfr + 6);
    std::vector<uint8_t> pdu = {uint8_t(0x40 | 0x00), uint8_t(payload.size())};  // ADV_IND, random address
    pdu.insert(pdu.end(), payload.begin(), payload.end());
    return pdu;
}

int main()
{
    const double fs = ble::Decoder::kInputRate;
    const int sps = 8;  // 1 Mbit/s at 8 MS/s
    const double offsetHz = -1.5e6;
    const double carrierErrHz = 60e3;
    const int channel = 38;

    // Gaussian frequency pulse, BT = 0.5, spanning 3 bits.
    const double sigma = std::sqrt(std::log(2.0)) / (2.0 * dsp::kPi * 0.5) * sps;
    std::vector<double> g;
    for (int i = -3 * sps / 2; i <= 3 * sps / 2; ++i) g.push_back(std::exp(-0.5 * (i / sigma) * (i / sigma)));
    double gs = 0;
    for (double v : g) gs += v;
    for (double& v : g) v /= gs;

    std::vector<std::vector<uint8_t>> sent;
    const char* names[] = {"HackRF test", "Watch", "Sensor-42", "A much longer device name"};
    for (int i = 0; i < 12; ++i) {
        ble::Address a = {uint8_t(0x10 + i), 0x22, 0x33, 0x44, 0x55, 0xC6};
        sent.push_back(advInd(a, names[i % 4], i % 2 ? 0x12 : 0x10));
    }

    // Frequency trajectory: silence, packet, silence, packet ...
    std::vector<double> freq;    // instantaneous deviation, Hz
    std::vector<double> amp;     // 0 = no transmission
    std::mt19937 rng(3);
    std::uniform_int_distribution<int> gap(20000, 90000);
    for (const auto& pdu : sent) {
        const int silence = gap(rng);
        freq.insert(freq.end(), size_t(silence), 0.0);
        amp.insert(amp.end(), size_t(silence), 0.0);
        const std::vector<int> bits = airBits(pdu, channel);
        std::vector<double> nrz(bits.size() * sps);
        for (size_t b = 0; b < bits.size(); ++b)
            for (int s = 0; s < sps; ++s) nrz[b * sps + size_t(s)] = bits[b] ? 1.0 : -1.0;
        for (size_t k = 0; k < nrz.size(); ++k) {
            double f = 0;
            for (size_t t = 0; t < g.size(); ++t) {
                const long idx = long(k) + long(t) - long(g.size() / 2);
                const double v = idx < 0 ? nrz.front() : idx >= long(nrz.size()) ? nrz.back() : nrz[size_t(idx)];
                f += g[t] * v;
            }
            freq.push_back(250e3 * f);  // modulation index 0.5
            amp.push_back(1.0);
        }
    }
    freq.insert(freq.end(), 200000, 0.0);
    amp.insert(amp.end(), 200000, 0.0);

    std::normal_distribution<double> noise(0.0, 4.0);
    std::vector<int8_t> iq(freq.size() * 2);
    double phase = 0;
    for (size_t k = 0; k < freq.size(); ++k) {
        phase += 2.0 * dsp::kPi * (offsetHz + carrierErrHz + freq[k]) / fs;
        const double a = 45.0 * amp[k];
        iq[2 * k] = int8_t(std::lround(std::clamp(a * std::cos(phase) + noise(rng), -127.0, 127.0)));
        iq[2 * k + 1] = int8_t(std::lround(std::clamp(a * std::sin(phase) + noise(rng), -127.0, 127.0)));
    }

    ble::Decoder dec;
    dec.setChannel(channel);
    dec.setOffset(offsetHz);
    std::vector<ble::Packet> got;
    const size_t block = 131072;  // one libhackrf transfer
    for (size_t at = 0; at < freq.size(); at += block)
        dec.process(iq.data() + 2 * at, std::min(block, freq.size() - at), got);

    std::printf("sent %zu, decoded %zu, syncs %llu, crc errors %llu\n", sent.size(), got.size(),
                (unsigned long long)dec.syncCount(), (unsigned long long)dec.crcErrors());
    CHECK(got.size() == sent.size(), "decoded %zu of %zu packets", got.size(), sent.size());
    for (size_t i = 0; i < std::min(got.size(), sent.size()); ++i) {
        CHECK(got[i].pdu == sent[i], "packet %zu differs", i);
        CHECK(std::abs(got[i].freqOffsetHz - carrierErrHz) < 15e3, "packet %zu offset %.0f Hz", i, got[i].freqOffsetHz);
    }
    if (!got.empty()) {
        const ble::AdvInfo info = ble::parse(got[0]);
        std::printf("first: %s %s \"%s\" [%s] rssi %.1f dBFS offset %.1f kHz\n", ble::pduTypeName(got[0].type()),
                    ble::addressString(info.address).c_str(), info.name.c_str(), ble::describe(info).c_str(),
                    got[0].rssiDb, got[0].freqOffsetHz / 1e3);
        CHECK(info.hasAddress && ble::addressString(info.address) == "C6:55:44:33:22:10", "address");
        CHECK(info.randomAddress, "random address flag");
        CHECK(info.name == "HackRF test", "name");
        CHECK(ble::describe(info) == "Apple · Nearby Info", "describe: %s", ble::describe(info).c_str());
    }

    // Pure noise must not produce packets.
    {
        ble::Decoder quiet;
        quiet.setOffset(offsetHz);
        std::vector<int8_t> n(2 * 4000000);
        for (auto& v : n) v = int8_t(std::lround(std::clamp(noise(rng), -127.0, 127.0)));
        std::vector<ble::Packet> none;
        for (size_t at = 0; at < n.size() / 2; at += block)
            quiet.process(n.data() + 2 * at, std::min(block, n.size() / 2 - at), none);
        std::printf("noise: %zu packets, %llu syncs\n", none.size(), (unsigned long long)quiet.syncCount());
        CHECK(none.empty(), "noise produced %zu packets", none.size());
    }

    std::printf(failures ? "%d FAILURE(S)\n" : "all BLE checks passed\n", failures);
    return failures ? 1 : 0;
}
