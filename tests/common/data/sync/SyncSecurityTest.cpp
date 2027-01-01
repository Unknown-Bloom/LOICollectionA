#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "LOICollectionA/data/sync/Hlc.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncProtocol.h"
#include "LOICollectionA/data/sync/SyncRandom.h"

namespace sync_security_test {
    LOICollection::data::sync::RealSyncRandom& realRandom() {
        static LOICollection::data::sync::RealSyncRandom random;
        return random;
    }

    std::string hexString(std::string_view text) {
        static constexpr char digits[] = "0123456789abcdef";
        std::string out;
        out.reserve(text.size() * 2);
        for (unsigned char c : text) {
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 0x0f]);
        }
        return out;
    }

    std::string hexBytes(std::uint8_t const* data, std::size_t size) {
        return hexString(std::string_view(reinterpret_cast<char const*>(data), size));
    }

    std::array<std::uint8_t, 32> decodeHex32(std::string const& hex) {
        auto parsed = LOICollection::data::sync::SyncCrypto::fromHex32(hex);
        return parsed.value_or(std::array<std::uint8_t, 32>{});
    }

    std::filesystem::path uniqueTempDir(std::string const& tag) {
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        auto nonce = LOICollection::data::sync::SyncCrypto::randomNonce(realRandom());
        return std::filesystem::temp_directory_path()
            / ("loi_sync_" + tag + "_" + std::to_string(now) + "_" + hexBytes(nonce.data(), 4));
    }
}

TEST(SyncSecurityV2Test, HkdfMatchesRfc5869Vector) {
    using namespace LOICollection::data::sync;

    std::string ikm(22, static_cast<char>(0x0b));
    std::string salt;
    for (int i = 0; i <= 12; ++i)
        salt.push_back(static_cast<char>(i));
    std::string info;
    for (int i = 0; i < 10; ++i)
        info.push_back(static_cast<char>(0xf0 + i));

    auto okm = SyncCrypto::hkdfSha256(ikm, salt, info, 42);
    EXPECT_EQ(
        sync_security_test::hexString(okm),
        "3cb25f25faacd57a90434f64d0362f2a"
        "2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
        "34007208d5b887185865"
    );
}

TEST(SyncSecurityV2Test, Ed25519IdentityPersistsAndRejectsTamper) {
    using namespace LOICollection::data::sync;

    auto dir = sync_security_test::uniqueTempDir("identity");
    std::filesystem::create_directories(dir);
    auto keyPath = dir / "node_identity.key";

    auto first = SyncCrypto::loadOrCreateIdentity(keyPath, sync_security_test::realRandom());
    ASSERT_TRUE(first.has_value()) << first.error().message();
    auto second = SyncCrypto::loadOrCreateIdentity(keyPath, sync_security_test::realRandom());
    ASSERT_TRUE(second.has_value()) << second.error().message();
    EXPECT_EQ(first->publicKey, second->publicKey);

    std::string message = "database-sync-authentication-challenge";
    auto sig = SyncCrypto::sign(message, first->secretKey);
    EXPECT_TRUE(SyncCrypto::verify(sig, message, first->publicKey));
    EXPECT_FALSE(SyncCrypto::verify(sig, message + "x", first->publicKey));

    auto tamperedSig = sig;
    tamperedSig[10] ^= 1;
    EXPECT_FALSE(SyncCrypto::verify(tamperedSig, message, first->publicKey));

    auto other = SyncCrypto::generateIdentity(sync_security_test::realRandom());
    EXPECT_FALSE(SyncCrypto::verify(sig, message, other.publicKey));

    {
        std::ofstream out(keyPath, std::ios::binary | std::ios::trunc);
        out << "corrupted";
    }
    auto corrupted = SyncCrypto::loadOrCreateIdentity(keyPath, sync_security_test::realRandom());
    EXPECT_FALSE(corrupted.has_value());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST(SyncSecurityV2Test, HandshakeKeyExchangeBindsPskAndSignatures) {
    using namespace LOICollection::data::sync;

    auto& random = sync_security_test::realRandom();
    auto idI = SyncCrypto::generateIdentity(random);
    auto idR = SyncCrypto::generateIdentity(random);
    auto ephI = SyncCrypto::generateEphemeral(random);
    auto ephR = SyncCrypto::generateEphemeral(random);

    HandshakePeer peerI;
    peerI.nodeId = 1;
    peerI.timestampMs = HlcClock::nowMilliseconds();
    peerI.nonce = SyncCrypto::randomNonce(random);
    peerI.identityKey = idI.publicKey;
    peerI.ephemeralKey = ephI.publicKey;

    HandshakePeer peerR;
    peerR.nodeId = 2;
    peerR.timestampMs = HlcClock::nowMilliseconds();
    peerR.nonce = SyncCrypto::randomNonce(random);
    peerR.identityKey = idR.publicKey;
    peerR.ephemeralKey = ephR.publicKey;

    auto dhI = SyncCrypto::deriveShared(ephI.secretKey, peerR.ephemeralKey);
    auto dhR = SyncCrypto::deriveShared(ephR.secretKey, peerI.ephemeralKey);
    ASSERT_TRUE(dhI.has_value());
    ASSERT_TRUE(dhR.has_value());
    EXPECT_EQ(*dhI, *dhR);

    auto psk = derivePskKey("0123456789abcdef0123456789abcdef");
    auto wrongPsk = derivePskKey("0123456789abcdef0123456789abcdee");

    auto masterI = deriveHandshakeMaster(*dhI, psk, peerI, peerR);
    auto masterR = deriveHandshakeMaster(*dhR, psk, peerI, peerR);
    auto masterBadPsk = deriveHandshakeMaster(*dhI, wrongPsk, peerI, peerR);
    EXPECT_EQ(masterI, masterR);
    EXPECT_NE(masterI, masterBadPsk);

    auto pskI = handshakePskProof(masterI);
    auto pskIExpected = handshakePskProof(masterR);
    auto pskBad = handshakePskProof(masterBadPsk);
    EXPECT_EQ(pskI, pskIExpected);
    EXPECT_NE(pskI, pskBad);

    auto authProof = handshakeAuthProof(peerI, peerR);
    EXPECT_EQ(authProof, handshakeAuthProof(peerI, peerR));
    EXPECT_NE(authProof, pskI);
    EXPECT_NE(authProof, handshakeAuthProof(peerR, peerI));

    auto payloadR = handshakeResponderSignPayload(peerI, peerR);
    EXPECT_EQ(payloadR.find("LOI-SYNC-SIGN-R-V3"), 0u);
    EXPECT_EQ(payloadR, handshakeResponderSignPayload(peerI, peerR));
    auto sigR = SyncCrypto::sign(payloadR, idR.secretKey);
    EXPECT_TRUE(SyncCrypto::verify(sigR, payloadR, idR.publicKey));
    EXPECT_FALSE(SyncCrypto::verify(sigR, payloadR, idI.publicKey));

    auto payloadI = handshakeInitiatorSignPayload(masterI, peerI, peerR);
    EXPECT_EQ(payloadI, handshakeInitiatorSignPayload(masterR, peerI, peerR));
    EXPECT_NE(payloadI, handshakeInitiatorSignPayload(masterBadPsk, peerI, peerR));
    auto sigI = SyncCrypto::sign(payloadI, idI.secretKey);
    EXPECT_TRUE(SyncCrypto::verify(sigI, payloadI, idI.publicKey));

    auto hello = encodeHello(HandshakeHello{ 3, peerI });
    ASSERT_TRUE(hello.has_value());
    auto decodedHello = decodeHello(*hello);
    ASSERT_TRUE(decodedHello.has_value());
    EXPECT_EQ(decodedHello->peer.identityKey, peerI.identityKey);
    EXPECT_FALSE(encodeHello(HandshakeHello{ 2, peerI }).has_value());
    std::string v2Payload(8, '\0');
    v2Payload[0] = 2;
    EXPECT_FALSE(decodeHello(v2Payload).has_value());
}

TEST(SyncSecurityV2Test, SecureSessionAeadRejectsTamperReplayAndSurvivesRekey) {
    using namespace LOICollection::data::sync;

    std::array<std::uint8_t, 32> i2r{};
    std::array<std::uint8_t, 32> r2i{};
    for (int i = 0; i < 32; ++i) {
        i2r[i] = static_cast<std::uint8_t>(i + 1);
        r2i[i] = static_cast<std::uint8_t>(i + 101);
    }

    SecureSession sender(i2r, r2i, 3, 1ull << 20);
    SecureSession receiver(r2i, i2r, 3, 1ull << 20);

    for (int round = 0; round < 12; ++round) {
        std::string secretText = "confidential-balance-payload-" + std::to_string(round);
        auto sealed = sender.seal(MessageType::ChangeBatch, secretText);
        ASSERT_TRUE(sealed.has_value());
        EXPECT_EQ(sealed->find(secretText), std::string::npos);

        if (round == 0) {
            auto epochTamper = *sealed;
            epochTamper[0] ^= 1;
            EXPECT_FALSE(receiver.open(epochTamper).has_value());

            auto cipherTamper = *sealed;
            cipherTamper[15] ^= 1;
            EXPECT_FALSE(receiver.open(cipherTamper).has_value());
        }

        auto opened = receiver.open(*sealed);
        ASSERT_TRUE(opened.has_value()) << "round " << round << ": " << opened.error().message();
        EXPECT_EQ(opened->type, MessageType::ChangeBatch);
        EXPECT_EQ(opened->payload, secretText);
        EXPECT_FALSE(receiver.open(*sealed).has_value());
    }

    SecureSession wrappedI(std::string("session-key-0123456789abcdef012345"), true);
    SecureSession wrappedR(std::string("session-key-0123456789abcdef012345"), false);
    auto sealed = wrappedI.seal(MessageType::Ping, "hello");
    ASSERT_TRUE(sealed.has_value());
    auto opened = wrappedR.open(*sealed);
    ASSERT_TRUE(opened.has_value());
    EXPECT_EQ(opened->payload, "hello");
}

TEST(SyncSecurityV2Test, TrustStorePinsFirstUseAndSurvivesRestart) {
    using namespace LOICollection::data::sync;

    auto dir = sync_security_test::uniqueTempDir("trust");
    std::filesystem::create_directories(dir);
    auto trustPath = dir / "trusted_nodes.json";

    auto idA = SyncCrypto::generateIdentity(sync_security_test::realRandom());
    auto idB = SyncCrypto::generateIdentity(sync_security_test::realRandom());

    TrustStore store;
    ASSERT_TRUE(store.load(trustPath).has_value());
    EXPECT_FALSE(store.verifyOrPin(2, idA.publicKey, false, true));
    EXPECT_TRUE(store.verifyOrPin(2, idA.publicKey, true, false));
    EXPECT_FALSE(std::filesystem::exists(trustPath));
    EXPECT_TRUE(store.verifyOrPin(2, idA.publicKey, true, true));
    EXPECT_TRUE(std::filesystem::exists(trustPath));

    TrustStore reloaded;
    ASSERT_TRUE(reloaded.load(trustPath).has_value());
    EXPECT_TRUE(reloaded.verifyOrPin(2, idA.publicKey, true, false));
    EXPECT_TRUE(reloaded.verifyOrPin(2, idA.publicKey, false, false));
    EXPECT_FALSE(reloaded.verifyOrPin(2, idB.publicKey, true, true));
    EXPECT_FALSE(reloaded.verifyOrPin(3, idB.publicKey, false, true));

    {
        std::ofstream out(trustPath, std::ios::binary | std::ios::trunc);
        out << "{broken-json";
    }
    TrustStore broken;
    EXPECT_FALSE(broken.load(trustPath).has_value());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST(SyncSecurityV2Test, ChangeSetSignatureBindsDatasetAndDetectsTamper) {
    using namespace LOICollection::data::sync;

    auto identity = SyncCrypto::generateIdentity(sync_security_test::realRandom());

    ChangeSet changeSet;
    changeSet.origin = 7;
    changeSet.seq = 3;
    changeSet.hlc.wall = 1700000000000;
    changeSet.hlc.logic = 2;

    RowChange row;
    row.table = "records";
    row.key = "x:1001";
    row.kind = ChangeKind::Upsert;
    row.cells.push_back(BlockProp{ 0, PayloadType::Text, 0, 0.0, std::string("Alice") });
    row.origin = 7;
    row.hlc = changeSet.hlc;
    row.versions.push_back(CellVersion{ changeSet.hlc.wall, changeSet.hlc.logic, 7 });
    changeSet.rows.push_back(std::move(row));

    signChangeSet("data:economy", changeSet, identity);
    EXPECT_TRUE(verifyChangeSetSignature("data:economy", changeSet, identity.publicKey));
    EXPECT_FALSE(verifyChangeSetSignature("data:warehouse", changeSet, identity.publicKey));

    auto tamperedCell = changeSet;
    tamperedCell.rows[0].cells[0].textValue = "Mallory";
    EXPECT_FALSE(verifyChangeSetSignature("data:economy", tamperedCell, identity.publicKey));

    auto tamperedSeq = changeSet;
    tamperedSeq.seq += 1;
    EXPECT_FALSE(verifyChangeSetSignature("data:economy", tamperedSeq, identity.publicKey));

    auto tamperedVersion = changeSet;
    tamperedVersion.rows[0].versions[0].node = 8;
    EXPECT_FALSE(verifyChangeSetSignature("data:economy", tamperedVersion, identity.publicKey));
}

TEST(SyncSecurityV2Test, SnapshotCheckpointProofBindsOriginSeqAndRoundTrips) {
    using namespace LOICollection::data::sync;

    auto identity = SyncCrypto::generateIdentity(sync_security_test::realRandom());
    ChangeSet checkpoint;
    checkpoint.origin = 11;
    checkpoint.seq = 42;
    checkpoint.hlc = Hlc{ 1700000000000, 3 };
    signChangeSet("data:economy", checkpoint, identity);
    EXPECT_TRUE(verifyChangeSetSignature("data:economy", checkpoint, identity.publicKey));
    EXPECT_FALSE(verifyChangeSetSignature("data:warehouse", checkpoint, identity.publicKey));

    auto encoded = encodeChangeSet(checkpoint);
    ASSERT_TRUE(encoded.has_value());
    auto decoded = decodeChangeSet(*encoded);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_TRUE(verifyChangeSetSignature("data:economy", *decoded, identity.publicKey));

    auto otherOrigin = checkpoint;
    otherOrigin.origin = 12;
    EXPECT_FALSE(verifyChangeSetSignature("data:economy", otherOrigin, identity.publicKey));

    auto otherSeq = checkpoint;
    otherSeq.seq = 43;
    EXPECT_FALSE(verifyChangeSetSignature("data:economy", otherSeq, identity.publicKey));
}

TEST(SyncSecurityV2Test, VoteProofBindsTermCandidateAndRoundTrips) {
    using namespace LOICollection::data::sync;

    auto identity = SyncCrypto::generateIdentity(sync_security_test::realRandom());
    auto signature = signVote(9, 12, identity);
    EXPECT_TRUE(verifyVote(9, 12, signature, identity.publicKey));
    EXPECT_FALSE(verifyVote(10, 12, signature, identity.publicKey));
    EXPECT_FALSE(verifyVote(9, 11, signature, identity.publicKey));

    SyncMessage message;
    message.term = 9;
    message.leaderId = 12;
    message.nodeId = 12;
    message.proofs.push_back(VoteProof{ 12, signature });
    auto encoded = encodeMessage(message);
    ASSERT_TRUE(encoded.has_value());
    auto decoded = decodeMessage(MessageType::Heartbeat, *encoded);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->proofs.size(), 1u);
    EXPECT_EQ(decoded->proofs[0].voter, 12u);
    EXPECT_TRUE(verifyVote(decoded->term, decoded->leaderId, decoded->proofs[0].signature, identity.publicKey));
}
