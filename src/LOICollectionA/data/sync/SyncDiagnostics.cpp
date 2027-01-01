#include <cstdint>
#include <string>
#include <string_view>

#include "LOICollectionA/data/sync/SyncDiagnostics.h"

namespace LOICollection::data::sync {
    namespace diagnostics_detail {
        void appendEscaped(std::string& out, std::string_view text) {
            static constexpr char digits[] = "0123456789abcdef";
            for (unsigned char c : text) {
                switch (c) {
                    case '"':
                        out += "\\\"";
                        break;
                    case '\\':
                        out += "\\\\";
                        break;
                    case '\b':
                        out += "\\b";
                        break;
                    case '\f':
                        out += "\\f";
                        break;
                    case '\n':
                        out += "\\n";
                        break;
                    case '\r':
                        out += "\\r";
                        break;
                    case '\t':
                        out += "\\t";
                        break;
                    default:
                        if (c < 0x20) {
                            out += "\\u00";
                            out.push_back(digits[c >> 4]);
                            out.push_back(digits[c & 0x0f]);
                        } else {
                            out.push_back(static_cast<char>(c));
                        }
                        break;
                }
            }
        }

        void appendQuoted(std::string& out, std::string_view text) {
            out.push_back('"');
            appendEscaped(out, text);
            out.push_back('"');
        }

        void appendField(std::string& out, bool& first, std::string_view key, std::uint64_t value) {
            if (!first)
                out.push_back(' ');
            first = false;
            out.append(key);
            out.push_back('=');
            out += std::to_string(value);
        }
    }

    std::string renderDiagnosticsText(SyncMetrics const& metrics) {
        using namespace diagnostics_detail;
        std::string out;
        out.reserve(512 + metrics.datasets.size() * 128);
        out += "DatabaseSync diagnostics: ";
        bool first = true;
        appendField(out, first, "applyRows", metrics.applyRows);
        appendField(out, first, "applySkipped", metrics.applySkipped);
        appendField(out, first, "staleRejected", metrics.staleRejected);
        appendField(out, first, "policyRejected", metrics.policyRejected);
        appendField(out, first, "journalTrimmed", metrics.journalTrimmed);
        appendField(out, first, "cellGcRows", metrics.cellGcRows);
        appendField(out, first, "snapshotRowsSent", metrics.snapshotRowsSent);
        appendField(out, first, "snapshotRowsReceived", metrics.snapshotRowsReceived);
        appendField(out, first, "verifyFailures", metrics.verifyFailures);
        appendField(out, first, "rateLimited", metrics.rateLimited);
        appendField(out, first, "digestMismatches", metrics.digestMismatches);
        appendField(out, first, "fenceAcquired", metrics.fenceAcquired);
        appendField(out, first, "fenceRejected", metrics.fenceRejected);
        appendField(out, first, "fenceTimeouts", metrics.fenceTimeouts);
        appendField(out, first, "lastApplyLagMs", static_cast<std::uint64_t>(metrics.lastApplyLagMs));
        appendField(out, first, "lwwOverwrites", metrics.lwwOverwrites);
        appendField(out, first, "snapshotBytesSent", metrics.snapshotBytesSent);
        appendField(out, first, "snapshotBytesReceived", metrics.snapshotBytesReceived);
        appendField(out, first, "repairThrottled", metrics.repairThrottled);

        for (auto const& item : metrics.datasets) {
            out += "\ndataset ";
            out += item.name;
            out += ": applied=" + std::to_string(item.applied);
            out += " floors=" + std::to_string(item.floors);
            out += " journalEntries=" + std::to_string(item.journalEntries);
            out += " cellRows=" + std::to_string(item.cellRows);
            if (!item.appliedVector.empty()) {
                out += " vector=[";
                for (std::size_t i = 0; i < item.appliedVector.size(); ++i) {
                    if (i > 0)
                        out.push_back(',');
                    out += std::to_string(item.appliedVector[i].first);
                    out.push_back(':');
                    out += std::to_string(item.appliedVector[i].second);
                }
                out.push_back(']');
            }
            if (!item.floorVector.empty()) {
                out += " floors=[";
                for (std::size_t i = 0; i < item.floorVector.size(); ++i) {
                    if (i > 0)
                        out.push_back(',');
                    out += std::to_string(item.floorVector[i].first);
                    out.push_back(':');
                    out += std::to_string(item.floorVector[i].second);
                }
                out.push_back(']');
            }
        }
        return out;
    }

    std::string renderDiagnosticsJson(SyncMetrics const& metrics) {
        using namespace diagnostics_detail;
        std::string out;
        out.reserve(640 + metrics.datasets.size() * 160);
        out.push_back('{');
        out += "\"applyRows\":" + std::to_string(metrics.applyRows);
        out += ",\"applySkipped\":" + std::to_string(metrics.applySkipped);
        out += ",\"staleRejected\":" + std::to_string(metrics.staleRejected);
        out += ",\"policyRejected\":" + std::to_string(metrics.policyRejected);
        out += ",\"journalTrimmed\":" + std::to_string(metrics.journalTrimmed);
        out += ",\"cellGcRows\":" + std::to_string(metrics.cellGcRows);
        out += ",\"snapshotRowsSent\":" + std::to_string(metrics.snapshotRowsSent);
        out += ",\"snapshotRowsReceived\":" + std::to_string(metrics.snapshotRowsReceived);
        out += ",\"verifyFailures\":" + std::to_string(metrics.verifyFailures);
        out += ",\"rateLimited\":" + std::to_string(metrics.rateLimited);
        out += ",\"digestMismatches\":" + std::to_string(metrics.digestMismatches);
        out += ",\"fenceAcquired\":" + std::to_string(metrics.fenceAcquired);
        out += ",\"fenceRejected\":" + std::to_string(metrics.fenceRejected);
        out += ",\"fenceTimeouts\":" + std::to_string(metrics.fenceTimeouts);
        out += ",\"lastApplyLagMs\":" + std::to_string(metrics.lastApplyLagMs);
        out += ",\"lwwOverwrites\":" + std::to_string(metrics.lwwOverwrites);
        out += ",\"snapshotBytesSent\":" + std::to_string(metrics.snapshotBytesSent);
        out += ",\"snapshotBytesReceived\":" + std::to_string(metrics.snapshotBytesReceived);
        out += ",\"repairThrottled\":" + std::to_string(metrics.repairThrottled);
        out += ",\"datasets\":[";
        for (std::size_t i = 0; i < metrics.datasets.size(); ++i) {
            auto const& item = metrics.datasets[i];
            if (i > 0)
                out.push_back(',');
            out += "{\"name\":";
            appendQuoted(out, item.name);
            out += ",\"applied\":" + std::to_string(item.applied);
            out += ",\"floors\":" + std::to_string(item.floors);
            out += ",\"journalEntries\":" + std::to_string(item.journalEntries);
            out += ",\"cellRows\":" + std::to_string(item.cellRows);
            out += ",\"appliedVector\":[";
            for (std::size_t j = 0; j < item.appliedVector.size(); ++j) {
                if (j > 0)
                    out.push_back(',');
                out += "{\"origin\":" + std::to_string(item.appliedVector[j].first);
                out += ",\"seq\":" + std::to_string(item.appliedVector[j].second);
                out.push_back('}');
            }
            out += "],\"floorVector\":[";
            for (std::size_t j = 0; j < item.floorVector.size(); ++j) {
                if (j > 0)
                    out.push_back(',');
                out += "{\"origin\":" + std::to_string(item.floorVector[j].first);
                out += ",\"floorSeq\":" + std::to_string(item.floorVector[j].second);
                out.push_back('}');
            }
            out += "]}";
        }
        out += "]}";
        return out;
    }
}
