#include <bit>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "LOICollectionA/data/sync/SyncCodec.h"

namespace LOICollection::data::sync::detail {
    constexpr std::size_t kMaxStringBytes = 16u << 20;
    constexpr std::size_t kMaxRows = 1u << 20;
    constexpr std::size_t kMaxCells = 4096;

    class Writer {
    public:
        void u8(std::uint8_t value) {
            this->mData.push_back(static_cast<char>(value));
        }

        void u32(std::uint32_t value) {
            for (int i = 0; i < 4; ++i)
                this->mData.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
        }

        void u64(std::uint64_t value) {
            for (int i = 0; i < 8; ++i)
                this->mData.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
        }

        void i32(std::int32_t value) { this->u32(static_cast<std::uint32_t>(value)); }
        void i64(std::int64_t value) { this->u64(static_cast<std::uint64_t>(value)); }

        void real(double value) { this->u64(std::bit_cast<std::uint64_t>(value)); }

        void str(std::string_view value) {
            this->u32(static_cast<std::uint32_t>(value.size()));
            this->mData.append(value);
        }

        std::string take() { return std::move(this->mData); }

    private:
        std::string mData;
    };

    class Reader {
    public:
        explicit Reader(std::string_view data) : mData(data) {}

        bool u8(std::uint8_t& out) {
            if (this->mData.size() < 1)
                return false;
            out = static_cast<std::uint8_t>(this->mData[0]);
            this->mData.remove_prefix(1);
            return true;
        }

        bool u32(std::uint32_t& out) {
            if (this->mData.size() < 4)
                return false;
            out = 0;
            for (int i = 0; i < 4; ++i)
                out |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(this->mData[i])) << (i * 8);
            this->mData.remove_prefix(4);
            return true;
        }

        bool u64(std::uint64_t& out) {
            if (this->mData.size() < 8)
                return false;
            out = 0;
            for (int i = 0; i < 8; ++i)
                out |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(this->mData[i])) << (i * 8);
            this->mData.remove_prefix(8);
            return true;
        }

        bool i32(std::int32_t& out) {
            std::uint32_t value = 0;
            if (!this->u32(value))
                return false;
            out = static_cast<std::int32_t>(value);
            return true;
        }

        bool i64(std::int64_t& out) {
            std::uint64_t value = 0;
            if (!this->u64(value))
                return false;
            out = static_cast<std::int64_t>(value);
            return true;
        }

        bool real(double& out) {
            std::uint64_t value = 0;
            if (!this->u64(value))
                return false;
            out = std::bit_cast<double>(value);
            return true;
        }

        bool str(std::string& out) {
            std::uint32_t size = 0;
            if (!this->u32(size) || size > kMaxStringBytes || this->mData.size() < size)
                return false;
            out.assign(this->mData.data(), size);
            this->mData.remove_prefix(size);
            return true;
        }

        std::string_view remaining() const noexcept { return this->mData; }
        bool done() const noexcept { return this->mData.empty(); }

    private:
        std::string_view mData;
    };

    ll::Expected<void> finish(Reader& reader) {
        if (!reader.done())
            return ll::makeStringError("sync payload has trailing bytes");
        return {};
    }
}

namespace LOICollection::data::sync {
    using namespace detail;

    ll::Expected<std::string> encodeChangeSet(ChangeSet const& changeSet) {
        Writer writer;
        writer.u64(changeSet.origin);
        writer.u64(changeSet.seq);
        writer.i64(changeSet.hlc.wall);
        writer.u32(changeSet.hlc.logic);
        writer.u32(static_cast<std::uint32_t>(changeSet.rows.size()));

        for (auto const& row : changeSet.rows) {
            writer.str(row.table);
            writer.str(row.key);
            writer.u8(static_cast<std::uint8_t>(row.kind));
            writer.u32(static_cast<std::uint32_t>(row.cells.size()));
            for (auto const& cell : row.cells) {
                writer.i32(cell.key);
                writer.u8(static_cast<std::uint8_t>(cell.type));
                writer.i64(cell.intValue);
                writer.real(cell.realValue);
                writer.str(cell.textValue);
            }
        }

        return writer.take();
    }

    ll::Expected<ChangeSet> decodeChangeSet(std::string_view data) {
        Reader reader(data);
        ChangeSet changeSet;
        std::uint64_t origin = 0;
        std::uint64_t seq = 0;
        std::uint32_t count = 0;
        if (!reader.u64(origin) || !reader.u64(seq) || !reader.i64(changeSet.hlc.wall)
            || !reader.u32(changeSet.hlc.logic) || !reader.u32(count))
            return ll::makeStringError("truncated changeset header");

        if (count > kMaxRows)
            return ll::makeStringError("changeset row count exceeds limit");

        changeSet.origin = origin;
        changeSet.seq = seq;
        changeSet.rows.reserve(count);

        for (std::uint32_t i = 0; i < count; ++i) {
            RowChange row;
            std::uint8_t kind = 0;
            std::uint32_t cellCount = 0;
            if (!reader.str(row.table) || !reader.str(row.key) || !reader.u8(kind)
                || !reader.u32(cellCount))
                return ll::makeStringError("truncated row change");

            if (kind > static_cast<std::uint8_t>(ChangeKind::Clear))
                return ll::makeStringError("invalid row change kind");
            if (cellCount > kMaxCells)
                return ll::makeStringError("row change cell count exceeds limit");

            row.kind = static_cast<ChangeKind>(kind);
            row.cells.reserve(cellCount);
            for (std::uint32_t j = 0; j < cellCount; ++j) {
                BlockProp cell;
                std::uint8_t type = 0;
                if (!reader.i32(cell.key) || !reader.u8(type) || !reader.i64(cell.intValue)
                    || !reader.real(cell.realValue) || !reader.str(cell.textValue))
                    return ll::makeStringError("truncated cell");

                if (type > static_cast<std::uint8_t>(PayloadType::Blob))
                    return ll::makeStringError("invalid payload type");
                cell.type = static_cast<PayloadType>(type);
                row.cells.push_back(std::move(cell));
            }
            changeSet.rows.push_back(std::move(row));
        }

        if (auto done = finish(reader); !done.has_value())
            return ll::makeStringError(done.error().message());

        return changeSet;
    }

    ll::Expected<std::string> encodeTableSchema(TableSchema const& schema) {
        Writer writer;
        writer.str(schema.dataset);
        writer.str(schema.name);
        writer.u32(schema.version);
        writer.str(schema.typeName);
        writer.u8(schema.mode);
        writer.u32(static_cast<std::uint32_t>(schema.columns.size()));
        for (auto const& column : schema.columns) {
            writer.str(column.name);
            writer.u8(static_cast<std::uint8_t>(column.affinity));
            writer.u8(column.indexed ? 1 : 0);
        }

        return writer.take();
    }

    ll::Expected<TableSchema> decodeTableSchema(std::string_view data) {
        Reader reader(data);
        TableSchema schema;
        std::uint32_t count = 0;
        if (!reader.str(schema.dataset) || !reader.str(schema.name) || !reader.u32(schema.version)
            || !reader.str(schema.typeName) || !reader.u8(schema.mode) || !reader.u32(count))
            return ll::makeStringError("truncated schema header");

        if (count > kMaxCells)
            return ll::makeStringError("schema column count exceeds limit");

        schema.columns.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            ColumnSchema column;
            std::uint8_t affinity = 0;
            std::uint8_t indexed = 0;
            if (!reader.str(column.name) || !reader.u8(affinity) || !reader.u8(indexed))
                return ll::makeStringError("truncated schema column");
            if (affinity > static_cast<std::uint8_t>(ColumnAffinity::Blob))
                return ll::makeStringError("invalid column affinity");
            column.affinity = static_cast<ColumnAffinity>(affinity);
            column.indexed = indexed != 0;
            schema.columns.push_back(std::move(column));
        }

        if (auto done = finish(reader); !done.has_value())
            return ll::makeStringError(done.error().message());

        return schema;
    }

    ll::Expected<std::string> encodeChangeSetList(std::vector<ChangeSet> const& changeSets) {
        Writer writer;
        writer.u32(static_cast<std::uint32_t>(changeSets.size()));
        for (auto const& changeSet : changeSets) {
            auto encoded = encodeChangeSet(changeSet);
            if (!encoded.has_value())
                return ll::forwardError(encoded.error());
            if (encoded->size() > kMaxStringBytes)
                return ll::makeStringError("changeset exceeds payload limit");
            writer.str(*encoded);
        }
        return writer.take();
    }

    ll::Expected<std::vector<ChangeSet>> decodeChangeSetList(std::string_view data) {
        Reader reader(data);
        std::uint32_t count = 0;
        if (!reader.u32(count) || count > kMaxRows)
            return ll::makeStringError("invalid changeset list header");

        std::vector<ChangeSet> out;
        out.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::string encoded;
            if (!reader.str(encoded))
                return ll::makeStringError("truncated changeset list");
            auto changeSet = decodeChangeSet(encoded);
            if (!changeSet.has_value())
                return ll::forwardError(changeSet.error());
            out.push_back(std::move(*changeSet));
        }

        if (auto done = finish(reader); !done.has_value())
            return ll::makeStringError(done.error().message());

        return out;
    }
}
