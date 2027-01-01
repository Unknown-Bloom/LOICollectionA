#include <iomanip>
#include <sstream>
#include <utility>

#include "SandboxRecorder.h"

namespace loic::test {
    namespace {
        std::string escapeString(std::string_view text) {
            std::string out;
            for (char ch : text) {
                if (ch == '"' || ch == '\\')
                    out.push_back('\\');
                if (ch == '\n') {
                    out += "\\n";
                    continue;
                }
                out.push_back(ch);
            }
            return out;
        }

        std::string formatDouble(double value) {
            std::ostringstream stream;
            stream << std::setprecision(17) << value;
            return stream.str();
        }

        std::string formatNodes(std::vector<NodeId> const& nodes) {
            std::string out = "{ ";
            for (std::size_t index = 0; index < nodes.size(); ++index) {
                if (index > 0)
                    out += ", ";
                out += std::to_string(nodes[index]);
            }
            out += " }";
            return out;
        }
    }

    SandboxRecorder::SandboxRecorder(SandboxOptions const& options)
        : mOptions(options), mSandbox(std::make_unique<Sandbox>(this->mOptions)) {}

    Sandbox& SandboxRecorder::sandbox() {
        return *this->mSandbox;
    }

    Sandbox const& SandboxRecorder::sandbox() const {
        return *this->mSandbox;
    }

    SandboxOptions const& SandboxRecorder::options() const noexcept {
        return this->mOptions;
    }

    void SandboxRecorder::record(Operation operation) {
        this->mOperations.push_back(std::move(operation));
    }

    void SandboxRecorder::start() {
        Operation operation;
        operation.type = Operation::Type::Start;
        this->record(std::move(operation));
        this->mSandbox->start();
    }

    void SandboxRecorder::startNode(NodeId id) {
        Operation operation;
        operation.type = Operation::Type::StartNode;
        operation.node = id;
        this->record(std::move(operation));
        this->mSandbox->startNode(id);
    }

    void SandboxRecorder::stopNode(NodeId id) {
        Operation operation;
        operation.type = Operation::Type::StopNode;
        operation.node = id;
        this->record(std::move(operation));
        this->mSandbox->stopNode(id);
    }

    void SandboxRecorder::restartNode(NodeId id) {
        Operation operation;
        operation.type = Operation::Type::RestartNode;
        operation.node = id;
        this->record(std::move(operation));
        this->mSandbox->restartNode(id);
    }

    void SandboxRecorder::runFor(std::int64_t ms) {
        Operation operation;
        operation.type = Operation::Type::RunFor;
        operation.i64 = ms;
        this->record(std::move(operation));
        this->mSandbox->runFor(ms);
    }

    void SandboxRecorder::upsert(
        NodeId id, std::string_view table, std::string_view key,
        std::string_view field, std::string_view value
    ) {
        this->upsertIn(id, "data:test", table, key, field, value);
    }

    void SandboxRecorder::upsertIn(
        NodeId id, std::string_view dataset, std::string_view table,
        std::string_view key, std::string_view field, std::string_view value
    ) {
        Operation operation;
        operation.type = Operation::Type::UpsertIn;
        operation.node = id;
        operation.text1 = std::string(dataset);
        operation.text2 = std::string(table);
        operation.text3 = std::string(key);
        operation.text4 = std::string(field);
        operation.text3 += '\x1f';
        operation.text3 += value;
        this->record(std::move(operation));
        this->mSandbox->upsertIn(id, dataset, table, key, field, value);
    }

    std::optional<std::string> SandboxRecorder::read(
        NodeId id, std::string_view table, std::string_view key, std::string_view field
    ) {
        return this->mSandbox->read(id, table, key, field);
    }

    std::optional<std::string> SandboxRecorder::readIn(
        NodeId id, std::string_view dataset, std::string_view table,
        std::string_view key, std::string_view field
    ) {
        return this->mSandbox->readIn(id, dataset, table, key, field);
    }

    bool SandboxRecorder::trimJournal(
        NodeId id, std::string_view dataset,
        LOICollection::data::sync::OriginId origin,
        LOICollection::data::sync::Seq upTo
    ) {
        Operation operation;
        operation.type = Operation::Type::TrimJournal;
        operation.node = id;
        operation.text1 = std::string(dataset);
        operation.u64 = origin;
        operation.i64 = static_cast<std::int64_t>(upTo);
        this->record(std::move(operation));
        return this->mSandbox->trimJournal(id, dataset, origin, upTo);
    }

    void SandboxRecorder::setLatency(std::int64_t latencyMs) {
        Operation operation;
        operation.type = Operation::Type::SetLatency;
        operation.i64 = latencyMs;
        this->record(std::move(operation));
        this->mSandbox->network().setLatency(latencyMs);
    }

    void SandboxRecorder::setDropRate(double rate) {
        Operation operation;
        operation.type = Operation::Type::SetDropRate;
        operation.rate = rate;
        this->record(std::move(operation));
        this->mSandbox->network().setDropRate(rate);
    }

    void SandboxRecorder::setDuplicateRate(double rate) {
        Operation operation;
        operation.type = Operation::Type::SetDuplicateRate;
        operation.rate = rate;
        this->record(std::move(operation));
        this->mSandbox->network().setDuplicateRate(rate);
    }

    void SandboxRecorder::setReorderRate(double rate) {
        Operation operation;
        operation.type = Operation::Type::SetReorderRate;
        operation.rate = rate;
        this->record(std::move(operation));
        this->mSandbox->network().setReorderRate(rate);
    }

    void SandboxRecorder::partition(std::vector<NodeId> const& a, std::vector<NodeId> const& b) {
        Operation operation;
        operation.type = Operation::Type::Partition;
        operation.nodesA = a;
        operation.nodesB = b;
        this->record(std::move(operation));
        this->mSandbox->network().partition(a, b);
    }

    void SandboxRecorder::heal() {
        Operation operation;
        operation.type = Operation::Type::Heal;
        this->record(std::move(operation));
        this->mSandbox->network().heal();
    }

    void SandboxRecorder::blackhole(NodeId node, bool enabled) {
        Operation operation;
        operation.type = Operation::Type::Blackhole;
        operation.node = node;
        operation.flag = enabled;
        this->record(std::move(operation));
        this->mSandbox->network().blackhole(node, enabled);
    }

    void SandboxRecorder::halfOpen(NodeId node, bool enabled) {
        Operation operation;
        operation.type = Operation::Type::HalfOpen;
        operation.node = node;
        operation.flag = enabled;
        this->record(std::move(operation));
        this->mSandbox->network().halfOpen(node, enabled);
    }

    void SandboxRecorder::resetLink(NodeId first, NodeId second) {
        Operation operation;
        operation.type = Operation::Type::ResetLink;
        operation.node = first;
        operation.other = second;
        this->record(std::move(operation));
        this->mSandbox->network().resetLink(first, second);
    }

    std::string SandboxRecorder::replayScript() const {
        std::ostringstream script;
        script << "#include <gtest/gtest.h>\n";
        script << "#include \"common/data/sync/sandbox/SandboxRecorder.h\"\n\n";
        script << "TEST(SandboxReplayTest, ReplayCapturedScript) {\n";
        script << "    loic::test::SandboxOptions options;\n";
        script << "    options.nodeCount = " << this->mOptions.nodeCount << ";\n";
        script << "    options.seed = " << this->mOptions.seed << "ull;\n";
        script << "    options.strict = " << (this->mOptions.strict ? "true" : "false") << ";\n";
        if (this->mOptions.datasets != std::vector<std::string>{ "data:test" }) {
            script << "    options.datasets = { ";
            for (std::size_t index = 0; index < this->mOptions.datasets.size(); ++index) {
                if (index > 0)
                    script << ", ";
                script << "\"" << escapeString(this->mOptions.datasets[index]) << "\"";
            }
            script << " };\n";
        }
        script << "    loic::test::SandboxRecorder recorder(options);\n";
        for (auto const& operation : this->mOperations) {
            switch (operation.type) {
                case Operation::Type::Start:
                    script << "    recorder.start();\n";
                    break;
                case Operation::Type::StartNode:
                    script << "    recorder.startNode(" << operation.node << ");\n";
                    break;
                case Operation::Type::StopNode:
                    script << "    recorder.stopNode(" << operation.node << ");\n";
                    break;
                case Operation::Type::RestartNode:
                    script << "    recorder.restartNode(" << operation.node << ");\n";
                    break;
                case Operation::Type::RunFor:
                    script << "    recorder.runFor(" << operation.i64 << ");\n";
                    break;
                case Operation::Type::UpsertIn: {
                    auto separator = operation.text3.find('\x1f');
                    auto key = operation.text3.substr(0, separator);
                    auto value = separator == std::string::npos
                        ? std::string{} : operation.text3.substr(separator + 1);
                    script << "    recorder.upsertIn(" << operation.node << ", \""
                           << escapeString(operation.text1) << "\", \""
                           << escapeString(operation.text2) << "\", \""
                           << escapeString(key) << "\", \""
                           << escapeString(operation.text4) << "\", \""
                           << escapeString(value) << "\");\n";
                    break;
                }
                case Operation::Type::TrimJournal:
                    script << "    recorder.trimJournal(" << operation.node << ", \""
                           << escapeString(operation.text1) << "\", " << operation.u64 << ", "
                           << operation.i64 << ");\n";
                    break;
                case Operation::Type::SetLatency:
                    script << "    recorder.setLatency(" << operation.i64 << ");\n";
                    break;
                case Operation::Type::SetDropRate:
                    script << "    recorder.setDropRate(" << formatDouble(operation.rate) << ");\n";
                    break;
                case Operation::Type::SetDuplicateRate:
                    script << "    recorder.setDuplicateRate(" << formatDouble(operation.rate) << ");\n";
                    break;
                case Operation::Type::SetReorderRate:
                    script << "    recorder.setReorderRate(" << formatDouble(operation.rate) << ");\n";
                    break;
                case Operation::Type::Partition:
                    script << "    recorder.partition(" << formatNodes(operation.nodesA) << ", "
                           << formatNodes(operation.nodesB) << ");\n";
                    break;
                case Operation::Type::Heal:
                    script << "    recorder.heal();\n";
                    break;
                case Operation::Type::Blackhole:
                    script << "    recorder.blackhole(" << operation.node << ", "
                           << (operation.flag ? "true" : "false") << ");\n";
                    break;
                case Operation::Type::HalfOpen:
                    script << "    recorder.halfOpen(" << operation.node << ", "
                           << (operation.flag ? "true" : "false") << ");\n";
                    break;
                case Operation::Type::ResetLink:
                    script << "    recorder.resetLink(" << operation.node << ", "
                           << operation.other << ");\n";
                    break;
            }
        }
        script << "    ASSERT_TRUE(recorder.sandbox().waitConverged(120000));\n";
        script << "}\n";
        return script.str();
    }

    std::size_t SandboxRecorder::operationCount() const noexcept {
        return this->mOperations.size();
    }
}
