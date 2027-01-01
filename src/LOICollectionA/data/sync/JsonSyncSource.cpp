#include "LOICollectionA/data/sync/JsonSyncSource.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <SQLiteCpp/SQLiteCpp.h>

#include <ll/api/Expected.h>

#include "LOICollectionA/base/Ownership.h"
#include "LOICollectionA/data/json/JsonStorage.h"
#include "LOICollectionA/data/sqlite/block/BlockStore.h"
#include "LOICollectionA/data/sqlite/block/TypedTable.h"
#include "LOICollectionA/data/sync/IdentityStore.h"
#include "LOICollectionA/data/sync/SyncBatch.h"
#include "LOICollectionA/data/sync/SyncCodec.h"
#include "LOICollectionA/data/sync/SyncRuntime.h"
#include "LOICollectionA/data/sync/SyncTypes.h"

namespace LOICollection::data::sync {
    namespace json_sync_detail {
        constexpr std::int64_t kTagLeaf = 0;
        constexpr std::int64_t kTagArrayItem = 1;
        constexpr std::int64_t kTagSetMember = 2;
        constexpr std::int64_t kTagObject = 3;
        constexpr std::int64_t kTagArray = 4;
        constexpr std::int64_t kTagSet = 5;

        constexpr std::size_t kMaxSlotValueBytes = 1u << 20;
        constexpr std::size_t kMaxSlotKeyBytes = 4096;
        constexpr std::size_t kMaxSlotDepth = 128;
        constexpr std::size_t kFlattenMaxDepth = 64;
        constexpr std::size_t kMaxLogicalFileBytes = 512;
        constexpr std::size_t kMaxBatchRows = 256;
        constexpr std::size_t kMaxBatchBytes = 1u << 20;

        struct FlatSlot {
            std::int64_t tag = 0;
            std::string val;

            [[nodiscard]] bool sameAs(FlatSlot const& other) const noexcept {
                return tag == other.tag && val == other.val;
            }
        };

        using FlatMap = std::map<std::string, FlatSlot>;

        struct MatRow {
            bool tomb = false;
            std::int64_t tag = 0;
            std::string val;
            CellVersion version;
        };

        struct MatNode {
            std::string ptr;
            std::optional<MatRow> self;
            std::map<std::string, MatNode> children;
        };

        struct JsonSlot {
            std::string dataset;
            std::string localRel;
            std::string logicalFile;
            bool isPlayer = false;
            bool isCdk = false;
            std::string uuid;
            std::string encScript;
            std::vector<JsonStorage*> instances;
            FlatMap baseline;
        };

        struct IncomingSlot {
            std::string tbl;
            std::string key;
            bool tomb = false;
            std::int64_t tag = 0;
            std::string val;
            CellVersion version{};
        };

        BlockProp slotIntCell(std::int32_t key, std::int64_t value) {
            BlockProp cell;
            cell.key = key;
            cell.type = PayloadType::Int;
            cell.intValue = value;
            return cell;
        }

        BlockProp slotTextCell(std::int32_t key, std::string value) {
            BlockProp cell;
            cell.key = key;
            cell.type = PayloadType::Text;
            cell.textValue = std::move(value);
            return cell;
        }

        bool isHexChar(char c) noexcept {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }

        int hexValue(char c) noexcept {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return c - 'A' + 10;
        }

        bool isCompChar(unsigned char c) noexcept {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        }

        std::string encodeComp(std::string_view text) {
            static constexpr char kHex[] = "0123456789ABCDEF";
            std::string out;
            out.reserve(text.size());
            for (unsigned char c : text) {
                if (isCompChar(c)) {
                    out.push_back(static_cast<char>(c));
                } else {
                    out.push_back('%');
                    out.push_back(kHex[c >> 4]);
                    out.push_back(kHex[c & 0x0F]);
                }
            }
            return out;
        }

        std::string percentEncode(std::string_view text) {
            static constexpr char kHex[] = "0123456789ABCDEF";
            std::string out;
            out.reserve(text.size());
            for (unsigned char c : text) {
                bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
                if (alnum) {
                    out.push_back(static_cast<char>(c));
                } else {
                    out.push_back('%');
                    out.push_back(kHex[c >> 4]);
                    out.push_back(kHex[c & 0x0F]);
                }
            }
            return out;
        }

        std::optional<std::string> decodeComp(std::string_view enc) {
            std::string out;
            out.reserve(enc.size());
            for (std::size_t i = 0; i < enc.size();) {
                unsigned char c = static_cast<unsigned char>(enc[i]);
                if (c == '%') {
                    if (i + 2 >= enc.size() || !isHexChar(enc[i + 1]) || !isHexChar(enc[i + 2]))
                        return std::nullopt;
                    char decoded = static_cast<char>((hexValue(enc[i + 1]) << 4) | hexValue(enc[i + 2]));
                    out.push_back(decoded);
                    i += 3;
                    continue;
                }
                if (!isCompChar(c))
                    return std::nullopt;
                out.push_back(static_cast<char>(c));
                ++i;
            }
            return out;
        }

        bool validIdText(std::string const& text) {
            return !text.empty() && text.size() <= 128
                && text.find('\0') == std::string::npos
                && text.find('/') == std::string::npos
                && text.find('\\') == std::string::npos;
        }

        bool isValidUtf8(std::string_view text) noexcept {
            std::size_t i = 0;
            std::size_t n = text.size();
            while (i < n) {
                unsigned char c = static_cast<unsigned char>(text[i]);
                if (c < 0x80) {
                    ++i;
                    continue;
                }
                std::size_t need = 0;
                unsigned int code = 0;
                if ((c & 0xE0) == 0xC0) {
                    need = 1;
                    code = c & 0x1F;
                    if (code < 2) return false;
                } else if ((c & 0xF0) == 0xE0) {
                    need = 2;
                    code = c & 0x0F;
                } else if ((c & 0xF8) == 0xF0) {
                    need = 3;
                    code = c & 0x07;
                    if (code > 4) return false;
                } else {
                    return false;
                }
                if (i + need >= n) return false;
                for (std::size_t k = 1; k <= need; ++k) {
                    unsigned char cont = static_cast<unsigned char>(text[i + k]);
                    if ((cont & 0xC0) != 0x80)
                        return false;
                    code = (code << 6) | (cont & 0x3F);
                }
                if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
                    return false;
                if (need == 2 && code < 0x800)
                    return false;
                if (need == 3 && code < 0x10000)
                    return false;
                i += need + 1;
            }
            return true;
        }

        bool validEncSegment(std::string_view enc, std::string* decodedOut = {}) {
            if (enc.empty() || enc.size() > 384)
                return false;
            auto decoded = decodeComp(enc);
            if (!decoded.has_value() || !validIdText(*decoded))
                return false;
            if (decodedOut)
                *decodedOut = std::move(*decoded);
            return true;
        }

        bool extractScriptEnc(std::string_view fileName, std::string& encOut) {
            if (!fileName.starts_with("script-") || !fileName.ends_with(".json"))
                return false;
            if (fileName.size() <= 12)
                return false;
            std::string_view enc = fileName.substr(7, fileName.size() - 12);
            if (!validEncSegment(enc))
                return false;
            encOut.assign(enc);
            return true;
        }

        bool validScriptLogical(std::string_view logical) {
            if (!logical.starts_with("storage/"))
                return false;
            std::string enc;
            return extractScriptEnc(logical.substr(8), enc);
        }

        bool validOwnerSegment(std::string_view owner, std::string* xuidOut, std::string* uuidOut) {
            if (owner.starts_with("x-")) {
                std::string xuid;
                if (!validEncSegment(owner.substr(2), &xuid))
                    return false;
                if (xuidOut)
                    *xuidOut = std::move(xuid);
                return true;
            }
            if (owner.starts_with("l-")) {
                std::string_view rest = owner.substr(2);
                std::size_t dash = rest.find('-');
                if (dash == std::string_view::npos || dash == 0 || dash > 20)
                    return false;
                std::string_view digits = rest.substr(0, dash);
                for (char c : digits)
                    if (c < '0' || c > '9')
                        return false;
                std::string uuid;
                if (!validEncSegment(rest.substr(dash + 1), &uuid))
                    return false;
                if (uuidOut)
                    *uuidOut = std::move(uuid);
                return true;
            }
            return false;
        }

        bool validLogicalFile(std::string_view dataset, std::string_view logical) {
            if (logical.empty() || logical.size() > kMaxLogicalFileBytes)
                return false;
            if (logical.find('\0') != std::string_view::npos || !isValidUtf8(logical))
                return false;
            if (dataset == "json:cdk")
                return logical == "cdk.json";
            if (dataset == "json:notice")
                return logical == "notice.json";
            if (dataset == "json:script")
                return validScriptLogical(logical);
            if (dataset == "json:playerdata") {
                if (!logical.starts_with("playerdata/"))
                    return false;
                std::string_view rest = logical.substr(11);
                std::size_t slash = rest.find('/');
                if (slash == std::string_view::npos)
                    return false;
                std::string enc;
                if (!extractScriptEnc(rest.substr(slash + 1), enc))
                    return false;
                return validOwnerSegment(rest.substr(0, slash), {}, {});
            }
            return false;
        }

        bool validSlotKey(std::string_view key) {
            if (key.size() > kMaxSlotKeyBytes)
                return false;
            if (key.find('\0') != std::string_view::npos || !isValidUtf8(key))
                return false;
            if (key.empty())
                return true;
            if (key.front() != '/')
                return false;
            std::size_t slashes = static_cast<std::size_t>(std::count(key.begin(), key.end(), '/'));
            return slashes <= kMaxSlotDepth;
        }

        std::string escapeToken(std::string_view token) {
            std::string out;
            out.reserve(token.size());
            for (char c : token) {
                if (c == '~') out += "~0";
                else if (c == '/') out += "~1";
                else out.push_back(c);
            }
            return out;
        }

        std::string unescapeToken(std::string_view token) {
            std::string out;
            out.reserve(token.size());
            for (std::size_t i = 0; i < token.size(); ++i) {
                char c = token[i];
                if (c == '~' && i + 1 < token.size()) {
                    if (token[i + 1] == '0') {
                        out.push_back('~');
                        ++i;
                        continue;
                    }
                    if (token[i + 1] == '1') {
                        out.push_back('/');
                        ++i;
                        continue;
                    }
                }
                out.push_back(c);
            }
            return out;
        }

        bool parseDump(nlohmann::ordered_json const& value, std::string& out) {
            try {
                out = value.dump();
                return true;
            } catch (const std::exception&) {
                return false;
            }
        }

        void flattenValue(
            nlohmann::ordered_json const& value, std::string const& ptr,
            bool cdkSets, FlatMap& out, int depth
        ) {
            if (depth >= static_cast<int>(kFlattenMaxDepth)) {
                std::string dumped;
                if (parseDump(value, dumped) && dumped.size() <= kMaxSlotValueBytes)
                    out[ptr] = FlatSlot{ kTagLeaf, std::move(dumped) };
                return;
            }

            if (value.is_object()) {
                bool entryParent = !ptr.empty() && ptr.front() == '/' && ptr.find('/', 1) == std::string::npos;
                out[ptr] = FlatSlot{ kTagObject, {} };
                for (auto it = value.begin(); it != value.end(); ++it) {
                    std::string childPtr = ptr + "/" + escapeToken(it.key());
                    if (cdkSets && entryParent && (it.key() == "player" || it.key() == "player_xuid")
                        && it.value().is_array()) {
                        out[childPtr] = FlatSlot{ kTagSet, {} };
                        for (auto const& elem : it.value()) {
                            std::string raw;
                            if (elem.is_string()) {
                                raw = elem.get<std::string>();
                            } else if (!parseDump(elem, raw)) {
                                continue;
                            }
                            if (raw.empty())
                                continue;
                            std::string valDumped;
                            if (!parseDump(elem, valDumped) || valDumped.size() > kMaxSlotValueBytes)
                                continue;
                            std::string memberKey = childPtr + "/" + percentEncode(raw);
                            if (memberKey.size() <= kMaxSlotKeyBytes)
                                out[memberKey] = FlatSlot{ kTagSetMember, std::move(valDumped) };
                        }
                        continue;
                    }
                    if (childPtr.size() <= kMaxSlotKeyBytes)
                        flattenValue(it.value(), childPtr, cdkSets, out, depth + 1);
                }
                return;
            }

            if (value.is_array()) {
                out[ptr] = FlatSlot{ kTagArray, {} };
                for (std::size_t i = 0; i < value.size(); ++i) {
                    std::string itemDumped;
                    if (!parseDump(value[i], itemDumped) || itemDumped.size() > kMaxSlotValueBytes)
                        continue;
                    std::string itemPtr = ptr + "/" + std::to_string(i);
                    if (itemPtr.size() <= kMaxSlotKeyBytes)
                        out[std::move(itemPtr)] = FlatSlot{ kTagArrayItem, std::move(itemDumped) };
                }
                return;
            }

            std::string dumped;
            if (parseDump(value, dumped) && dumped.size() <= kMaxSlotValueBytes)
                out[ptr] = FlatSlot{ kTagLeaf, std::move(dumped) };
        }

        FlatMap flattenJson(nlohmann::ordered_json const& json, bool isCdk) {
            FlatMap out;
            flattenValue(json, "", isCdk, out, 0);
            return out;
        }

        std::optional<nlohmann::ordered_json> parseJsonText(std::string const& text) {
            if (text.empty() || text.size() > kMaxSlotValueBytes)
                return std::nullopt;
            auto parsed = nlohmann::ordered_json::parse(text, {}, false);
            if (parsed.is_discarded())
                return std::nullopt;
            return parsed;
        }

        std::optional<std::uint64_t> parseIndex(std::string_view seg) {
            if (seg.empty())
                return std::nullopt;
            std::uint64_t value = 0;
            auto [ptr, ec] = std::from_chars(seg.data(), seg.data() + seg.size(), value);
            if (ec != std::errc() || ptr != seg.data() + seg.size())
                return std::nullopt;
            return value;
        }

        std::int64_t inferContainerKind(
            std::vector<std::tuple<std::string, std::int64_t, nlohmann::ordered_json>> const& kids
        ) {
            bool anySet = false;
            bool allItems = !kids.empty();
            for (auto const& kid : kids) {
                if (std::get<1>(kid) == kTagSetMember) anySet = true;
                if (std::get<1>(kid) != kTagArrayItem) allItems = false;
            }
            if (anySet) return kTagSet;
            if (allItems) return kTagArray;
            return kTagObject;
        }

        nlohmann::ordered_json assembleContainer(
            std::int64_t kind,
            std::vector<std::tuple<std::string, std::int64_t, nlohmann::ordered_json>> const& kids
        ) {
            if (kind == kTagSet) {
                std::map<std::string, nlohmann::ordered_json> unique;
                for (auto const& kid : kids) {
                    if (std::get<1>(kid) != kTagSetMember)
                        continue;
                    std::string key;
                    if (parseDump(std::get<2>(kid), key))
                        unique[std::move(key)] = std::get<2>(kid);
                }
                nlohmann::ordered_json arr = nlohmann::ordered_json::array();
                for (auto const& [key, value] : unique)
                    arr.push_back(value);
                return arr;
            }

            if (kind == kTagArray) {
                std::vector<std::tuple<std::uint64_t, std::string, nlohmann::ordered_json>> items;
                for (auto const& kid : kids) {
                    if (std::get<1>(kid) != kTagArrayItem)
                        continue;
                    auto index = parseIndex(std::get<0>(kid));
                    if (!index.has_value())
                        continue;
                    items.emplace_back(*index, std::get<0>(kid), std::get<2>(kid));
                }
                std::sort(items.begin(), items.end(), [](auto const& a, auto const& b) {
                    if (std::get<0>(a) != std::get<0>(b))
                        return std::get<0>(a) < std::get<0>(b);
                    return std::get<1>(a) < std::get<1>(b);
                });
                nlohmann::ordered_json arr = nlohmann::ordered_json::array();
                for (auto& item : items)
                    arr.push_back(std::move(std::get<2>(item)));
                return arr;
            }

            nlohmann::ordered_json obj = nlohmann::ordered_json::object();
            for (auto const& kid : kids)
                obj[unescapeToken(std::get<0>(kid))] = std::get<2>(kid);
            return obj;
        }

        std::optional<nlohmann::ordered_json> evalNode(
            MatNode const& node, std::optional<CellVersion> const& parentBarrier
        ) {
            MatRow const* selfRow{};
            if (node.self.has_value() && (!parentBarrier.has_value() || node.self->version > *parentBarrier))
                selfRow = &*node.self;

            std::optional<CellVersion> barrier = parentBarrier;
            bool selfLeafish = selfRow && (selfRow->tomb || selfRow->tag <= kTagSetMember);
            if (selfLeafish)
                barrier = selfRow->version;

            std::vector<std::tuple<std::string, std::int64_t, nlohmann::ordered_json>> kids;
            for (auto const& [seg, child] : node.children) {
                auto value = evalNode(child, barrier);
                if (!value.has_value())
                    continue;
                std::int64_t tag = kTagObject;
                if (child.self.has_value() && (!barrier.has_value() || child.self->version > *barrier))
                    tag = child.self->tag;
                kids.emplace_back(seg, tag, std::move(*value));
            }

            if (selfLeafish && kids.empty()) {
                if (selfRow->tomb)
                    return std::nullopt;
                return parseJsonText(selfRow->val);
            }

            if (selfRow && !selfLeafish && selfRow->tag >= kTagObject)
                return assembleContainer(selfRow->tag, kids);

            if (kids.empty())
                return std::nullopt;

            return assembleContainer(inferContainerKind(kids), kids);
        }

        std::string hlcText(Hlc hlc) {
            return std::to_string(hlc.wall) + ":" + std::to_string(hlc.logic);
        }

        bool parseHlcText(std::string_view text, Hlc& out) {
            auto pos = text.find(':');
            if (pos == std::string_view::npos)
                return false;
            std::int64_t wall = 0;
            std::uint32_t logic = 0;
            auto wallView = text.substr(0, pos);
            auto logicView = text.substr(pos + 1);
            auto [wPtr, wEc] = std::from_chars(wallView.data(), wallView.data() + wallView.size(), wall);
            auto [lPtr, lEc] = std::from_chars(logicView.data(), logicView.data() + logicView.size(), logic);
            if (wEc != std::errc() || lEc != std::errc() || wPtr != wallView.data() + wallView.size()
                || lPtr != logicView.data() + logicView.size())
                return false;
            out = Hlc{ wall, logic };
            return true;
        }

        std::optional<nlohmann::ordered_json> readDiskJson(std::filesystem::path const& path) {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec) || ec)
                return std::nullopt;
            if (std::filesystem::file_size(path, ec) > kMaxSlotValueBytes * 16 || ec)
                return std::nullopt;
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open())
                return std::nullopt;
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return parseJsonText(text);
        }

        ll::Expected<void> writeDiskJson(std::filesystem::path const& path, nlohmann::ordered_json const& json) {
            std::string text;
            try {
                text = json.dump(4);
            } catch (const std::exception& e) {
                return ll::makeStringError(std::string("json serialize failed: ") + e.what());
            }

            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec)
                return ll::makeErrorCodeError(ec);

            static std::atomic<std::uint64_t> seqCounter{ 0 };
            auto tmp = path;
            tmp += ".tmp";
            tmp += std::to_string(seqCounter.fetch_add(1, std::memory_order_relaxed));
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out.is_open())
                    return ll::makeStringError("failed to open temp json file");
                out.write(text.data(), static_cast<std::streamsize>(text.size()));
                out.flush();
                if (!out.good()) {
                    out.close();
                    std::error_code cleanEc;
                    std::filesystem::remove(tmp, cleanEc);
                    return ll::makeStringError("failed to write temp json file");
                }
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
                    return ll::makeErrorCodeError(ec);
                }
            }
            return {};
        }

        std::string compactionFloorKey(OriginId origin) {
            return "floor:" + std::to_string(origin);
        }

        std::string compactionFloorText(Seq seq, Hlc hlc) {
            return std::to_string(seq) + ":" + std::to_string(hlc.wall) + ":" + std::to_string(hlc.logic);
        }

        std::optional<CompactionFloor> parseCompactionFloor(
            std::string const& key, std::string const& value
        ) {
            if (!key.starts_with("floor:"))
                return std::nullopt;
            CompactionFloor floor;
            auto originText = std::string_view(key).substr(6);
            auto [originPtr, originEc] = std::from_chars(
                originText.data(), originText.data() + originText.size(), floor.origin
            );
            if (originEc != std::errc() || originPtr != originText.data() + originText.size())
                return std::nullopt;
            std::string_view rest(value);
            auto first = rest.find(':');
            if (first == std::string_view::npos)
                return std::nullopt;
            auto second = rest.find(':', first + 1);
            if (second == std::string_view::npos)
                return std::nullopt;
            auto seqPart = rest.substr(0, first);
            auto wallPart = rest.substr(first + 1, second - first - 1);
            auto logicPart = rest.substr(second + 1);
            std::uint32_t logic = 0;
            auto [seqPtr, seqEc] = std::from_chars(
                seqPart.data(), seqPart.data() + seqPart.size(), floor.seq
            );
            auto [wallPtr, wallEc] = std::from_chars(
                wallPart.data(), wallPart.data() + wallPart.size(), floor.hlc.wall
            );
            auto [logicPtr, logicEc] = std::from_chars(
                logicPart.data(), logicPart.data() + logicPart.size(), logic
            );
            if (seqEc != std::errc() || seqPtr != seqPart.data() + seqPart.size()
                || wallEc != std::errc() || wallPtr != wallPart.data() + wallPart.size()
                || logicEc != std::errc() || logicPtr != logicPart.data() + logicPart.size())
                return std::nullopt;
            floor.hlc.logic = logic;
            return floor;
        }

        std::string encodeSnapshotCursor(std::string_view table, std::string_view key) {
            std::string out = std::to_string(table.size());
            out.push_back(':');
            out.append(table);
            out.append(key);
            return out;
        }

        bool decodeSnapshotCursor(
            std::string const& cursor, std::string& table, std::string& key
        ) {
            auto colon = cursor.find(':');
            if (colon == std::string::npos || colon == 0 || colon > 10)
                return false;
            std::size_t len = 0;
            auto [ptr, ec] = std::from_chars(
                cursor.data(), cursor.data() + colon, len
            );
            if (ec != std::errc() || ptr != cursor.data() + colon)
                return false;
            if (cursor.size() < colon + 1 + len)
                return false;
            table = cursor.substr(colon + 1, len);
            key = cursor.substr(colon + 1 + len);
            return true;
        }

        class JsonSyncEngine {
        public:
            JsonSyncEngine() = default;

            ll::Expected<void> open(std::filesystem::path const& dbPath, std::filesystem::path dataDir) {
                std::lock_guard lock(this->mMutex);
                try {
                    std::error_code ec;
                    std::filesystem::create_directories(dbPath.parent_path(), ec);
                    this->mDb = makeOwned<SQLite::Database>(
                        dbPath.string().c_str(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE
                    );
                    this->mDb->setBusyTimeout(5000);
                    this->mDb->tryExec("PRAGMA journal_mode = WAL;");
                    this->mDb->tryExec("PRAGMA synchronous = NORMAL;");

                    constexpr char const* kDdl[] = {
                        "CREATE TABLE IF NOT EXISTS js_cells("
                        "ds TEXT NOT NULL,tbl TEXT NOT NULL,key TEXT NOT NULL,"
                        "tomb INTEGER NOT NULL,tag INTEGER NOT NULL,val TEXT NOT NULL,"
                        "wall INTEGER NOT NULL,logic INTEGER NOT NULL,node INTEGER NOT NULL,"
                        "fence INTEGER NOT NULL DEFAULT 0,"
                        "PRIMARY KEY(ds,tbl,key)) WITHOUT ROWID",
                        "CREATE TABLE IF NOT EXISTS js_journal("
                        "ds TEXT NOT NULL,origin INTEGER NOT NULL,seq INTEGER NOT NULL,"
                        "hlc_wall INTEGER NOT NULL,hlc_logic INTEGER NOT NULL,payload BLOB NOT NULL,"
                        "PRIMARY KEY(ds,origin,seq)) WITHOUT ROWID",
                        "CREATE TABLE IF NOT EXISTS js_applied("
                        "ds TEXT NOT NULL,origin INTEGER NOT NULL,seq INTEGER NOT NULL,"
                        "PRIMARY KEY(ds,origin)) WITHOUT ROWID",
                        "CREATE TABLE IF NOT EXISTS js_state("
                        "ds TEXT NOT NULL,key TEXT NOT NULL,value TEXT NOT NULL,"
                        "PRIMARY KEY(ds,key)) WITHOUT ROWID"
                    };
                    for (auto sql : kDdl)
                        this->mDb->exec(sql);
                } catch (SQLite::Exception const& e) {
                    this->mDb.reset();
                    return ll::makeStringError(std::string("open json sync db failed: ") + e.what());
                }

                this->mDataDir = std::move(dataDir);
                this->mNodeId = SyncRuntime::getInstance().config().nodeId;
                if (this->mNodeId == 0)
                    this->mNodeId = 1;
                return {};
            }

            void close() {
                std::lock_guard lock(this->mMutex);
                this->mBindings.clear();
                this->mSlots.clear();
                this->mStates.clear();
                this->mDatasetNames.clear();
                this->mDb.reset();
                this->mDataDir.clear();
            }

            std::vector<std::string> datasetNames() const {
                std::lock_guard lock(this->mMutex);
                return this->mDatasetNames;
            }

            void prepareDataset(DatasetState& dataset) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return;

                auto nodeId = SyncRuntime::getInstance().config().nodeId;
                if (nodeId != 0)
                    this->mNodeId = nodeId;

                if (std::find(this->mDatasetNames.begin(), this->mDatasetNames.end(), dataset.name)
                    == this->mDatasetNames.end())
                    this->mDatasetNames.push_back(dataset.name);
                this->mStates[dataset.name] = &dataset;

                try {
                    SQLite::Statement q(*this->mDb, "SELECT value FROM js_state WHERE ds=? AND key='hlc'");
                    q.bind(1, dataset.name);
                    while (q.executeStep()) {
                        Hlc hlc;
                        if (parseHlcText(q.getColumn(0).getString(), hlc))
                            dataset.hlc.reset(hlc);
                    }
                    dataset.lastSeq = this->readAppliedLocked(dataset.name, this->mNodeId);
                    dataset.baselineReady = this->stateValueLocked(dataset.name, "baseline_ready").value_or("") == "1";
                } catch (SQLite::Exception const&) {
                }
            }

            ll::Expected<void> initialize(DatasetState& dataset) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                if (!isSupportedDatasetName(dataset.name))
                    return {};

                std::map<std::string, nlohmann::ordered_json> candidates;

                for (auto const& [key, slot] : this->mSlots) {
                    if (key.first != dataset.name || slot->instances.empty())
                        continue;
                    auto json = slot->instances.front()->get();
                    if (slot->isPlayer) {
                        std::string tbl = this->logicalForPlayerLocked(slot->uuid, slot->encScript);
                        candidates[logicalKeyOf(tbl)] = json;
                    } else {
                        candidates[logicalKeyOf(slot->localRel)] = std::move(json);
                    }
                }

                if (dataset.name == "json:script") {
                    this->collectScriptDiskFiles(candidates);
                } else if (dataset.name == "json:playerdata") {
                    this->collectPlayerDiskFiles(candidates);
                }

                for (auto const& [localKey, json] : candidates) {
                    std::string tbl = this->logicalFromLocalKeyLocked(dataset.name, localKey);
                    if (!validLogicalFile(dataset.name, tbl))
                        continue;

                    auto slot = this->getOrCreateSlotLocked(dataset.name, localKey);
                    slot->logicalFile = tbl;

                    if (this->stateValueLocked(dataset.name, "baseline:" + tbl).value_or("") == "1") {
                        if (slot->instances.empty())
                            slot->baseline = flattenJson(json, slot->isCdk);
                        continue;
                    }

                    FlatMap flat = flattenJson(json, slot->isCdk);
                    std::map<std::string, bool> existing;
                    try {
                        SQLite::Statement q(
                            *this->mDb, "SELECT key,tomb FROM js_cells WHERE ds=? AND tbl=?"
                        );
                        q.bind(1, dataset.name);
                        q.bind(2, tbl);
                        while (q.executeStep())
                            existing[q.getColumn(0).getString()] = q.getColumn(1).getInt() != 0;
                    } catch (SQLite::Exception const& e) {
                        return ll::makeStringError(std::string("json baseline query failed: ") + e.what());
                    }

                    std::vector<RowChange> rows;
                    for (auto const& [key, entry] : flat) {
                        auto it = existing.find(key);
                        if (it != existing.end() && !it->second)
                            continue;
                        rows.push_back(makeUpsertRow(tbl, key, entry.tag, entry.val));
                    }

                    auto written = this->commitLocalRowsLocked(dataset, rows, false);
                    if (!written.has_value())
                        return ll::forwardError(written.error());

                    auto flagged = this->writeStateLocked(dataset.name, "baseline:" + tbl, "1");
                    if (!flagged.has_value())
                        return ll::forwardError(flagged.error());

                    this->projectTableLocked(dataset, tbl);
                }

                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "INSERT INTO js_state(ds,key,value) VALUES(?,'baseline_ready','1')"
                        " ON CONFLICT(ds,key) DO UPDATE SET value='1'"
                    );
                    q.bind(1, dataset.name);
                    q.exec();
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json baseline state failed: ") + e.what());
                }
                {
                    std::lock_guard stateLock(dataset.mutex);
                    dataset.baselineReady = true;
                }
                return {};
            }

            ll::Expected<void> claim(
                DatasetState& dataset, std::string const& xuid, std::string const& localUuid
            ) {
                if (dataset.name != "json:playerdata" || xuid.empty() || localUuid.empty())
                    return {};

                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");

                std::string xPrefix = "playerdata/x-" + encodeComp(xuid) + "/";
                std::string lPrefix = "playerdata/l-" + std::to_string(this->mNodeId) + "-"
                    + encodeComp(localUuid) + "/";

                std::vector<std::string> xTables;
                std::vector<std::string> lTables;
                try {
                    this->collectTablesWithPrefixLocked(dataset.name, xPrefix, xTables);
                    this->collectTablesWithPrefixLocked(dataset.name, lPrefix, lTables);
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json claim query failed: ") + e.what());
                }

                std::set<std::string> encScripts;
                for (auto const& tbl : xTables) {
                    std::string enc;
                    if (extractScriptEnc(tbl.substr(tbl.find_last_of('/') + 1), enc))
                        encScripts.insert(std::move(enc));
                }
                for (auto const& tbl : lTables) {
                    std::string enc;
                    if (extractScriptEnc(tbl.substr(tbl.find_last_of('/') + 1), enc))
                        encScripts.insert(std::move(enc));
                }
                for (auto const& [key, slot] : this->mSlots) {
                    if (key.first != dataset.name || !slot->isPlayer || slot->uuid != localUuid)
                        continue;
                    if (!slot->encScript.empty())
                        encScripts.insert(slot->encScript);
                }

                for (auto const& encScript : encScripts) {
                    std::string xTbl = "playerdata/x-" + encodeComp(xuid) + "/script-" + encScript + ".json";
                    std::string lTbl = lPrefix + "script-" + encScript + ".json";
                    std::string localRel = "playerdata/player-" + encodeComp(localUuid)
                        + "/script-" + encScript + ".json";
                    std::filesystem::path targetPath = this->mDataDir / "script"
                        / std::filesystem::path(localRel);

                    nlohmann::ordered_json merged = nlohmann::ordered_json::object();
                    auto slot = this->getOrCreateSlotLocked(dataset.name, localRel);
                    if (!slot->instances.empty()) {
                        auto cur = slot->instances.front()->get();
                        if (cur.is_object())
                            merged = std::move(cur);
                    } else if (auto disk = readDiskJson(targetPath); disk.has_value() && disk->is_object()) {
                        merged = std::move(*disk);
                    }

                    auto lMat = this->materializeTableLocked(dataset.name, lTbl);
                    if (lMat.has_value() && lMat->is_object())
                        for (auto it = lMat->begin(); it != lMat->end(); ++it)
                            merged[it.key()] = it.value();

                    auto xMat = this->materializeTableLocked(dataset.name, xTbl);
                    if (xMat.has_value() && xMat->is_object())
                        for (auto it = xMat->begin(); it != xMat->end(); ++it)
                            merged[it.key()] = it.value();

                    FlatMap mergedFlat = flattenJson(merged, false);
                    FlatMap currentCellsFlat = this->cellsFlatMapLocked(dataset.name, xTbl);
                    std::vector<RowChange> rows = diffFlatMaps(xTbl, currentCellsFlat, mergedFlat);

                    if (lTbl != xTbl) {
                        for (auto const& tbl : lTables) {
                            if (tbl != lTbl)
                                continue;
                            FlatMap lCells = this->cellsFlatMapLocked(dataset.name, tbl);
                            for (auto const& [key, entry] : lCells) {
                                (void)entry;
                                rows.push_back(makeDeleteRow(tbl, key));
                            }
                        }
                    }

                    auto written = this->commitLocalRowsLocked(dataset, rows);
                    if (!written.has_value())
                        return ll::forwardError(written.error());

                    auto saved = writeDiskJson(targetPath, merged);
                    if (!saved.has_value())
                        return ll::forwardError(saved.error());

                    auto instances = slot->instances;
                    for (auto* inst : instances) {
                        if (!inst)
                            continue;
                        auto w = inst->writeSynced(merged);
                        if (!w.has_value())
                            SyncRuntime::getInstance().logWarn(
                                "DatabaseSync failed to update claimed json file: " + w.error().message()
                            );
                    }

                    slot->logicalFile = xTbl;
                    slot->baseline = std::move(mergedFlat);
                }

                return {};
            }

            ll::Expected<Seq> readApplied(DatasetState& dataset, OriginId origin) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    return this->readAppliedLocked(dataset.name, origin);
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json readApplied failed: ") + e.what());
                }
            }

            ll::Expected<std::vector<std::pair<OriginId, Seq>>> listApplied(DatasetState& dataset) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                std::vector<std::pair<OriginId, Seq>> out;
                try {
                    SQLite::Statement q(*this->mDb, "SELECT origin,seq FROM js_applied WHERE ds=?");
                    q.bind(1, dataset.name);
                    while (q.executeStep()) {
                        out.emplace_back(
                            static_cast<OriginId>(q.getColumn(0).getInt64()),
                            static_cast<Seq>(q.getColumn(1).getInt64())
                        );
                    }
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json listApplied failed: ") + e.what());
                }
                return out;
            }

            ll::Expected<void> writeAppliedBatch(
                DatasetState& dataset, std::vector<std::pair<OriginId, Seq>> const& applied
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    SQLite::Transaction txn(*this->mDb);
                    SQLite::Statement upsert(
                        *this->mDb,
                        "INSERT INTO js_applied(ds,origin,seq) VALUES(?,?,?)"
                        " ON CONFLICT(ds,origin) DO UPDATE SET seq=MAX(seq,excluded.seq)"
                    );
                    Seq ownSeq = 0;
                    bool ownFound = false;
                    for (auto const& [origin, seq] : applied) {
                        upsert.reset();
                        upsert.clearBindings();
                        upsert.bind(1, dataset.name);
                        upsert.bind(2, static_cast<long long>(origin));
                        upsert.bind(3, static_cast<long long>(seq));
                        upsert.exec();
                        if (origin == this->mNodeId) {
                            ownSeq = std::max(ownSeq, seq);
                            ownFound = true;
                        }
                    }
                    txn.commit();
                    if (ownFound) {
                        std::lock_guard stateLock(dataset.mutex);
                        dataset.lastSeq = std::max(dataset.lastSeq, ownSeq);
                    }
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json writeAppliedBatch failed: ") + e.what());
                }
                return {};
            }

            ll::Expected<std::vector<ChangeSet>> readJournal(
                DatasetState& dataset, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                if (limit == 0)
                    limit = 1;
                std::vector<ChangeSet> out;
                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT payload FROM js_journal"
                        " WHERE ds=? AND origin=? AND seq>=? AND seq<=? ORDER BY seq LIMIT ?"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, static_cast<long long>(origin));
                    q.bind(3, static_cast<long long>(fromSeq));
                    q.bind(4, static_cast<long long>(toSeq));
                    q.bind(5, static_cast<long long>(limit));
                    while (q.executeStep()) {
                        auto const& col = q.getColumn(0);
                        auto size = static_cast<std::size_t>(col.getBytes());
                        auto const* data = static_cast<char const*>(col.getBlob());
                        auto decoded = decodeChangeSet(std::string_view(data ? data : "", size));
                        if (!decoded.has_value())
                            return ll::makeStringError("json journal decode failed: " + decoded.error().message());
                        out.push_back(std::move(*decoded));
                    }
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json readJournal failed: ") + e.what());
                }
                return out;
            }

            std::vector<CompactionFloor> floorsLocked(std::string const& ds) const {
                std::vector<CompactionFloor> out;
                SQLite::Statement q(
                    *this->mDb, "SELECT key,value FROM js_state WHERE ds=? AND substr(key,1,6)='floor:'"
                );
                q.bind(1, ds);
                while (q.executeStep()) {
                    auto parsed = parseCompactionFloor(
                        q.getColumn(0).getString(), q.getColumn(1).getString()
                    );
                    if (parsed.has_value())
                        out.push_back(*parsed);
                }
                return out;
            }

            std::optional<CompactionFloor> floorLocked(std::string const& ds, OriginId origin) const {
                auto value = this->stateValueLocked(ds, compactionFloorKey(origin));
                if (!value.has_value())
                    return std::nullopt;
                return parseCompactionFloor(compactionFloorKey(origin), *value);
            }

            ll::Expected<std::vector<JournalExtent>> journalExtents(DatasetState& dataset) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                std::vector<JournalExtent> out;
                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT origin,MIN(seq),MAX(seq) FROM js_journal WHERE ds=? GROUP BY origin"
                    );
                    q.bind(1, dataset.name);
                    while (q.executeStep()) {
                        JournalExtent extent;
                        extent.origin = static_cast<OriginId>(q.getColumn(0).getInt64());
                        extent.minSeq = static_cast<Seq>(q.getColumn(1).getInt64());
                        extent.maxSeq = static_cast<Seq>(q.getColumn(2).getInt64());
                        out.push_back(extent);
                    }
                    for (auto const& floor : this->floorsLocked(dataset.name)) {
                        bool matched = false;
                        for (auto& extent : out) {
                            if (extent.origin != floor.origin)
                                continue;
                            extent.floorSeq = floor.seq;
                            extent.floorHlc = floor.hlc;
                            matched = true;
                            break;
                        }
                        if (!matched) {
                            JournalExtent extent;
                            extent.origin = floor.origin;
                            extent.floorSeq = floor.seq;
                            extent.floorHlc = floor.hlc;
                            out.push_back(extent);
                        }
                    }
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json journalExtents failed: ") + e.what());
                }
                return out;
            }

            ll::Expected<std::optional<JournalExtent>> journalExtentFor(
                DatasetState& dataset, OriginId origin
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    std::optional<JournalExtent> out;
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT MIN(seq),MAX(seq) FROM js_journal WHERE ds=? AND origin=?"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, static_cast<long long>(origin));
                    if (q.executeStep() && !q.getColumn(0).isNull() && !q.getColumn(1).isNull()) {
                        JournalExtent extent;
                        extent.origin = origin;
                        extent.minSeq = static_cast<Seq>(q.getColumn(0).getInt64());
                        extent.maxSeq = static_cast<Seq>(q.getColumn(1).getInt64());
                        out = extent;
                    }
                    for (auto const& floor : this->floorsLocked(dataset.name)) {
                        if (floor.origin != origin)
                            continue;
                        if (!out.has_value()) {
                            JournalExtent extent;
                            extent.origin = origin;
                            out = extent;
                        }
                        out->floorSeq = floor.seq;
                        out->floorHlc = floor.hlc;
                        break;
                    }
                    return out;
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(
                        std::string("json journalExtentFor failed: ") + e.what()
                    );
                }
            }

            ll::Expected<Seq> journalCountCutoff(
                DatasetState& dataset, OriginId origin, std::size_t keep
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT seq FROM js_journal WHERE ds=? AND origin=?"
                        " ORDER BY seq DESC LIMIT 1 OFFSET ?"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, static_cast<long long>(origin));
                    q.bind(3, static_cast<long long>(keep));
                    if (q.executeStep())
                        return static_cast<Seq>(q.getColumn(0).getInt64());
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json journalCountCutoff failed: ") + e.what());
                }
                return Seq{ 0 };
            }

            ll::Expected<Seq> journalWallCutoff(
                DatasetState& dataset, OriginId origin, std::int64_t wallCutoff
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT COALESCE(MAX(seq),0) FROM js_journal"
                        " WHERE ds=? AND origin=? AND hlc_wall<?"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, static_cast<long long>(origin));
                    q.bind(3, static_cast<long long>(wallCutoff));
                    if (q.executeStep())
                        return static_cast<Seq>(q.getColumn(0).getInt64());
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json journalWallCutoff failed: ") + e.what());
                }
                return Seq{ 0 };
            }

            ll::Expected<std::optional<CompactionFloor>> trimJournal(
                DatasetState& dataset, OriginId origin, Seq upTo
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    auto existing = this->floorLocked(dataset.name, origin);
                    if (existing.has_value() && existing->seq >= upTo)
                        return std::optional<CompactionFloor>{};

                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT seq,hlc_wall,hlc_logic FROM js_journal"
                        " WHERE ds=? AND origin=? AND seq<=? ORDER BY seq DESC LIMIT 1"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, static_cast<long long>(origin));
                    q.bind(3, static_cast<long long>(upTo));
                    if (!q.executeStep())
                        return std::optional<CompactionFloor>{};
                    Seq floorSeq = static_cast<Seq>(q.getColumn(0).getInt64());
                    Hlc floorHlc;
                    floorHlc.wall = q.getColumn(1).getInt64();
                    floorHlc.logic = static_cast<std::uint32_t>(q.getColumn(2).getInt64());
                    if (existing.has_value() && existing->seq >= floorSeq)
                        return std::optional<CompactionFloor>{};
                    q.reset();

                    std::uint64_t removed = 0;
                    {
                        SQLite::Statement count(
                            *this->mDb,
                            "SELECT COUNT(*) FROM js_journal WHERE ds=? AND origin=? AND seq<=?"
                        );
                        count.bind(1, dataset.name);
                        count.bind(2, static_cast<long long>(origin));
                        count.bind(3, static_cast<long long>(floorSeq));
                        if (count.executeStep())
                            removed = static_cast<std::uint64_t>(count.getColumn(0).getInt64());
                    }

                    SQLite::Transaction txn(*this->mDb);
                    SQLite::Statement del(
                        *this->mDb,
                        "DELETE FROM js_journal WHERE ds=? AND origin=? AND seq<=?"
                    );
                    del.bind(1, dataset.name);
                    del.bind(2, static_cast<long long>(origin));
                    del.bind(3, static_cast<long long>(floorSeq));
                    del.exec();
                    SQLite::Statement floorStmt(
                        *this->mDb,
                        "INSERT INTO js_state(ds,key,value) VALUES(?,?,?)"
                        " ON CONFLICT(ds,key) DO UPDATE SET value=excluded.value"
                    );
                    floorStmt.bind(1, dataset.name);
                    floorStmt.bind(2, compactionFloorKey(origin));
                    floorStmt.bind(3, compactionFloorText(floorSeq, floorHlc));
                    floorStmt.exec();
                    txn.commit();
                    if (removed > 0)
                        SyncRuntime::getInstance().recordJournalTrimmed(removed);

                    CompactionFloor floor;
                    floor.origin = origin;
                    floor.seq = floorSeq;
                    floor.hlc = floorHlc;
                    return std::optional<CompactionFloor>{floor};
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json trimJournal failed: ") + e.what());
                }
            }

            ll::Expected<void> applyBatchRange(
                DatasetState& dataset, std::vector<ChangeSet const*> const& changeSets,
                bool writeJournal, bool updateApplied
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                if (!isSupportedDatasetName(dataset.name))
                    return {};
                if (changeSets.empty())
                    return {};

                auto& runtime = SyncRuntime::getInstance();
                std::set<std::string> changedTables;
                std::vector<std::pair<OriginId, std::size_t>> skippedOrigins;
                Seq maxOwnSeq = 0;
                try {
                    SQLite::Transaction txn(*this->mDb);
                    SQLite::Statement cellStmt(
                        *this->mDb,
                        "INSERT INTO js_cells(ds,tbl,key,tomb,tag,val,wall,logic,node,fence)"
                        " VALUES(?,?,?,?,?,?,?,?,?,?)"
                        " ON CONFLICT(ds,tbl,key) DO UPDATE SET"
                        " tomb=excluded.tomb,tag=excluded.tag,val=excluded.val,"
                        " wall=excluded.wall,logic=excluded.logic,node=excluded.node,"
                        " fence=excluded.fence"
                        " WHERE excluded.fence>js_cells.fence"
                        " OR (excluded.fence=js_cells.fence AND (excluded.wall>js_cells.wall"
                        " OR (excluded.wall=js_cells.wall AND excluded.logic>js_cells.logic)"
                        " OR (excluded.wall=js_cells.wall AND excluded.logic=js_cells.logic"
                        " AND excluded.node>=js_cells.node)))"
                    );

                    for (auto const* changeSetPtr : changeSets) {
                        ChangeSet const& changeSet = *changeSetPtr;
                        if (updateApplied && (changeSet.origin == 0 || changeSet.seq == 0))
                            continue;
                        if (changeSet.rows.empty() && !writeJournal && !updateApplied)
                            continue;

                        std::vector<RowChange> cleanRows;
                        std::vector<IncomingSlot> valid;
                        cleanRows.reserve(changeSet.rows.size());
                        std::size_t skipped = 0;
                        bool localOrigin = changeSet.origin == runtime.config().nodeId;

                        for (auto const& row : changeSet.rows) {
                            auto parsed = parseIncomingRow(dataset.name, row);
                            if (!parsed.has_value()) {
                                ++skipped;
                                runtime.recordApplySkipped();
                                continue;
                            }
                            parsed->version = CellVersion{
                                changeSet.hlc.wall, changeSet.hlc.logic, changeSet.origin, row.fence
                            };
                            if (!row.versions.empty())
                                parsed->version = row.versions[0];
                            else if (row.origin != 0 && row.hlc.wall != 0)
                                parsed->version = CellVersion{ row.hlc.wall, row.hlc.logic, row.origin };
                            if (parsed->version.fence == 0)
                                parsed->version.fence = row.fence;
                            if (row.fence != 0) {
                                auto xuid = IdentityStore::xuidFromCanonical(row.key);
                                if (xuid.has_value() && !runtime.acceptRemoteFence(*xuid, row.fence)) {
                                    runtime.recordFenceRejected();
                                    ++skipped;
                                    runtime.recordApplySkipped();
                                    continue;
                                }
                            }
                            auto policy = runtime.tablePolicy(dataset.name, row.table);
                            if (policy == SyncTablePolicy::LocalOnly) {
                                if (!localOrigin)
                                    runtime.recordPolicyRejected();
                                continue;
                            }
                            if (policy == SyncTablePolicy::SingleWriter
                                && parsed->version.node != runtime.tableOwner(dataset.name)) {
                                runtime.recordPolicyRejected();
                                continue;
                            }
                            if (policy == SyncTablePolicy::KeyOwner
                                && parsed->version.node != runtime.rowOwner(
                                    dataset.name, row.table, row.key
                                )) {
                                runtime.recordPolicyRejected();
                                continue;
                            }
                            if (parsed->tomb) {
                                RowChange clean;
                                clean.table = parsed->tbl;
                                clean.key = parsed->key;
                                clean.kind = ChangeKind::Delete;
                                cleanRows.push_back(std::move(clean));
                            } else {
                                RowChange clean;
                                clean.table = parsed->tbl;
                                clean.key = parsed->key;
                                clean.kind = ChangeKind::Upsert;
                                clean.cells.push_back(slotIntCell(0, parsed->tag));
                                clean.cells.push_back(slotTextCell(
                                    1, parsed->tag <= kTagSetMember ? parsed->val : std::string{}
                                ));
                                cleanRows.push_back(std::move(clean));
                            }
                            valid.push_back(std::move(*parsed));
                        }

                        dataset.hlc.observe(changeSet.hlc);

                        if (writeJournal) {
                            ChangeSet filtered;
                            filtered.origin = changeSet.origin;
                            filtered.seq = changeSet.seq;
                            filtered.hlc = changeSet.hlc;
                            filtered.rows = localOrigin ? std::move(cleanRows) : changeSet.rows;
                            if (localOrigin) {
                                auto identity = SyncRuntime::getInstance().ensureNodeIdentity();
                                if (!identity.has_value())
                                    return ll::forwardError(identity.error());
                                signChangeSet(dataset.name, filtered, *identity);
                            } else {
                                filtered.signature = changeSet.signature;
                            }
                            auto encoded = encodeChangeSet(filtered);
                            if (!encoded.has_value())
                                return ll::forwardError(encoded.error());

                            SQLite::Statement journalStmt(
                                *this->mDb,
                                "INSERT OR REPLACE INTO js_journal(ds,origin,seq,hlc_wall,hlc_logic,payload)"
                                " VALUES(?,?,?,?,?,?)"
                            );
                            journalStmt.bind(1, dataset.name);
                            journalStmt.bind(2, static_cast<long long>(changeSet.origin));
                            journalStmt.bind(3, static_cast<long long>(changeSet.seq));
                            journalStmt.bind(4, static_cast<long long>(changeSet.hlc.wall));
                            journalStmt.bind(5, static_cast<long long>(changeSet.hlc.logic));
                            journalStmt.bind(6, encoded->data(), static_cast<int>(encoded->size()));
                            journalStmt.exec();
                        }

                        for (auto const& slot : valid) {
                            cellStmt.reset();
                            cellStmt.clearBindings();
                            cellStmt.bind(1, dataset.name);
                            cellStmt.bind(2, slot.tbl);
                            cellStmt.bind(3, slot.key);
                            cellStmt.bind(4, slot.tomb ? 1 : 0);
                            cellStmt.bind(5, slot.tag);
                            cellStmt.bind(6, slot.val);
                            cellStmt.bind(7, static_cast<long long>(slot.version.wall));
                            cellStmt.bind(8, static_cast<long long>(slot.version.logic));
                            cellStmt.bind(9, static_cast<long long>(slot.version.node));
                            cellStmt.bind(10, static_cast<long long>(slot.version.fence));
                            int affected = cellStmt.exec();
                            if (affected > 0) {
                                changedTables.insert(slot.tbl);
                                runtime.recordApplyRows();
                            } else {
                                runtime.recordApplySkipped();
                            }
                        }

                        if (updateApplied) {
                            SQLite::Statement appliedStmt(
                                *this->mDb,
                                "INSERT INTO js_applied(ds,origin,seq) VALUES(?,?,?)"
                                " ON CONFLICT(ds,origin) DO UPDATE SET seq=MAX(seq,excluded.seq)"
                            );
                            appliedStmt.bind(1, dataset.name);
                            appliedStmt.bind(2, static_cast<long long>(changeSet.origin));
                            appliedStmt.bind(3, static_cast<long long>(changeSet.seq));
                            appliedStmt.exec();
                            if (changeSet.origin == this->mNodeId)
                                maxOwnSeq = std::max(maxOwnSeq, changeSet.seq);
                        }
                        if (skipped > 0)
                            skippedOrigins.emplace_back(changeSet.origin, skipped);
                    }

                    this->writeStateStmtLocked(dataset.name, "hlc", hlcText(dataset.hlc.last()));
                    txn.commit();
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json applyBatch failed: ") + e.what());
                }

                for (auto const& tbl : changedTables)
                    this->projectTableLocked(dataset, tbl);

                if (maxOwnSeq > 0) {
                    std::lock_guard stateLock(dataset.mutex);
                    dataset.lastSeq = std::max(dataset.lastSeq, maxOwnSeq);
                }
                for (auto const& [origin, skipped] : skippedOrigins) {
                    SyncRuntime::getInstance().logWarn(
                        "DatabaseSync json dataset '" + dataset.name + "' skipped "
                        + std::to_string(skipped) + " invalid rows from origin "
                        + std::to_string(origin)
                    );
                }
                return {};
            }

            ll::Expected<void> applyBatch(
                DatasetState& dataset, ChangeSet const& changeSet,
                bool writeJournal, bool updateApplied
            ) {
                std::vector<ChangeSet const*> changeSets{ &changeSet };
                return this->applyBatchRange(dataset, changeSets, writeJournal, updateApplied);
            }

            ll::Expected<void> applyBatchMany(
                DatasetState& dataset, std::vector<ChangeSet> const& changes,
                bool writeJournal, bool updateApplied
            ) {
                std::vector<ChangeSet const*> changeSets;
                changeSets.reserve(changes.size());
                for (auto const& changeSet : changes)
                    changeSets.push_back(&changeSet);
                return this->applyBatchRange(dataset, changeSets, writeJournal, updateApplied);
            }

            ll::Expected<OriginDigest> originDigest(DatasetState& dataset, OriginId origin) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    OriginDigest digest;
                    digest.origin = origin;
                    digest.seq = this->readAppliedLocked(dataset.name, origin);
                    std::vector<std::array<std::uint8_t, 32>> leaves;
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT tbl,key,wall,logic,node,fence FROM js_cells"
                        " WHERE ds=? AND node=? ORDER BY tbl,key"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, static_cast<long long>(origin));
                    while (q.executeStep()) {
                        CellVersion version;
                        version.wall = q.getColumn(2).getInt64();
                        version.logic = static_cast<std::uint32_t>(q.getColumn(3).getInt64());
                        version.node = static_cast<NodeId>(q.getColumn(4).getInt64());
                        version.fence = static_cast<std::uint64_t>(q.getColumn(5).getInt64());
                        leaves.push_back(cellDigestLeaf(
                            q.getColumn(0).getString(), q.getColumn(1).getString(), 0, version
                        ));
                    }
                    digest.count = leaves.size();
                    digest.root = batchMerkleRoot(leaves);
                    return digest;
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json originDigest failed: ") + e.what());
                }
            }

            ll::Expected<void> installSnapshot(
                DatasetState& dataset, OriginId origin, std::vector<RowChange> const& rows,
                Seq watermarkSeq
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                if (!isSupportedDatasetName(dataset.name) || origin == 0)
                    return {};
                Seq applied = 0;
                try {
                    applied = this->readAppliedLocked(dataset.name, origin);
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json installSnapshot failed: ") + e.what());
                }
                if (applied > watermarkSeq)
                    return ll::makeStringError("snapshot watermark is behind local applied state");

                std::set<std::string> changedTables;
                try {
                    SQLite::Transaction txn(*this->mDb);
                    {
                        SQLite::Statement del(
                            *this->mDb, "DELETE FROM js_cells WHERE ds=? AND node=?"
                        );
                        del.bind(1, dataset.name);
                        del.bind(2, static_cast<long long>(origin));
                        del.exec();
                    }
                    SQLite::Statement cellStmt(
                        *this->mDb,
                        "INSERT INTO js_cells(ds,tbl,key,tomb,tag,val,wall,logic,node,fence)"
                        " VALUES(?,?,?,?,?,?,?,?,?,?)"
                        " ON CONFLICT(ds,tbl,key) DO UPDATE SET"
                        " tomb=excluded.tomb,tag=excluded.tag,val=excluded.val,"
                        " wall=excluded.wall,logic=excluded.logic,node=excluded.node,"
                        " fence=excluded.fence"
                        " WHERE excluded.fence>js_cells.fence"
                        " OR (excluded.fence=js_cells.fence AND (excluded.wall>js_cells.wall"
                        " OR (excluded.wall=js_cells.wall AND excluded.logic>js_cells.logic)"
                        " OR (excluded.wall=js_cells.wall AND excluded.logic=js_cells.logic"
                        " AND excluded.node>=js_cells.node)))"
                    );
                    for (auto const& row : rows) {
                        auto parsed = parseIncomingRow(dataset.name, row);
                        if (!parsed.has_value())
                            continue;
                        CellVersion version{
                            row.hlc.wall, row.hlc.logic, row.origin != 0 ? row.origin : origin, row.fence
                        };
                        if (!row.versions.empty()) {
                            version = row.versions[0];
                            if (version.fence == 0)
                                version.fence = row.fence;
                        }
                        cellStmt.reset();
                        cellStmt.clearBindings();
                        cellStmt.bind(1, dataset.name);
                        cellStmt.bind(2, parsed->tbl);
                        cellStmt.bind(3, parsed->key);
                        cellStmt.bind(4, parsed->tomb ? 1 : 0);
                        cellStmt.bind(5, parsed->tag);
                        cellStmt.bind(6, parsed->val);
                        cellStmt.bind(7, static_cast<long long>(version.wall));
                        cellStmt.bind(8, static_cast<long long>(version.logic));
                        cellStmt.bind(9, static_cast<long long>(version.node));
                        cellStmt.bind(10, static_cast<long long>(version.fence));
                        if (cellStmt.exec() > 0)
                            changedTables.insert(parsed->tbl);
                    }
                    SQLite::Statement appliedStmt(
                        *this->mDb,
                        "INSERT INTO js_applied(ds,origin,seq) VALUES(?,?,?)"
                        " ON CONFLICT(ds,origin) DO UPDATE SET seq=MAX(seq,excluded.seq)"
                    );
                    appliedStmt.bind(1, dataset.name);
                    appliedStmt.bind(2, static_cast<long long>(origin));
                    appliedStmt.bind(3, static_cast<long long>(watermarkSeq));
                    appliedStmt.exec();
                    txn.commit();
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json installSnapshot failed: ") + e.what());
                }
                for (auto const& tbl : changedTables)
                    this->projectTableLocked(dataset, tbl);
                return {};
            }

            ll::Expected<SnapshotPage> snapshotPage(
                DatasetState& dataset, OriginId onlyOrigin,
                std::string const& afterKey, std::size_t limit
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                SnapshotPage page;
                if (limit == 0)
                    return page;
                std::string afterTable;
                std::string afterRowKey;
                if (!afterKey.empty()
                    && !decodeSnapshotCursor(afterKey, afterTable, afterRowKey))
                    return ll::makeStringError("invalid snapshot cursor");
                try {
                    std::string sql = "SELECT tbl,key,tomb,tag,val,wall,logic,node,fence FROM js_cells WHERE ds=?";
                    if (onlyOrigin != 0)
                        sql += " AND node=?";
                    sql += " AND (tbl>? OR (tbl=? AND key>?)) ORDER BY tbl,key LIMIT ?";
                    SQLite::Statement q(*this->mDb, sql);
                    int index = 1;
                    q.bind(index++, dataset.name);
                    if (onlyOrigin != 0)
                        q.bind(index++, static_cast<long long>(onlyOrigin));
                    q.bind(index++, afterTable);
                    q.bind(index++, afterTable);
                    q.bind(index++, afterRowKey);
                    q.bind(index++, static_cast<long long>(limit));
                    while (q.executeStep()) {
                        RowChange row;
                        row.table = q.getColumn(0).getString();
                        row.key = q.getColumn(1).getString();
                        row.origin = static_cast<OriginId>(q.getColumn(7).getInt64());
                        row.hlc.wall = q.getColumn(5).getInt64();
                        row.hlc.logic = static_cast<std::uint32_t>(q.getColumn(6).getInt64());
                        row.fence = static_cast<std::uint64_t>(q.getColumn(8).getInt64());
                        CellVersion version{ row.hlc.wall, row.hlc.logic, row.origin, row.fence };
                        bool tomb = q.getColumn(2).getInt() != 0;
                        std::int64_t tag = q.getColumn(3).getInt64();
                        std::string val = q.getColumn(4).getString();
                        if (tomb) {
                            row.kind = ChangeKind::Delete;
                        } else {
                            row.kind = ChangeKind::Upsert;
                            row.cells.push_back(slotIntCell(0, tag));
                            row.cells.push_back(slotTextCell(1, tag <= kTagSetMember ? std::move(val) : std::string{}));
                            row.versions.assign(row.cells.size(), version);
                        }
                        page.rows.push_back(std::move(row));
                    }
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json snapshot failed: ") + e.what());
                }
                if (!page.rows.empty()) {
                    auto const& last = page.rows.back();
                    page.nextKey = encodeSnapshotCursor(last.table, last.key);
                }
                return page;
            }

            ll::Expected<std::uint64_t> cellCount(DatasetState& dataset) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                try {
                    SQLite::Statement q(*this->mDb, "SELECT COUNT(*) FROM js_cells WHERE ds=?");
                    q.bind(1, dataset.name);
                    std::uint64_t count = 0;
                    if (q.executeStep())
                        count = static_cast<std::uint64_t>(q.getColumn(0).getInt64());
                    return count;
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json cellCount failed: ") + e.what());
                }
            }

            ll::Expected<RowExplanation> explainRow(
                DatasetState& dataset, std::string_view table, std::string_view key
            ) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return ll::makeStringError("json sync store is not open");
                RowExplanation out;
                out.dataset = dataset.name;
                out.table = std::string(table);
                out.key = std::string(key);
                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT tomb,tag,val,wall,logic,node,fence FROM js_cells"
                        " WHERE ds=? AND tbl=? AND key=?"
                    );
                    q.bind(1, dataset.name);
                    q.bind(2, std::string(table));
                    q.bind(3, std::string(key));
                    if (!q.executeStep())
                        return out;
                    bool tomb = q.getColumn(0).getInt() != 0;
                    std::int64_t tag = q.getColumn(1).getInt64();
                    std::string val = q.getColumn(2).getString();
                    CellVersion version;
                    version.wall = q.getColumn(3).getInt64();
                    version.logic = static_cast<std::uint32_t>(q.getColumn(4).getInt64());
                    version.node = static_cast<NodeId>(q.getColumn(5).getInt64());
                    version.fence = static_cast<std::uint64_t>(q.getColumn(6).getInt64());
                    if (tomb) {
                        out.tombstone = true;
                        out.tombstoneVersion = version;
                        return out;
                    }
                    ColumnExplanation tagColumn;
                    tagColumn.column = "tag";
                    tagColumn.value = std::to_string(tag);
                    tagColumn.version = version;
                    tagColumn.hasVersion = true;
                    out.columns.push_back(std::move(tagColumn));
                    ColumnExplanation valueColumn;
                    valueColumn.column = "value";
                    valueColumn.value = tag <= kTagSetMember ? val : std::string();
                    valueColumn.version = version;
                    valueColumn.hasVersion = true;
                    out.columns.push_back(std::move(valueColumn));
                    return out;
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json explainRow failed: ") + e.what());
                }
            }

            static bool isSupportedDatasetName(std::string_view name) noexcept {
                return name == "json:cdk" || name == "json:notice"
                    || name == "json:script" || name == "json:playerdata";
            }

            void trackFile(JsonStorage* storage, std::string_view dataset, std::string_view logical) {
                if (!storage || !isSupportedDatasetName(dataset))
                    return;
                std::string logicalStr(logical);
                std::string localRel = logicalStr;
                bool isPlayer = false;
                std::string uuid;
                std::string encScript;

                if (dataset == "json:script") {
                    if (!validLogicalFile(dataset, logicalStr))
                        return;
                    extractScriptEnc(logicalStr.substr(8), encScript);
                } else if (dataset == "json:playerdata") {
                    if (!parseLocalPlayerRel(logicalStr, uuid, encScript))
                        return;
                    isPlayer = true;
                    localRel = logicalStr;
                } else {
                    if (!validLogicalFile(dataset, logicalStr))
                        return;
                }

                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return;

                auto slot = this->getOrCreateSlotLocked(std::string(dataset), localRel);
                slot->isPlayer = isPlayer;
                slot->isCdk = dataset == "json:cdk";
                slot->uuid = uuid;
                slot->encScript = encScript;
                slot->logicalFile = this->currentLogicalForSlotLocked(*slot);
                slot->baseline = flattenJson(storage->get(), slot->isCdk);

                if (std::find(slot->instances.begin(), slot->instances.end(), storage)
                    == slot->instances.end())
                    slot->instances.push_back(storage);
                this->mBindings[storage] = slot;
            }

            void trackScript(JsonStorage* storage, std::string_view relative) {
                if (!storage)
                    return;
                std::string rel(relative);
                if (rel.starts_with("storage/") && validLogicalFile("json:script", rel)) {
                    this->trackFile(storage, "json:script", rel);
                    return;
                }
                std::string uuid;
                std::string encScript;
                if (parseLocalPlayerRel(rel, uuid, encScript))
                    this->trackFile(storage, "json:playerdata", rel);
            }

            void onLoad(JsonStorage* storage) {
                if (!storage)
                    return;
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return;

                auto it = this->mBindings.find(storage);
                if (it == this->mBindings.end())
                    return;
                auto slot = it->second;
                std::string tbl = this->currentLogicalForSlotLocked(*slot);
                slot->logicalFile = tbl;

                bool hasCells = false;
                try {
                    SQLite::Statement q(
                        *this->mDb, "SELECT 1 FROM js_cells WHERE ds=? AND tbl=? LIMIT 1"
                    );
                    q.bind(1, slot->dataset);
                    q.bind(2, tbl);
                    hasCells = q.executeStep();
                } catch (SQLite::Exception const&) {
                }

                nlohmann::ordered_json current = storage->get();
                if (hasCells) {
                    auto mat = this->materializeTableLocked(slot->dataset, tbl);
                    if (mat.has_value()) {
                        FlatMap matFlat = flattenJson(*mat, slot->isCdk);
                        if (!sameFlatMap(matFlat, flattenJson(current, slot->isCdk))) {
                            auto w = storage->writeSynced(*mat);
                            if (!w.has_value()) {
                                SyncRuntime::getInstance().logWarn(
                                    "DatabaseSync failed to apply loaded json state: " + w.error().message()
                                );
                            }
                        }
                        slot->baseline = std::move(matFlat);
                        return;
                    }
                }
                slot->baseline = flattenJson(current, slot->isCdk);
            }

            void onDestroy(JsonStorage* storage) {
                if (!storage)
                    return;
                std::lock_guard lock(this->mMutex);
                auto it = this->mBindings.find(storage);
                if (it == this->mBindings.end())
                    return;
                auto slot = it->second;
                std::erase(slot->instances, storage);
                this->mBindings.erase(it);
            }

            ll::Expected<void> onSave(JsonStorage& storage) {
                std::lock_guard lock(this->mMutex);
                if (!this->mDb)
                    return {};
                auto it = this->mBindings.find(&storage);
                if (it == this->mBindings.end())
                    return {};
                auto slot = it->second;
                auto stateIt = this->mStates.find(slot->dataset);
                if (stateIt == this->mStates.end() || !stateIt->second)
                    return {};
                DatasetState& dataset = *stateIt->second;

                nlohmann::ordered_json currentJson = storage.get();
                FlatMap curFlat = flattenJson(currentJson, slot->isCdk);
                std::string curLogical = this->currentLogicalForSlotLocked(*slot);

                std::vector<RowChange> rows;
                if (curLogical == slot->logicalFile) {
                    rows = diffFlatMaps(curLogical, slot->baseline, curFlat);
                } else {
                    for (auto const& [key, entry] : slot->baseline)
                        rows.push_back(makeDeleteRow(slot->logicalFile, key));
                    for (auto const& [key, entry] : curFlat)
                        rows.push_back(makeUpsertRow(curLogical, key, entry.tag, entry.val));
                }

                auto written = this->commitLocalRowsLocked(dataset, rows);
                if (!written.has_value())
                    return ll::forwardError(written.error());

                slot->logicalFile = curLogical;
                slot->baseline = std::move(curFlat);
                return {};
            }

        private:
            static std::string logicalKeyOf(std::string const& key) {
                return key;
            }

            static RowChange makeUpsertRow(std::string const& tbl, std::string const& key,
                                           std::int64_t tag, std::string const& val) {
                RowChange row;
                row.table = tbl;
                row.key = key;
                row.kind = ChangeKind::Upsert;
                row.cells.push_back(slotIntCell(0, tag));
                row.cells.push_back(slotTextCell(1, tag <= kTagSetMember ? val : std::string{}));
                return row;
            }

            static RowChange makeDeleteRow(std::string const& tbl, std::string const& key) {
                RowChange row;
                row.table = tbl;
                row.key = key;
                row.kind = ChangeKind::Delete;
                return row;
            }

            static std::vector<RowChange> diffFlatMaps(
                std::string const& tbl, FlatMap const& oldMap, FlatMap const& newMap
            ) {
                std::vector<RowChange> rows;
                for (auto const& [key, entry] : newMap) {
                    auto it = oldMap.find(key);
                    if (it == oldMap.end() || !it->second.sameAs(entry))
                        rows.push_back(makeUpsertRow(tbl, key, entry.tag, entry.val));
                }
                for (auto const& [key, entry] : oldMap) {
                    (void)entry;
                    if (!newMap.contains(key))
                        rows.push_back(makeDeleteRow(tbl, key));
                }
                return rows;
            }

            static bool sameFlatMap(FlatMap const& a, FlatMap const& b) {
                if (a.size() != b.size())
                    return false;
                auto itA = a.begin();
                auto itB = b.begin();
                for (; itA != a.end(); ++itA, ++itB)
                    if (itA->first != itB->first || !itA->second.sameAs(itB->second))
                        return false;
                return true;
            }

            static bool parseLocalPlayerRel(
                std::string const& rel, std::string& uuidOut, std::string& encScriptOut
            ) {
                static constexpr std::string_view kPrefix = "playerdata/player-";
                if (!rel.starts_with(kPrefix))
                    return false;
                std::string_view rest(rel.data() + kPrefix.size(), rel.size() - kPrefix.size());
                std::size_t slash = rest.find('/');
                if (slash == std::string_view::npos)
                    return false;
                std::string uuid;
                if (!validEncSegment(rest.substr(0, slash), &uuid))
                    return false;
                std::string encScript;
                if (!extractScriptEnc(rest.substr(slash + 1), encScript))
                    return false;
                uuidOut = std::move(uuid);
                encScriptOut = std::move(encScript);
                return true;
            }

            static bool parseIncomingSlotRow(
                std::string_view datasetName, RowChange const& row, IncomingSlot& out
            ) {
                if (!validLogicalFile(datasetName, row.table) || !validSlotKey(row.key))
                    return false;

                if (row.kind == ChangeKind::Delete) {
                    out.tbl = row.table;
                    out.key = row.key;
                    out.tomb = true;
                    out.tag = kTagLeaf;
                    out.val.clear();
                    return true;
                }
                if (row.kind != ChangeKind::Upsert)
                    return false;

                BlockProp const* tagCell{};
                BlockProp const* valCell{};
                for (auto const& cell : row.cells) {
                    if (cell.key == 0) tagCell = &cell;
                    else if (cell.key == 1) valCell = &cell;
                }
                if (!tagCell || tagCell->type != PayloadType::Int)
                    return false;
                if (tagCell->intValue < kTagLeaf || tagCell->intValue > kTagSet)
                    return false;

                std::int64_t tag = tagCell->intValue;
                std::string val;
                if (tag <= kTagSetMember) {
                    if (!valCell || valCell->type != PayloadType::Text)
                        return false;
                    if (valCell->textValue.empty() || valCell->textValue.size() > kMaxSlotValueBytes)
                        return false;
                    if (!parseJsonText(valCell->textValue).has_value())
                        return false;
                    val = valCell->textValue;
                }

                out.tbl = row.table;
                out.key = row.key;
                out.tomb = false;
                out.tag = tag;
                out.val = std::move(val);
                return true;
            }

            static std::optional<IncomingSlot> parseIncomingRow(
                std::string_view datasetName, RowChange const& row
            ) {
                IncomingSlot slot;
                if (!parseIncomingSlotRow(datasetName, row, slot))
                    return std::nullopt;
                return slot;
            }

            Seq readAppliedLocked(std::string const& ds, OriginId origin) const {
                SQLite::Statement q(*this->mDb, "SELECT seq FROM js_applied WHERE ds=? AND origin=?");
                q.bind(1, ds);
                q.bind(2, static_cast<long long>(origin));
                if (q.executeStep())
                    return static_cast<Seq>(q.getColumn(0).getInt64());
                return 0;
            }

            std::optional<std::string> stateValueLocked(std::string const& ds, std::string const& key) const {
                SQLite::Statement q(*this->mDb, "SELECT value FROM js_state WHERE ds=? AND key=?");
                q.bind(1, ds);
                q.bind(2, key);
                if (q.executeStep())
                    return q.getColumn(0).getString();
                return std::nullopt;
            }

            ll::Expected<void> writeStateLocked(std::string const& ds, std::string const& key, std::string const& value) {
                try {
                    this->writeStateStmtLocked(ds, key, value);
                    return {};
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json writeState failed: ") + e.what());
                }
            }

            void writeStateStmtLocked(std::string const& ds, std::string const& key, std::string const& value) const {
                SQLite::Statement stmt(
                    *this->mDb,
                    "INSERT INTO js_state(ds,key,value) VALUES(?,?,?)"
                    " ON CONFLICT(ds,key) DO UPDATE SET value=excluded.value"
                );
                stmt.bind(1, ds);
                stmt.bind(2, key);
                stmt.bind(3, value);
                stmt.exec();
            }

            ll::Expected<void> commitLocalRowsLocked(
                DatasetState& dataset, std::vector<RowChange> const& rows, bool enforceOwnership = true
            ) {
                if (rows.empty())
                    return {};

                NodeId nodeId = SyncRuntime::getInstance().config().nodeId;
                if (nodeId == 0)
                    nodeId = this->mNodeId;

                std::vector<RowChange> captured;
                captured.reserve(rows.size());
                for (auto const& row : rows) {
                    auto policy = SyncRuntime::getInstance().tablePolicy(dataset.name, row.table);
                    if (policy == SyncTablePolicy::LocalOnly)
                        continue;
                    if (!enforceOwnership
                        && (policy == SyncTablePolicy::SingleWriter
                            || policy == SyncTablePolicy::KeyOwner)) {
                        captured.push_back(row);
                        continue;
                    }
                    if (policy == SyncTablePolicy::SingleWriter) {
                        NodeId owner = SyncRuntime::getInstance().tableOwner(dataset.name);
                        if (owner != nodeId) {
                            SyncRuntime::getInstance().recordPolicyRejected();
                            return ll::makeStringError(
                                "single writer policy rejected local write for table " + row.table
                                + " owned by node " + std::to_string(owner)
                            );
                        }
                    } else if (policy == SyncTablePolicy::KeyOwner) {
                        NodeId owner = SyncRuntime::getInstance().rowOwner(
                            dataset.name, row.table, row.key
                        );
                        if (owner != nodeId) {
                            SyncRuntime::getInstance().recordPolicyRejected();
                            return ll::makeStringError(
                                "key owner policy rejected local write for table " + row.table
                                + " key " + row.key + " owned by node " + std::to_string(owner)
                            );
                        }
                    }
                    captured.push_back(row);
                }
                if (captured.empty())
                    return {};

                std::vector<std::vector<RowChange>> batches;
                std::vector<RowChange> current;
                std::size_t currentBytes = 0;
                for (auto const& row : captured) {
                    std::size_t rowBytes = row.table.size() + row.key.size() + 64;
                    for (auto const& cell : row.cells)
                        rowBytes += cell.textValue.size() + 32;
                    if (!current.empty()
                        && (current.size() >= kMaxBatchRows || currentBytes + rowBytes > kMaxBatchBytes)) {
                        batches.push_back(std::move(current));
                        current.clear();
                        currentBytes = 0;
                    }
                    currentBytes += rowBytes;
                    current.push_back(row);
                }
                if (!current.empty())
                    batches.push_back(std::move(current));

                Seq lastSeq = 0;

                try {
                    SQLite::Transaction txn(*this->mDb);

                    Seq maxSeq = 0;
                    {
                        SQLite::Statement q(
                            *this->mDb,
                            "SELECT COALESCE(MAX(seq),0) FROM js_applied WHERE ds=? AND origin=?"
                        );
                        q.bind(1, dataset.name);
                        q.bind(2, static_cast<long long>(nodeId));
                        if (q.executeStep())
                            maxSeq = static_cast<Seq>(q.getColumn(0).getInt64());
                    }
                    {
                        SQLite::Statement q(
                            *this->mDb,
                            "SELECT COALESCE(MAX(seq),0) FROM js_journal WHERE ds=? AND origin=?"
                        );
                        q.bind(1, dataset.name);
                        q.bind(2, static_cast<long long>(nodeId));
                        if (q.executeStep())
                            maxSeq = std::max(maxSeq, static_cast<Seq>(q.getColumn(0).getInt64()));
                    }
                    {
                        std::lock_guard stateLock(dataset.mutex);
                        maxSeq = std::max(maxSeq, dataset.lastSeq);
                    }

                    SQLite::Statement journalStmt(
                        *this->mDb,
                        "INSERT OR REPLACE INTO js_journal(ds,origin,seq,hlc_wall,hlc_logic,payload)"
                        " VALUES(?,?,?,?,?,?)"
                    );
                    SQLite::Statement cellStmt(
                        *this->mDb,
                        "INSERT INTO js_cells(ds,tbl,key,tomb,tag,val,wall,logic,node,fence)"
                        " VALUES(?,?,?,?,?,?,?,?,?,?)"
                        " ON CONFLICT(ds,tbl,key) DO UPDATE SET"
                        " tomb=excluded.tomb,tag=excluded.tag,val=excluded.val,"
                        " wall=excluded.wall,logic=excluded.logic,node=excluded.node,"
                        " fence=excluded.fence"
                        " WHERE excluded.fence>js_cells.fence"
                        " OR (excluded.fence=js_cells.fence AND (excluded.wall>js_cells.wall"
                        " OR (excluded.wall=js_cells.wall AND excluded.logic>js_cells.logic)"
                        " OR (excluded.wall=js_cells.wall AND excluded.logic=js_cells.logic"
                        " AND excluded.node>=js_cells.node)))"
                    );
                    SQLite::Statement appliedStmt(
                        *this->mDb,
                        "INSERT INTO js_applied(ds,origin,seq) VALUES(?,?,?)"
                        " ON CONFLICT(ds,origin) DO UPDATE SET seq=MAX(seq,excluded.seq)"
                    );

                    Seq curSeq = maxSeq;
                    for (auto const& batch : batches) {
                        ChangeSet cs;
                        cs.origin = nodeId;
                        cs.seq = ++curSeq;
                        cs.hlc = dataset.hlc.next();
                        cs.rows = batch;

                        auto identity = SyncRuntime::getInstance().ensureNodeIdentity();
                        if (!identity.has_value())
                            return ll::forwardError(identity.error());
                        signChangeSet(dataset.name, cs, *identity);

                        auto encoded = encodeChangeSet(cs);
                        if (!encoded.has_value())
                            return ll::forwardError(encoded.error());

                        journalStmt.reset();
                        journalStmt.clearBindings();
                        journalStmt.bind(1, dataset.name);
                        journalStmt.bind(2, static_cast<long long>(cs.origin));
                        journalStmt.bind(3, static_cast<long long>(cs.seq));
                        journalStmt.bind(4, static_cast<long long>(cs.hlc.wall));
                        journalStmt.bind(5, static_cast<long long>(cs.hlc.logic));
                        journalStmt.bind(6, encoded->data(), static_cast<int>(encoded->size()));
                        journalStmt.exec();

                        for (auto const& row : cs.rows) {
                            cellStmt.reset();
                            cellStmt.clearBindings();
                            cellStmt.bind(1, dataset.name);
                            cellStmt.bind(2, row.table);
                            cellStmt.bind(3, row.key);
                            bool isDelete = row.kind == ChangeKind::Delete;
                            std::int64_t tag = 0;
                            std::string val;
                            if (!isDelete && row.cells.size() >= 2) {
                                tag = row.cells[0].intValue;
                                val = row.cells[1].textValue;
                            }
                            cellStmt.bind(4, isDelete ? 1 : 0);
                            cellStmt.bind(5, tag);
                            cellStmt.bind(6, val);
                            cellStmt.bind(7, static_cast<long long>(cs.hlc.wall));
                            cellStmt.bind(8, static_cast<long long>(cs.hlc.logic));
                            cellStmt.bind(9, static_cast<long long>(cs.origin));
                            cellStmt.bind(10, 0);
                            cellStmt.exec();
                        }

                        appliedStmt.reset();
                        appliedStmt.clearBindings();
                        appliedStmt.bind(1, dataset.name);
                        appliedStmt.bind(2, static_cast<long long>(cs.origin));
                        appliedStmt.bind(3, static_cast<long long>(cs.seq));
                        appliedStmt.exec();
                    }

                    this->writeStateStmtLocked(dataset.name, "hlc", hlcText(dataset.hlc.last()));
                    txn.commit();
                    lastSeq = curSeq;
                } catch (SQLite::Exception const& e) {
                    return ll::makeStringError(std::string("json commitLocalRows failed: ") + e.what());
                }

                {
                    std::lock_guard stateLock(dataset.mutex);
                    dataset.lastSeq = std::max(dataset.lastSeq, lastSeq);
                }
                return {};
            }

            std::string logicalForPlayerLocked(std::string const& uuid, std::string const& encScript) const {
                if (auto xuid = IdentityStore::getInstance().xuidOf(uuid); xuid.has_value() && !xuid->empty())
                    return "playerdata/x-" + encodeComp(*xuid) + "/script-" + encScript + ".json";
                return "playerdata/l-" + std::to_string(this->mNodeId) + "-" + encodeComp(uuid)
                    + "/script-" + encScript + ".json";
            }

            std::string currentLogicalForSlotLocked(JsonSlot const& slot) const {
                if (slot.isPlayer)
                    return this->logicalForPlayerLocked(slot.uuid, slot.encScript);
                return slot.localRel;
            }

            std::string logicalFromLocalKeyLocked(std::string const& datasetName, std::string const& localKey) const {
                if (datasetName == "json:playerdata") {
                    std::string uuid;
                    std::string encScript;
                    if (parseLocalPlayerRel(localKey, uuid, encScript))
                        return this->logicalForPlayerLocked(uuid, encScript);
                    return {};
                }
                return localKey;
            }

            std::shared_ptr<JsonSlot> getOrCreateSlotLocked(std::string const& dataset, std::string const& localRel) {
                auto mapKey = std::make_pair(dataset, localRel);
                auto it = this->mSlots.find(mapKey);
                if (it != this->mSlots.end())
                    return it->second;

                auto slot = makeShared<JsonSlot>();
                slot->dataset = dataset;
                slot->localRel = localRel;
                slot->isPlayer = dataset == "json:playerdata";
                slot->isCdk = dataset == "json:cdk";
                slot->logicalFile = localRel;
                std::size_t slash = localRel.find_last_of('/');
                std::string fileName = slash == std::string::npos ? localRel : localRel.substr(slash + 1);
                extractScriptEnc(fileName, slot->encScript);
                if (slot->isPlayer) {
                    std::string uuid;
                    std::string encScript;
                    if (parseLocalPlayerRel(localRel, uuid, encScript)) {
                        slot->uuid = std::move(uuid);
                        slot->encScript = std::move(encScript);
                        slot->logicalFile = this->logicalForPlayerLocked(slot->uuid, slot->encScript);
                    }
                }
                this->mSlots.emplace(std::move(mapKey), slot);
                return slot;
            }

            void collectScriptDiskFiles(std::map<std::string, nlohmann::ordered_json>& out) const {
                std::filesystem::path dir = this->mDataDir / "script" / "storage";
                std::error_code ec;
                if (!std::filesystem::is_directory(dir, ec) || ec)
                    return;

                std::filesystem::directory_iterator it(
                    dir, std::filesystem::directory_options::skip_permission_denied, ec
                );
                std::filesystem::directory_iterator end;
                while (!ec && it != end) {
                    const auto& entry = *it;
                    std::error_code typeEc;
                    if (entry.is_regular_file(typeEc) && !typeEc) {
                        std::string name = entry.path().filename().string();
                        std::string logical = "storage/" + name;
                        if (validLogicalFile("json:script", logical)) {
                            if (auto json = readDiskJson(entry.path()); json.has_value())
                                out.try_emplace(std::move(logical), std::move(*json));
                        }
                    }
                    it.increment(ec);
                }
            }

            void collectPlayerDiskFiles(std::map<std::string, nlohmann::ordered_json>& out) const {
                std::filesystem::path root = this->mDataDir / "script" / "playerdata";
                std::error_code ec;
                if (!std::filesystem::is_directory(root, ec) || ec)
                    return;

                std::filesystem::directory_iterator pit(
                    root, std::filesystem::directory_options::skip_permission_denied, ec
                );
                std::filesystem::directory_iterator pend;
                while (!ec && pit != pend) {
                    const auto& pentry = *pit;
                    std::error_code dirEc;
                    if (pentry.is_directory(dirEc) && !dirEc) {
                        std::string dirName = pentry.path().filename().string();
                        if (dirName.starts_with("player-")) {
                            std::string uuid;
                            if (validEncSegment(std::string_view(dirName).substr(7), &uuid)) {
                                std::string localRelDir = "playerdata/" + dirName;
                                std::filesystem::directory_iterator fit(
                                    pentry.path(), std::filesystem::directory_options::skip_permission_denied, dirEc
                                );
                                std::filesystem::directory_iterator fend;
                                while (!dirEc && fit != fend) {
                                    const auto& fentry = *fit;
                                    std::error_code fileEc;
                                    if (fentry.is_regular_file(fileEc) && !fileEc) {
                                        std::string fileName = fentry.path().filename().string();
                                        std::string encScript;
                                        if (extractScriptEnc(fileName, encScript)) {
                                            std::string localRel = localRelDir + "/" + fileName;
                                            if (auto json = readDiskJson(fentry.path()); json.has_value())
                                                out.try_emplace(std::move(localRel), std::move(*json));
                                        }
                                    }
                                    fit.increment(dirEc);
                                }
                            }
                        }
                    }
                    pit.increment(ec);
                }
            }

            void collectTablesWithPrefixLocked(
                std::string const& ds, std::string const& prefix, std::vector<std::string>& out
            ) const {
                SQLite::Statement q(
                    *this->mDb, "SELECT DISTINCT tbl FROM js_cells WHERE ds=? AND substr(tbl,1,?)=?"
                );
                q.bind(1, ds);
                q.bind(2, static_cast<long long>(prefix.size()));
                q.bind(3, prefix);
                while (q.executeStep())
                    out.push_back(q.getColumn(0).getString());
            }

            FlatMap cellsFlatMapLocked(std::string const& ds, std::string const& tbl) const {
                FlatMap out;
                try {
                    SQLite::Statement q(
                        *this->mDb, "SELECT key,tag,val FROM js_cells WHERE ds=? AND tbl=? AND tomb=0"
                    );
                    q.bind(1, ds);
                    q.bind(2, tbl);
                    while (q.executeStep()) {
                        out[q.getColumn(0).getString()] = FlatSlot{
                            q.getColumn(1).getInt64(), q.getColumn(2).getString()
                        };
                    }
                } catch (SQLite::Exception const&) {
                }
                return out;
            }

            std::optional<nlohmann::ordered_json> materializeTableLocked(
                std::string const& ds, std::string const& tbl
            ) const {
                MatNode root;
                root.ptr.clear();
                try {
                    SQLite::Statement q(
                        *this->mDb,
                        "SELECT key,tomb,tag,val,wall,logic,node,fence FROM js_cells WHERE ds=? AND tbl=?"
                    );
                    q.bind(1, ds);
                    q.bind(2, tbl);
                    while (q.executeStep()) {
                        std::string key = q.getColumn(0).getString();
                        MatRow row;
                        row.tomb = q.getColumn(1).getInt() != 0;
                        row.tag = q.getColumn(2).getInt64();
                        row.val = q.getColumn(3).getString();
                        row.version = CellVersion{
                            q.getColumn(4).getInt64(),
                            static_cast<std::uint32_t>(q.getColumn(5).getInt64()),
                            static_cast<NodeId>(q.getColumn(6).getInt64()),
                            static_cast<std::uint64_t>(q.getColumn(7).getInt64())
                        };

                        if (key.empty()) {
                            root.self = std::move(row);
                            continue;
                        }
                        MatNode* cur = &root;
                        std::string curPtr;
                        std::size_t pos = 1;
                        for (;;) {
                            std::size_t next = key.find('/', pos);
                            std::size_t end = next == std::string::npos ? key.size() : next;
                            std::string seg = key.substr(pos, end - pos);
                            std::string childPtr = curPtr + "/" + seg;
                            MatNode* child = &cur->children[seg];
                            child->ptr = childPtr;
                            cur = child;
                            curPtr = std::move(childPtr);
                            if (next == std::string::npos)
                                break;
                            pos = next + 1;
                        }
                        cur->self = std::move(row);
                    }
                } catch (SQLite::Exception const&) {
                    return std::nullopt;
                }

                auto result = evalNode(root, std::nullopt);
                if (!result.has_value())
                    return nlohmann::ordered_json::object();
                return result;
            }

            void projectTableLocked(DatasetState& dataset, std::string const& tbl) {
                if (!validLogicalFile(dataset.name, tbl))
                    return;

                std::string localRel;
                if (dataset.name == "json:cdk") {
                    localRel = "cdk.json";
                } else if (dataset.name == "json:notice") {
                    localRel = "notice.json";
                } else if (dataset.name == "json:script") {
                    localRel = tbl;
                } else {
                    std::string_view rest(tbl.data() + 11, tbl.size() - 11);
                    std::size_t slash = rest.find('/');
                    if (slash == std::string_view::npos)
                        return;
                    std::string_view owner = rest.substr(0, slash);
                    std::string fileName(rest.substr(slash + 1));
                    std::string encScript;
                    if (!extractScriptEnc(fileName, encScript))
                        return;

                    if (owner.starts_with("x-")) {
                        std::string xuid;
                        if (!validEncSegment(owner.substr(2), &xuid))
                            return;
                        auto localUuid = IdentityStore::getInstance().localUuidOf(xuid);
                        if (!localUuid.has_value() || localUuid->empty())
                            return;
                        localRel = "playerdata/player-" + encodeComp(*localUuid) + "/" + fileName;
                    } else {
                        std::string_view lrest = owner.substr(2);
                        std::size_t dash = lrest.find('-');
                        if (dash == std::string_view::npos)
                            return;
                        std::string uuid;
                        if (!validEncSegment(lrest.substr(dash + 1), &uuid))
                            return;
                        localRel = "playerdata/player-" + encodeComp(uuid) + "/" + fileName;
                    }
                }

                auto slot = this->getOrCreateSlotLocked(dataset.name, localRel);
                auto mat = this->materializeTableLocked(dataset.name, tbl);
                nlohmann::ordered_json json = mat.has_value() ? std::move(*mat) : nlohmann::ordered_json::object();

                auto instances = slot->instances;
                if (!instances.empty()) {
                    for (auto* inst : instances) {
                        if (!inst)
                            continue;
                        auto w = inst->writeSynced(json);
                        if (!w.has_value())
                            SyncRuntime::getInstance().logWarn(
                                "DatabaseSync failed to write synced json instance: " + w.error().message()
                            );
                    }
                } else if (dataset.name == "json:script" || dataset.name == "json:playerdata") {
                    auto path = this->mDataDir / "script" / std::filesystem::path(localRel);
                    auto saved = writeDiskJson(path, json);
                    if (!saved.has_value())
                        SyncRuntime::getInstance().logWarn(
                            "DatabaseSync failed to write synced json file: " + saved.error().message()
                        );
                }

                slot->logicalFile = tbl;
                slot->baseline = flattenJson(json, slot->isCdk);
            }

            mutable std::mutex mMutex;
            std::unique_ptr<SQLite::Database> mDb;
            std::filesystem::path mDataDir;
            NodeId mNodeId = 1;
            std::vector<std::string> mDatasetNames;
            std::unordered_map<std::string, DatasetState*> mStates;
            std::map<std::pair<std::string, std::string>, std::shared_ptr<JsonSlot>> mSlots;
            std::unordered_map<JsonStorage*, std::shared_ptr<JsonSlot>> mBindings;
        };
    }

    JsonSyncSource::JsonSyncSource() = default;

    JsonSyncSource::~JsonSyncSource() {
        this->closeEngine();
    }

    bool JsonSyncSource::isSupportedDataset(std::string_view name) noexcept {
        return json_sync_detail::JsonSyncEngine::isSupportedDatasetName(name);
    }

    std::string_view JsonSyncSource::kind() const noexcept {
        return "json";
    }

    ll::Expected<std::vector<std::string>> JsonSyncSource::datasets() {
        if (!this->mEngine)
            return std::vector<std::string>{};
        return this->mEngine->datasetNames();
    }

    ll::Expected<void> JsonSyncSource::apply(std::string_view dataset, ChangeSet const& changeSet) {
        auto* state = SyncRuntime::getInstance().dataset(dataset);
        if (!state || state->kind != "json")
            return ll::makeStringError("json sync dataset is not registered: " + std::string(dataset));
        return this->applyBatch(*state, changeSet, true, true);
    }

    ll::Expected<void> JsonSyncSource::open(std::filesystem::path const& dbPath) {
        auto engine = makeShared<json_sync_detail::JsonSyncEngine>();
        auto opened = engine->open(dbPath, dbPath.parent_path().parent_path());
        if (!opened.has_value())
            return ll::forwardError(opened.error());
        this->mEngine = std::move(engine);
        return {};
    }

    void JsonSyncSource::prepareDataset(DatasetState& dataset) {
        if (this->mEngine)
            this->mEngine->prepareDataset(dataset);
    }

    void JsonSyncSource::closeEngine() {
        if (this->mEngine)
            this->mEngine->close();
    }

    ll::Expected<void> JsonSyncSource::initialize(DatasetState& dataset) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->initialize(dataset);
    }

    ll::Expected<void> JsonSyncSource::claim(
        DatasetState& dataset, std::string const& xuid, std::string const& localUuid
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->claim(dataset, xuid, localUuid);
    }

    void JsonSyncSource::shutdown() {
        this->closeEngine();
    }

    ll::Expected<Seq> JsonSyncSource::readApplied(DatasetState& dataset, OriginId origin) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->readApplied(dataset, origin);
    }

    ll::Expected<std::vector<std::pair<OriginId, Seq>>> JsonSyncSource::listApplied(DatasetState& dataset) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->listApplied(dataset);
    }

    ll::Expected<void> JsonSyncSource::writeAppliedBatch(
        DatasetState& dataset, std::vector<std::pair<OriginId, Seq>> const& applied
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->writeAppliedBatch(dataset, applied);
    }

    ll::Expected<std::vector<ChangeSet>> JsonSyncSource::readJournal(
        DatasetState& dataset, OriginId origin, Seq fromSeq, Seq toSeq, std::size_t limit
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->readJournal(dataset, origin, fromSeq, toSeq, limit);
    }

    ll::Expected<std::vector<JournalExtent>> JsonSyncSource::journalExtents(DatasetState& dataset) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->journalExtents(dataset);
    }

    ll::Expected<std::optional<JournalExtent>> JsonSyncSource::journalExtentFor(
        DatasetState& dataset, OriginId origin
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync archive is not initialized");
        return this->mEngine->journalExtentFor(dataset, origin);
    }

    ll::Expected<Seq> JsonSyncSource::journalCountCutoff(
        DatasetState& dataset, OriginId origin, std::size_t keep
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->journalCountCutoff(dataset, origin, keep);
    }

    ll::Expected<Seq> JsonSyncSource::journalWallCutoff(
        DatasetState& dataset, OriginId origin, std::int64_t wallCutoff
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->journalWallCutoff(dataset, origin, wallCutoff);
    }

    ll::Expected<std::optional<CompactionFloor>> JsonSyncSource::trimJournal(
        DatasetState& dataset, OriginId origin, Seq upTo
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->trimJournal(dataset, origin, upTo);
    }

    ll::Expected<void> JsonSyncSource::applyBatch(
        DatasetState& dataset, ChangeSet const& changeSet,
        bool writeJournal, bool updateApplied
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->applyBatch(dataset, changeSet, writeJournal, updateApplied);
    }

    ll::Expected<void> JsonSyncSource::applyBatchMany(
        DatasetState& dataset, std::vector<ChangeSet> const& changeSets,
        bool writeJournal, bool updateApplied
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->applyBatchMany(dataset, changeSets, writeJournal, updateApplied);
    }

    ll::Expected<void> JsonSyncSource::installSnapshot(
        DatasetState& dataset, OriginId origin, std::vector<RowChange> const& rows, Seq watermarkSeq
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->installSnapshot(dataset, origin, rows, watermarkSeq);
    }

    ll::Expected<OriginDigest> JsonSyncSource::originDigest(DatasetState& dataset, OriginId origin) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->originDigest(dataset, origin);
    }

    ll::Expected<SnapshotPage> JsonSyncSource::snapshotPage(
        DatasetState& dataset, OriginId onlyOrigin,
        std::string const& afterKey, std::size_t limit
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->snapshotPage(dataset, onlyOrigin, afterKey, limit);
    }

    ll::Expected<std::uint64_t> JsonSyncSource::cellCount(DatasetState& dataset) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->cellCount(dataset);
    }

    ll::Expected<RowExplanation> JsonSyncSource::explainRow(
        DatasetState& dataset, std::string_view table, std::string_view key
    ) {
        if (!this->mEngine)
            return ll::makeStringError("json sync engine is not open");
        return this->mEngine->explainRow(dataset, table, key);
    }

    namespace json_sync_detail {
        std::shared_ptr<JsonSyncEngine> hookEngine(std::string_view dataset) {
            if (!dataset.empty()) {
                auto& runtime = SyncRuntime::getInstance();
                if (!runtime.enabled() || !runtime.config().hasDataset(dataset))
                    return {};
            } else {
                auto& runtime = SyncRuntime::getInstance();
                if (!runtime.enabled())
                    return {};
            }
            auto src = std::static_pointer_cast<JsonSyncSource>(SyncSourceRegistry::getInstance().source("json"));
            if (!src)
                return {};
            return src->engine();
        }
    }

    namespace jsonhook {
        void trackFile(JsonStorage* storage, std::string_view dataset, std::string_view logicalFile) {
            auto engine = json_sync_detail::hookEngine(dataset);
            if (!engine)
                return;
            engine->trackFile(storage, dataset, logicalFile);
        }

        void trackScript(JsonStorage* storage, std::string_view relative) {
            std::string_view dataset;
            if (relative.starts_with("storage/"))
                dataset = "json:script";
            else if (relative.starts_with("playerdata/player-"))
                dataset = "json:playerdata";
            if (dataset.empty())
                return;

            auto engine = json_sync_detail::hookEngine(dataset);
            if (!engine)
                return;
            engine->trackScript(storage, relative);
        }

        void onLoad(JsonStorage* storage) {
            auto engine = json_sync_detail::hookEngine("");
            if (!engine)
                return;
            engine->onLoad(storage);
        }

        void onDestroy(JsonStorage* storage) {
            auto engine = json_sync_detail::hookEngine("");
            if (!engine)
                return;
            engine->onDestroy(storage);
        }

        ll::Expected<void> onSave(JsonStorage& storage) {
            auto engine = json_sync_detail::hookEngine("");
            if (!engine)
                return {};
            return engine->onSave(storage);
        }
    }
}
