#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>

#include <sodium.h>
#include <nlohmann/json.hpp>

#include "LOICollectionA/data/sync/SyncCrypto.h"
#include "LOICollectionA/data/sync/SyncRandom.h"

namespace LOICollection::data::sync {
    static bool isAllZero(std::uint8_t const* data, std::size_t size) {
        std::uint8_t acc = 0;
        for (std::size_t i = 0; i < size; ++i)
            acc |= data[i];
        return acc == 0;
    }

    static std::string_view trimText(std::string const& text) {
        std::string_view view(text);
        while (!view.empty() && (view.front() == ' ' || view.front() == '\t' || view.front() == '\r' || view.front() == '\n'))
            view.remove_prefix(1);
        while (!view.empty() && (view.back() == ' ' || view.back() == '\t' || view.back() == '\r' || view.back() == '\n'))
            view.remove_suffix(1);
        return view;
    }

    void SyncCrypto::ensureInitialized() {
        static bool initialized = []() -> bool {
            return sodium_init() >= 0;
        }();
        (void)initialized;
    }

    std::array<std::uint8_t, 32> SyncCrypto::randomNonce(ISyncRandom& random) {
        ensureInitialized();
        std::array<std::uint8_t, 32> nonce{};
        random.fillBytes(nonce.data(), nonce.size());
        return nonce;
    }

    std::string SyncCrypto::toHex(std::uint8_t const* data, std::size_t size) {
        ensureInitialized();
        std::string out(size * 2, '\0');
        sodium_bin2hex(out.data(), out.size() + 1, data, size);
        return out;
    }

    std::optional<std::array<std::uint8_t, 32>> SyncCrypto::fromHex32(std::string_view hex) {
        ensureInitialized();
        if (hex.size() != 64)
            return std::nullopt;
        std::array<std::uint8_t, 32> out{};
        size_t binLen = 0;
        char const* end{};
        if (sodium_hex2bin(out.data(), out.size(), hex.data(), hex.size(), {}, &binLen, &end) != 0)
            return std::nullopt;
        if (binLen != 32 || end != hex.data() + hex.size())
            return std::nullopt;
        return out;
    }

    std::array<std::uint8_t, 32> SyncCrypto::hash(std::string_view message) {
        ensureInitialized();
        std::array<std::uint8_t, 32> out{};
        crypto_generichash(
            out.data(), out.size(),
            reinterpret_cast<unsigned char const*>(message.data()), static_cast<unsigned long long>(message.size()),
            {}, 0
        );
        return out;
    }

    std::array<std::uint8_t, 32> SyncCrypto::keyedHash(std::string_view key, std::string_view message) {
        ensureInitialized();
        std::array<std::uint8_t, 32> out{};
        std::size_t keyLen = key.size();
        if (keyLen < crypto_generichash_KEYBYTES_MIN || keyLen > crypto_generichash_KEYBYTES_MAX) {
            auto normalized = hash(key);
            crypto_generichash(
                out.data(), out.size(),
                reinterpret_cast<unsigned char const*>(message.data()), static_cast<unsigned long long>(message.size()),
                normalized.data(), normalized.size()
            );
            wipe(normalized.data(), normalized.size());
            return out;
        }
        crypto_generichash(
            out.data(), out.size(),
            reinterpret_cast<unsigned char const*>(message.data()), static_cast<unsigned long long>(message.size()),
            reinterpret_cast<unsigned char const*>(key.data()), keyLen
        );
        return out;
    }

    std::string SyncCrypto::hkdfSha256(
        std::string_view ikm, std::string_view salt, std::string_view info, std::size_t outLength
    ) {
        ensureInitialized();
        if (outLength == 0 || outLength > 255 * crypto_auth_hmacsha256_BYTES)
            return {};

        std::array<unsigned char, crypto_auth_hmacsha256_BYTES> prk{};
        std::array<unsigned char, 32> zeroSalt{};
        auto saltPtr = reinterpret_cast<unsigned char const*>(salt.data());
        size_t saltLen = salt.size();
        if (salt.empty()) {
            saltPtr = zeroSalt.data();
            saltLen = zeroSalt.size();
        }

        crypto_auth_hmacsha256_state state;
        if (crypto_auth_hmacsha256_init(&state, saltPtr, saltLen) != 0)
            return {};
        crypto_auth_hmacsha256_update(&state, reinterpret_cast<unsigned char const*>(ikm.data()), ikm.size());
        crypto_auth_hmacsha256_final(&state, prk.data());
        sodium_memzero(&state, sizeof(state));

        std::string out;
        out.reserve(outLength);
        std::array<unsigned char, 32> prev{};
        std::size_t prevLen = 0;
        for (std::uint32_t counter = 1; out.size() < outLength && counter <= 255; ++counter) {
            if (crypto_auth_hmacsha256_init(&state, prk.data(), prk.size()) != 0)
                break;
            if (prevLen > 0)
                crypto_auth_hmacsha256_update(&state, prev.data(), prevLen);
            crypto_auth_hmacsha256_update(&state, reinterpret_cast<unsigned char const*>(info.data()), info.size());
            unsigned char c = static_cast<unsigned char>(counter);
            crypto_auth_hmacsha256_update(&state, &c, 1);
            crypto_auth_hmacsha256_final(&state, prev.data());
            sodium_memzero(&state, sizeof(state));
            prevLen = prev.size();
            std::size_t remain = outLength - out.size();
            out.append(reinterpret_cast<char const*>(prev.data()), std::min(remain, prev.size()));
        }

        wipe(prk.data(), prk.size());
        wipe(prev.data(), prev.size());
        if (out.size() != outLength) {
            wipe(out.data(), out.size());
            return {};
        }
        return out;
    }

    bool SyncCrypto::constantTimeEquals(std::string_view a, std::string_view b) {
        ensureInitialized();
        if (a.size() != b.size())
            return false;
        if (a.empty())
            return true;
        return sodium_memcmp(a.data(), b.data(), a.size()) == 0;
    }

    void SyncCrypto::wipe(void* data, std::size_t size) {
        ensureInitialized();
        if (data && size > 0)
            sodium_memzero(data, size);
    }

    EphemeralKeyPair SyncCrypto::generateEphemeral(ISyncRandom& random) {
        ensureInitialized();
        EphemeralKeyPair pair;
        std::array<std::uint8_t, 32> seed{};
        random.fillBytes(seed.data(), seed.size());
        crypto_box_seed_keypair(pair.publicKey.data(), pair.secretKey.data(), seed.data());
        wipe(seed.data(), seed.size());
        return pair;
    }

    ll::Expected<std::array<std::uint8_t, 32>> SyncCrypto::deriveShared(
        std::array<std::uint8_t, 32> const& secretKey, std::array<std::uint8_t, 32> const& publicKey
    ) {
        ensureInitialized();
        std::array<std::uint8_t, 32> out{};
        if (crypto_scalarmult(out.data(), secretKey.data(), publicKey.data()) != 0
            || isAllZero(out.data(), out.size())) {
            wipe(out.data(), out.size());
            return ll::makeStringError("invalid X25519 shared secret (low-order point rejected)");
        }
        return out;
    }

    NodeIdentity SyncCrypto::generateIdentity(ISyncRandom& random) {
        ensureInitialized();
        NodeIdentity identity;
        std::array<std::uint8_t, 32> seed{};
        random.fillBytes(seed.data(), seed.size());
        crypto_sign_seed_keypair(identity.publicKey.data(), identity.secretKey.data(), seed.data());
        wipe(seed.data(), seed.size());
        return identity;
    }

    ll::Expected<NodeIdentity> SyncCrypto::loadOrCreateIdentity(
        std::filesystem::path const& path, ISyncRandom& random
    ) {
        ensureInitialized();
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);

        if (std::filesystem::exists(path, ec)) {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                return ll::makeStringError("cannot read database sync identity file: " + path.string());
            std::ostringstream ss;
            ss << in.rdbuf();
            std::string content = ss.str();
            auto text = trimText(content);
            if (text.size() != 64)
                return ll::makeStringError("invalid database sync identity seed length in " + path.string());
            auto seed = fromHex32(text);
            if (!seed.has_value())
                return ll::makeStringError("invalid database sync identity hex in " + path.string());

            NodeIdentity identity;
            crypto_sign_seed_keypair(identity.publicKey.data(), identity.secretKey.data(), seed->data());
            wipe(seed->data(), seed->size());
            return identity;
        }

        auto identity = generateIdentity(random);
        std::array<std::uint8_t, 32> seed{};
        std::memcpy(seed.data(), identity.secretKey.data(), 32);
        std::string hex = toHex(seed.data(), seed.size());
        hex.push_back('\n');
        wipe(seed.data(), seed.size());

        auto written = writeFileAtomic(path, hex);
        wipe(hex.data(), hex.size());
        if (!written.has_value()) {
            wipe(identity.secretKey.data(), identity.secretKey.size());
            return ll::forwardError(written.error());
        }

        std::filesystem::permissions(
            path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace,
            ec
        );
        return identity;
    }

    std::array<std::uint8_t, 64> SyncCrypto::sign(
        std::string_view message, std::array<std::uint8_t, 64> const& secretKey
    ) {
        ensureInitialized();
        std::array<std::uint8_t, 64> sig{};
        unsigned long long sigLen = 0;
        crypto_sign_detached(
            sig.data(), &sigLen,
            reinterpret_cast<unsigned char const*>(message.data()), message.size(),
            secretKey.data()
        );
        return sig;
    }

    bool SyncCrypto::verify(
        std::array<std::uint8_t, 64> const& signature, std::string_view message,
        std::array<std::uint8_t, 32> const& publicKey
    ) {
        ensureInitialized();
        if (isAllZero(publicKey.data(), publicKey.size()))
            return false;
        return crypto_sign_verify_detached(
            signature.data(),
            reinterpret_cast<unsigned char const*>(message.data()), message.size(),
            publicKey.data()
        ) == 0;
    }

    ll::Expected<void> SyncCrypto::writeFileAtomic(
        std::filesystem::path const& path, std::string_view content
    ) {
        std::error_code ec;
        auto parent = path.parent_path();
        if (!parent.empty())
            std::filesystem::create_directories(parent, ec);

        auto tmp = path;
        tmp += ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out)
                return ll::makeStringError("cannot open temp file for writing: " + tmp.string());
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            out.flush();
            if (!out) {
                out.close();
                std::filesystem::remove(tmp, ec);
                return ll::makeStringError("failed to write temp file: " + tmp.string());
            }
            out.close();
        }

        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::error_code removeEc;
            std::filesystem::remove(path, removeEc);
            ec.clear();
            std::filesystem::rename(tmp, path, ec);
            if (ec) {
                std::error_code cleanEc;
                std::filesystem::remove(tmp, cleanEc);
                return ll::makeStringError("failed to atomically replace file: " + path.string());
            }
        }
        return {};
    }

    ll::Expected<void> TrustStore::load(std::filesystem::path path) {
        std::lock_guard lock(this->mMutex);
        this->mPath = std::move(path);
        this->mPins.clear();

        std::error_code ec;
        if (!std::filesystem::exists(this->mPath, ec))
            return {};

        std::ifstream in(this->mPath, std::ios::binary);
        if (!in)
            return ll::makeStringError("cannot read database sync trust store: " + this->mPath.string());
        std::ostringstream ss;
        ss << in.rdbuf();

        nlohmann::ordered_json json;
        try {
            json = nlohmann::ordered_json::parse(ss.str());
        } catch (std::exception const& e) {
            return ll::makeStringError(std::string("invalid trust store json: ") + e.what());
        }
        if (!json.is_object())
            return ll::makeStringError("trust store root must be a json object");

        for (auto it = json.begin(); it != json.end(); ++it) {
            std::string key = it.key();
            if (key.empty())
                return ll::makeStringError("trust store contains an empty node id key");
            NodeId nodeId = 0;
            auto parsed = std::from_chars(key.data(), key.data() + key.size(), nodeId);
            if (parsed.ec != std::errc() || parsed.ptr != key.data() + key.size() || nodeId == 0)
                return ll::makeStringError("trust store contains an invalid node id: " + key);
            if (!it.value().is_string())
                return ll::makeStringError("trust store public key must be a hex string");
            auto pk = SyncCrypto::fromHex32(it.value().get<std::string>());
            if (!pk.has_value())
                return ll::makeStringError("trust store public key must be 64 hex characters: " + key);
            this->mPins.emplace(nodeId, *pk);
        }
        return {};
    }

    std::optional<std::array<std::uint8_t, 32>> TrustStore::lookup(NodeId nodeId) const {
        std::lock_guard lock(this->mMutex);
        auto it = this->mPins.find(nodeId);
        if (it == this->mPins.end())
            return std::nullopt;
        return it->second;
    }

    ll::Expected<void> TrustStore::saveLocked() const {
        nlohmann::ordered_json json = nlohmann::ordered_json::object();
        for (auto const& [nodeId, pk] : this->mPins)
            json[std::to_string(nodeId)] = SyncCrypto::toHex(pk.data(), pk.size());
        return SyncCrypto::writeFileAtomic(this->mPath, json.dump(4) + "\n");
    }

    bool TrustStore::verifyOrPin(
        NodeId nodeId, std::array<std::uint8_t, 32> const& publicKey, bool allowTofu, bool persist
    ) {
        if (nodeId == 0)
            return false;
        std::lock_guard lock(this->mMutex);
        auto it = this->mPins.find(nodeId);
        if (it != this->mPins.end()) {
            return SyncCrypto::constantTimeEquals(
                std::string_view(reinterpret_cast<char const*>(it->second.data()), it->second.size()),
                std::string_view(reinterpret_cast<char const*>(publicKey.data()), publicKey.size())
            );
        }
        if (!allowTofu || !persist)
            return allowTofu;

        this->mPins.emplace(nodeId, publicKey);
        auto saved = this->saveLocked();
        if (!saved.has_value()) {
            this->mPins.erase(nodeId);
            return false;
        }
        return true;
    }
}
