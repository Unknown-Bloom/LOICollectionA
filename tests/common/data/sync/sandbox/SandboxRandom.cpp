#include <algorithm>

#include "SandboxRandom.h"
#include "SandboxScheduler.h"

namespace loic::test {
    namespace {
        std::uint64_t splitmix64(std::uint64_t& state) {
            std::uint64_t z = (state += 0x9e3779b97f4a7c15ull);
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
            return z ^ (z >> 31);
        }

        std::uint64_t rotl(std::uint64_t value, int shift) {
            return (value << shift) | (value >> (64 - shift));
        }
    }

    SandboxRandom::SandboxRandom(SandboxScheduler& scheduler, std::uint64_t seed)
        : mScheduler(&scheduler) {
        auto state = seed;
        for (auto& word : this->mState)
            word = splitmix64(state);
    }

    std::uint64_t SandboxRandom::nextRaw() {
        auto result = rotl(this->mState[1] * 5, 7) * 9;
        auto t = this->mState[1] << 17;
        this->mState[2] ^= this->mState[0];
        this->mState[3] ^= this->mState[1];
        this->mState[1] ^= this->mState[2];
        this->mState[0] ^= this->mState[3];
        this->mState[2] ^= t;
        this->mState[3] = rotl(this->mState[3], 45);
        return result;
    }

    void SandboxRandom::fillBytes(std::uint8_t* out, std::size_t size) {
        if (this->mScheduler)
            this->mScheduler->requireTask("SandboxRandom::fillBytes");
        if (!out || size == 0)
            return;
        std::size_t index = 0;
        while (index < size) {
            auto value = this->nextRaw();
            for (int byte = 0; byte < 8 && index < size; ++byte)
                out[index++] = static_cast<std::uint8_t>(value >> (byte * 8));
        }
    }

    std::uint64_t SandboxRandom::nextU64() {
        if (this->mScheduler)
            this->mScheduler->requireTask("SandboxRandom::nextU64");
        return this->nextRaw();
    }
}
