// Native unit test for the Qt-free core. Build and run without Nix:
//   c++ -std=c++17 -Wall -Wextra -I src -o /tmp/core_test tests/core_test.cpp src/presence_core.cpp && /tmp/core_test
#include "presence_core.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace presence;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static std::string shex(const Bytes& b) { return hex(b.data(), b.size()); }

int main()
{
    // SHA-256 and HMAC against published vectors.
    CHECK(shex(sha256(reinterpret_cast<const uint8_t*>("abc"), 3))
          == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(shex(sha256(reinterpret_cast<const uint8_t*>(""), 0))
          == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    {
        const std::string key = "Jefe";
        const std::string data = "what do ya want for nothing?";
        CHECK(shex(hmacSha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                              reinterpret_cast<const uint8_t*>(data.data()), data.size()))
              == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    }
    // Long input crosses the 55/56-byte padding boundary and the two-block tail.
    {
        const std::string s(56, 'a');
        CHECK(shex(sha256(reinterpret_cast<const uint8_t*>(s.data()), s.size())).size() == 64);
        const std::string s2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        CHECK(shex(sha256(reinterpret_cast<const uint8_t*>(s2.data()), s2.size()))
              == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }

    // base64url round trip, pairing code round trip, bad codes rejected.
    {
        uint8_t raw[33];
        for (int i = 0; i < 33; ++i) raw[i] = uint8_t(i * 7 + 3);
        Bytes back;
        CHECK(base64urlDecode(base64url(raw, 33), back) && back.size() == 33 && std::memcmp(back.data(), raw, 33) == 0);
        Key32 k{};
        randomBytes(k.data(), k.size());
        Key32 k2{};
        const std::string code = encodePairingCode(k);
        CHECK(code.rfind("pres1_", 0) == 0 && code.size() == 6 + 44);
        CHECK(decodePairingCode(code, k2) && k == k2);
        CHECK(decodePairingCode("  " + code + "\n", k2) && k == k2);
        CHECK(!decodePairingCode("pres1_abc", k2));
        CHECK(!decodePairingCode("os1_" + code.substr(6), k2));
        CHECK(!decodePairingCode(code.substr(0, 49) + "!", k2));
    }

    // Epochs.
    CHECK(epochOf(0, 900) == 0);
    CHECK(epochOf(899, 900) == 0);
    CHECK(epochOf(900, 900) == 1);
    CHECK(epochOf(-1, 900) == -1);

    // Beacon slots: fixed count, magic on every slot, stable within an epoch,
    // different across epochs, and the contact can predict the tag.
    {
        Key32 seed{}, kab{};
        randomBytes(seed.data(), seed.size());
        randomBytes(kab.data(), kab.size());
        Contact alice;
        alice.name = "Alice";
        alice.key = kab;
        alice.myRole = 0;
        const auto s1 = beaconSlots(seed, {alice}, 100);
        const auto s1b = beaconSlots(seed, {alice}, 100);
        const auto s2 = beaconSlots(seed, {alice}, 101);
        CHECK(int(s1.size()) == kSlotsPerBeacon);
        CHECK(s1 == s1b);
        for (const auto& s : s1) CHECK(hasMagic(s));
        for (size_t i = 0; i < s1.size(); ++i) CHECK(s1[i] != s2[i]);
        // Alice (role 1) expects my tag computed with my role (0).
        CHECK(s1[1] == pairSlot(kab, 100, 0));
        CHECK(s1[1] != pairSlot(kab, 100, 1));
        // Padding is deterministic for the epoch (so it is indistinguishable from real slots).
        CHECK(s1[2] == paddingSlot(seed, 100, 0) && s1[3] == paddingSlot(seed, 100, 1));
        // No contacts: still four slots.
        CHECK(int(beaconSlots(seed, {}, 5).size()) == kSlotsPerBeacon);
        // Five contacts: slots stay at four, selection rotates by epoch.
        std::vector<Contact> many;
        for (int i = 0; i < 5; ++i) { Contact c; c.name = "c" + std::to_string(i); randomBytes(c.key.data(), 32); many.push_back(c); }
        CHECK(int(beaconSlots(seed, many, 7).size()) == kSlotsPerBeacon);
        CHECK(beaconSlots(seed, many, 7)[1] == pairSlot(many[2].key, 7, 0));
    }

    // Simulator + observer. Three devices for five epochs of 60 s.
    auto runRoom = [](AddressPolicy policy, int64_t addrPeriod) {
        SimRoom room;
        room.epochSeconds = 60;
        room.policy = policy;
        for (int i = 0; i < 3; ++i) {
            SimDevice d = makeSimDevice("d" + std::to_string(i));
            d.advIntervalMs = 1000;
            d.addrPeriod = addrPeriod;
            d.addrPhase = 13 * (i + 1);
            room.devices.push_back(d);
        }
        std::vector<Observation> all;
        for (int64_t ms = 0; ms <= 300 * 1000; ms += 500) {
            auto o = room.step(ms);
            all.insert(all.end(), o.begin(), o.end());
        }
        return analyse(all, 60);
    };
    {
        const LinkReport a = runRoom(AddressPolicy::Aligned, 60);
        std::printf("aligned : obs=%d addrs=%d slots=%d epochs=%d bridgeSlots=%d bridgeAddrs=%d trails=%d longest=%d epochs (%llds)\n",
                    a.observations, a.addresses, a.distinctSlots, a.epochsCovered, a.slotsBridgingAddresses,
                    a.addressesBridgingEpochs, a.trails, a.longestTrailEpochs, (long long)a.longestTrailSeconds);
        CHECK(a.observations > 800);
        CHECK(a.epochsCovered == 6);  // t = 0..300 covers epochs 0..5
        CHECK(a.slotsBridgingAddresses == 0);
        CHECK(a.addressesBridgingEpochs == 0);
        CHECK(a.longestTrailEpochs == 1);
        CHECK(a.trails == 3 * 6);
    }
    {
        const LinkReport d = runRoom(AddressPolicy::Drifting, 45);
        std::printf("drifting: obs=%d addrs=%d slots=%d epochs=%d bridgeSlots=%d bridgeAddrs=%d trails=%d longest=%d epochs (%llds)\n",
                    d.observations, d.addresses, d.distinctSlots, d.epochsCovered, d.slotsBridgingAddresses,
                    d.addressesBridgingEpochs, d.trails, d.longestTrailEpochs, (long long)d.longestTrailSeconds);
        CHECK(d.slotsBridgingAddresses > 0);
        CHECK(d.addressesBridgingEpochs > 0);
        CHECK(d.longestTrailEpochs >= 4);
        CHECK(d.trails <= 3);
    }
    {
        const LinkReport f = runRoom(AddressPolicy::Fixed, 60);
        std::printf("fixed   : obs=%d addrs=%d slots=%d epochs=%d bridgeSlots=%d bridgeAddrs=%d trails=%d longest=%d epochs (%llds)\n",
                    f.observations, f.addresses, f.distinctSlots, f.epochsCovered, f.slotsBridgingAddresses,
                    f.addressesBridgingEpochs, f.trails, f.longestTrailEpochs, (long long)f.longestTrailSeconds);
        CHECK(f.addresses == 3);
        CHECK(f.addressesBridgingEpochs == 3);
        CHECK(f.longestTrailEpochs == 6);
        CHECK(f.trails == 3);
    }

    // Headcount within one epoch under every policy: 3 devices.
    for (AddressPolicy pol : {AddressPolicy::Aligned, AddressPolicy::Drifting, AddressPolicy::Fixed}) {
        SimRoom room;
        room.epochSeconds = 60;
        room.policy = pol;
        for (int i = 0; i < 3; ++i) { SimDevice d = makeSimDevice("h" + std::to_string(i)); d.advIntervalMs = 1000; d.addrPeriod = 25; d.addrPhase = 7 * i; room.devices.push_back(d); }
        std::vector<Observation> all;
        for (int64_t ms = 0; ms <= 59 * 1000; ms += 500) { auto o = room.step(ms); all.insert(all.end(), o.begin(), o.end()); }
        CHECK(devicesSince(all, 0) == 3);
        CHECK(devicesSince(all, 1000000) == 0);
    }

    // Coarse steps (15 s, as a 60x clock produces) across epoch boundaries must
    // not stamp a pre-boundary advert with the post-boundary address.
    {
        SimRoom room;
        room.epochSeconds = 60;
        room.policy = AddressPolicy::Aligned;
        for (int i = 0; i < 4; ++i) { SimDevice d = makeSimDevice("c" + std::to_string(i)); d.advIntervalMs = 1000 + 137 * i; room.devices.push_back(d); }
        std::vector<Observation> all;
        for (int64_t ms = 0; ms <= 600 * 1000; ms += 15000) { auto o = room.step(ms); all.insert(all.end(), o.begin(), o.end()); }
        const LinkReport r = analyse(all, 60);
        CHECK(r.epochsCovered >= 10);
        CHECK(r.addressesBridgingEpochs == 0);
        CHECK(r.slotsBridgingAddresses == 0);
        CHECK(r.longestTrailEpochs == 1);
    }

    // The same beacon on the radio and on the network (BOTH mode) is one device
    // carried twice: trails join, the slot-bridge count stays at zero.
    {
        Key32 seed{}; randomBytes(seed.data(), seed.size());
        const auto slots = beaconSlots(seed, {}, 42);
        std::vector<Observation> obs;
        Addr6 radio{{0x7e, 0x11, 0x22, 0x33, 0x44, 0x55}};
        Addr6 net{{0xe0, 0x32, 0x26, 0x00, 0x00, 0x00}};
        for (int i = 0; i < 8; ++i) {
            Observation o; o.t = 42 * 60 + i * 5; o.addr = radio; o.slot = slots[size_t(i % 4)]; o.viaNetwork = false; obs.push_back(o);
        }
        for (int i = 0; i < 4; ++i) {
            Observation o; o.t = 42 * 60 + 3; o.addr = net; o.slot = slots[size_t(i)]; o.viaNetwork = true; obs.push_back(o);
        }
        const LinkReport r = analyse(obs, 60);
        CHECK(r.slotsBridgingAddresses == 0);
        CHECK(r.addressesBridgingEpochs == 0);
        CHECK(r.trails == 1);
        CHECK(r.addresses == 2);
        // A real rotation inside the same medium still counts.
        Addr6 radio2{{0x7e, 0x99, 0x22, 0x33, 0x44, 0x55}};
        Observation o; o.t = 42 * 60 + 50; o.addr = radio2; o.slot = slots[0]; o.viaNetwork = false; obs.push_back(o);
        CHECK(analyse(obs, 60).slotsBridgingAddresses == 1);
    }

    // makeSimDevice records a base cadence separate from the scaled one.
    {
        SimDevice d = makeSimDevice("base");
        CHECK(d.advBaseMs >= 800 && d.advBaseMs <= 1310 && d.advIntervalMs == d.advBaseMs);
    }

    // enrClusterId reads the cluster from the "rs" shard field of a node
    // record. These two are real logos.dev records (cluster 3) seen in a live
    // run on 4 Dec 2026.
    {
        int c = -1;
        CHECK(enrClusterId("enr:-JO4QHZT1fnFuTWB0_lE9qAccPo-5YPrAe_IFXPJumdrcg__NVmaUH8f_FZQWbYU3QXf6u1YLw9QodM5j_udTgmj4GEBgmlkgnY0gnJzkwADCAAAAAEAAgADAAQABQAGAAeJc2VjcDI1NmsxoQMZsvBPto7MzmCyXlOLMw-C0OQd-9lpzQ9qGSEuAZ0rp4V3YWt1Mi0", c));
        CHECK(c == 3);
        c = -1;
        CHECK(enrClusterId("enr:-Ka4QJF5jcrdXy-IzgTq_HoN_bOiHYVbhpfKJSHROIxu9wufS2xx0jsH6Y2qzOIEkgqxiY-HShtYV5X8wSHNivrmOlsEgmlkgnY0im11bHRpYWRkcnOAgnJzkwADCAAAAAEAAgADAAQABQAGAAeJc2VjcDI1NmsxoQLg7wo78niyS8HxiUMNGWqxlKA-mP0zDGZRsoW8293QyIN0Y3CC0leFd2FrdTIt", c));
        CHECK(c == 3);
        CHECK(presetForCluster(3) == "logos.dev");
        CHECK(presetForCluster(2) == "logos.test");
        CHECK(presetForCluster(99).empty());
        // A hand-built record on cluster 2: [sig, seq, "id","v4", "rs", 00 02 01 00 00].
        Bytes rec;
        Bytes body;
        body.push_back(0x80);                       // empty signature
        body.push_back(0x01);                       // seq 1
        body.push_back(0x82); body.push_back('i'); body.push_back('d');
        body.push_back(0x82); body.push_back('v'); body.push_back('4');
        body.push_back(0x82); body.push_back('r'); body.push_back('s');
        body.push_back(0x85); body.push_back(0x00); body.push_back(0x02); body.push_back(0x01); body.push_back(0x00); body.push_back(0x00);
        rec.push_back(uint8_t(0xc0 + body.size()));
        rec.insert(rec.end(), body.begin(), body.end());
        c = -1;
        CHECK(enrClusterId("enr:" + base64url(rec.data(), rec.size()), c));
        CHECK(c == 2);
        // Garbage and truncated records are refused.
        CHECK(!enrClusterId("", c));
        CHECK(!enrClusterId("enr:", c));
        CHECK(!enrClusterId("enr:!!!", c));
        CHECK(!enrClusterId("enr:" + base64url(rec.data(), rec.size() - 3), c));
        // A record with no shard field has no cluster to report.
        Bytes bare{0xc6, 0x80, 0x01, 0x82, 'i', 'd', 0x80};
        CHECK(!enrClusterId("enr:" + base64url(bare.data(), bare.size()), c));
    }

    if (failures == 0)
        std::printf("core_test: all checks passed\n");
    else
        std::printf("core_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
