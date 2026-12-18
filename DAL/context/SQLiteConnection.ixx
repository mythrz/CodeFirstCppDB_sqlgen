module;
#include <meta>
#include <sqlgen.hpp>
#include <sqlgen/sqlite/to_sql.hpp>
#include <sqlite3.h>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/stat.h>
#endif

export module codefirst.dal:sqlite_connection;

import std;
import codefirst.core;
import :schema_traits;
export import :sqlite_statement;

export namespace DAL
{
    enum class TransactionMode
    {
        Deferred,
        Immediate,
        Exclusive
    };

    enum class WalCheckpointMode
    {
        Passive,
        Full,
        Restart,
        Truncate
    };

    struct TableIndexInfo
    {
        std::string name;
        bool unique = false;
        std::string origin;
        bool partial = false;
    };

    struct SQLiteConnectionOptions
    {
        bool foreign_keys = true;
        std::chrono::milliseconds busy_timeout{ 0 };
        bool wal_mode = false;
        bool read_only = false;
        bool create_if_missing = true;
        bool no_follow = true;
        bool owner_only_permissions = false;
        bool defensive = true;
        bool trusted_schema = false;
        bool allow_dqs = false;
        bool allow_load_extension = false;
        int max_attached = 0;
        std::function<void(std::string_view sql, std::chrono::nanoseconds elapsed)> on_query{};
    };

    struct RowCount
    {
        std::size_t count = 0;
    };

    struct TableColumnInfo
    {
        std::int64_t cid = 0;
        std::string name;
        std::string type;
        bool not_null = false;
        std::optional<std::string> default_value;
        std::int64_t pk_index = 0;
    };

    // SQLiteConnection owns a native sqlite3* handle directly via RAII and satisfies
    // the DAL::Repositories::DatabaseConnection / TransactionalConnection / SavepointConnection concepts.
    class SQLiteConnection : public std::enable_shared_from_this<SQLiteConnection>
    {
    public:
        explicit SQLiteConnection(sqlite3* db) noexcept
            : db_(db)
            , is_open_(db != nullptr)
        {
        }

        SQLiteConnection(const SQLiteConnection&) = delete;
        SQLiteConnection& operator=(const SQLiteConnection&) = delete;
        SQLiteConnection(SQLiteConnection&&) = delete;
        SQLiteConnection& operator=(SQLiteConnection&&) = delete;

        ~SQLiteConnection() noexcept
        {
            close();
        }

        void finalize_active_cursors() const noexcept
        {
            for (auto* stmt : active_cursors_)
            {
                if (stmt != nullptr)
                {
                    stmt->finalize();
                }
            }
            active_cursors_.clear();
        }

        [[nodiscard]] int variable_limit() const noexcept
        {
            if (!is_open() || db_ == nullptr)
            {
                return 999;
            }
            const int lim = sqlite3_limit(db_, SQLITE_LIMIT_VARIABLE_NUMBER, -1);
            return lim > 0 ? lim : 999;
        }

        [[nodiscard]] int native_txn_state() const noexcept
        {
            if (!is_open() || db_ == nullptr)
            {
                return 0;
            }
            return sqlite3_txn_state(db_, "main");
        }

        void close() noexcept
        {
            if (!is_open_ && db_ == nullptr)
            {
                return;
            }
            finalize_active_cursors();
            if (db_ != nullptr)
            {
                if (sqlite3_get_autocommit(db_) == 0)
                {
                    char* errmsg = nullptr;
                    (void)sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, &errmsg);
                    if (errmsg != nullptr)
                    {
                        sqlite3_free(errmsg);
                    }
                }
                sqlite3_close_v2(db_);
                db_ = nullptr;
            }
            is_open_ = false;
        }

        [[nodiscard]] static std::expected<std::shared_ptr<SQLiteConnection>, Core::DbError> connect(const std::string& dbPath)
        {
            return connect(dbPath, SQLiteConnectionOptions{});
        }

        template<std::same_as<std::filesystem::path> PathT>
        [[nodiscard]] static std::expected<std::shared_ptr<SQLiteConnection>, Core::DbError> connect(
            const PathT& dbPath, const SQLiteConnectionOptions& options = {})
        {
            return connect(dbPath.string(), options);
        }

        [[nodiscard]] static std::expected<std::shared_ptr<SQLiteConnection>, Core::DbError> open_in_memory(
            const SQLiteConnectionOptions& options = {})
        {
            return connect(std::string{ ":memory:" }, options);
        }

        void set_query_tracer(std::move_only_function<void(std::string_view sql, std::chrono::nanoseconds elapsed)> tracer)
        {
            query_tracer_ = std::move(tracer);
        }

        [[nodiscard]] static std::expected<std::shared_ptr<SQLiteConnection>, Core::DbError> connect(
            const std::string& dbPath, const SQLiteConnectionOptions& options)
        {
            if (dbPath.empty() || dbPath.find('\0') != std::string::npos)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Invalid SQLite database path") };
            }
            if (options.read_only && options.wal_mode)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(
                    "Cannot enable WAL journal mode on a read-only SQLite connection") };
            }
            if (options.read_only && options.owner_only_permissions)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(
                    "Cannot modify file permissions on a read-only SQLite connection") };
            }

            int open_flags = options.read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE;
            if (!options.read_only && options.create_if_missing)
            {
                open_flags |= SQLITE_OPEN_CREATE;
            }
#ifdef SQLITE_OPEN_NOFOLLOW
            if (options.no_follow)
            {
                open_flags |= SQLITE_OPEN_NOFOLLOW;
            }
#endif

            sqlite3* raw_db = nullptr;
            const int open_rc = sqlite3_open_v2(dbPath.c_str(), &raw_db, open_flags, nullptr);
            if (open_rc != SQLITE_OK || raw_db == nullptr)
            {
                const std::string msg = raw_db != nullptr ? sqlite3_errmsg(raw_db) : "Failed to open SQLite database";
                const int ext = raw_db != nullptr ? sqlite3_extended_errcode(raw_db) : open_rc;
                if (raw_db != nullptr)
                {
                    sqlite3_close_v2(raw_db);
                }
                return std::unexpected<Core::DbError>{ Core::DbError::create(Core::DbErrorCode::ConnectionError, msg, ext) };
            }
            (void)sqlite3_extended_result_codes(raw_db, 1);

            auto handle = std::make_shared<SQLiteConnection>(raw_db);

            auto apply_db_config = [raw_db](int op, int val, std::string_view name) -> std::expected<void, Core::DbError>
            {
                const int rc = sqlite3_db_config(raw_db, op, val, nullptr);
                if (rc != SQLITE_OK)
                {
                    return std::unexpected<Core::DbError>{ Core::DbError::create(
                        Core::DbErrorCode::ConnectionError,
                        std::format("Failed to configure SQLite {}", name),
                        sqlite3_extended_errcode(raw_db)) };
                }
                return {};
            };

#ifdef SQLITE_DBCONFIG_DEFENSIVE
            if (auto r = apply_db_config(SQLITE_DBCONFIG_DEFENSIVE, options.defensive ? 1 : 0, "DEFENSIVE"); !r)
            {
                return std::unexpected<Core::DbError>{ r.error() };
            }
#endif
#ifdef SQLITE_DBCONFIG_TRUSTED_SCHEMA
            if (auto r = apply_db_config(SQLITE_DBCONFIG_TRUSTED_SCHEMA, options.trusted_schema ? 1 : 0, "TRUSTED_SCHEMA"); !r)
            {
                return std::unexpected<Core::DbError>{ r.error() };
            }
#endif
#ifdef SQLITE_DBCONFIG_DQS_DML
            if (auto r = apply_db_config(SQLITE_DBCONFIG_DQS_DML, options.allow_dqs ? 1 : 0, "DQS_DML"); !r)
            {
                return std::unexpected<Core::DbError>{ r.error() };
            }
#endif
#ifdef SQLITE_DBCONFIG_DQS_DDL
            if (auto r = apply_db_config(SQLITE_DBCONFIG_DQS_DDL, options.allow_dqs ? 1 : 0, "DQS_DDL"); !r)
            {
                return std::unexpected<Core::DbError>{ r.error() };
            }
#endif
#ifdef SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION
            if (auto r =
                    apply_db_config(SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, options.allow_load_extension ? 1 : 0, "ENABLE_LOAD_EXTENSION");
                !r)
            {
                return std::unexpected<Core::DbError>{ r.error() };
            }
#endif
            if (options.max_attached >= 0)
            {
                (void)sqlite3_limit(raw_db, SQLITE_LIMIT_ATTACHED, options.max_attached);
            }

#if defined(__unix__) || defined(__APPLE__)
            if (options.owner_only_permissions)
            {
                const char* resolved = sqlite3_db_filename(raw_db, "main");
                if (resolved != nullptr && resolved[0] != '\0')
                {
                    if (::chmod(resolved, S_IRUSR | S_IWUSR) != 0)
                    {
                        return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                            "Failed to set owner-only (0600) permissions on SQLite database file") };
                    }
                }
            }
#endif

            if (options.foreign_keys)
            {
                if (auto fk_res = handle->enable_foreign_keys(); !fk_res)
                {
                    return std::unexpected<Core::DbError>{ fk_res.error() };
                }
            }
            if (options.busy_timeout.count() > 0)
            {
                if (auto bt_res = handle->set_busy_timeout(options.busy_timeout); !bt_res)
                {
                    return std::unexpected<Core::DbError>{ bt_res.error() };
                }
            }
            if (options.wal_mode)
            {
                if (auto wal_res = handle->enable_wal_mode(); !wal_res)
                {
                    return std::unexpected<Core::DbError>{ wal_res.error() };
                }
            }
            if (options.on_query)
            {
                handle->set_query_tracer(
                    [cb = options.on_query](std::string_view sql, std::chrono::nanoseconds elapsed)
                    {
                        cb(sql, elapsed);
                    });
            }
            return handle;
        }

        [[nodiscard]] sqlite3* native_handle() const noexcept
        {
            return is_open() ? db_ : nullptr;
        }

        template<typename DTO>
        [[nodiscard]] static std::expected<std::vector<std::string>, Core::DbError> schema_ddl()
        {
            return detail::build_table_ddl_statements<DTO>();
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> ensure_table_created()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot create table: database connection is closed") };
            }
            auto stmts_res = detail::build_table_ddl_statements<DTO>();
            if (!stmts_res)
            {
                return std::unexpected<Core::DbError>{ stmts_res.error() };
            }
            for (const auto& stmt_sql : *stmts_res)
            {
                if (auto res = execute_prepared(stmt_sql); !res)
                {
                    return res;
                }
            }
            return {};
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> ensure_table_only_created()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot create table: database connection is closed") };
            }
            auto parts_res = detail::build_table_ddl_parts<DTO>();
            if (!parts_res)
            {
                return std::unexpected<Core::DbError>{ parts_res.error() };
            }
            return execute_prepared(parts_res->create_table_sql);
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> ensure_table_indexes_created()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot create table indexes: database connection is closed") };
            }
            auto parts_res = detail::build_table_ddl_parts<DTO>();
            if (!parts_res)
            {
                return std::unexpected<Core::DbError>{ parts_res.error() };
            }
            for (const auto& idx_sql : parts_res->index_sqls)
            {
                if (auto res = execute_prepared(idx_sql); !res)
                {
                    return res;
                }
            }
            return {};
        }

        [[nodiscard]] std::expected<bool, Core::DbError> table_exists_nocase(std::string_view table_name) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot check table existence: database connection is closed") };
            }
            const std::array<DynamicCell, 1> params{ DynamicCell{ std::string{ table_name } } };
            auto res = query_rows(
                "SELECT 1 FROM main.sqlite_schema WHERE type = 'table' AND name = ? COLLATE NOCASE LIMIT 1;",
                std::span<const DynamicCell>{ params });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            return !res->rows.empty();
        }

        template<rfl::internal::StringLiteral IndexName, typename DTO, typename... ColTypes>
            requires(sizeof...(ColTypes) >= 1)
        [[nodiscard]] std::expected<void, Core::DbError> ensure_index_created(bool unique, const ColTypes&...)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot create index: database connection is closed") };
            }
            if (auto idx_chk = detail::validate_ddl_identifier(IndexName.string_view()); !idx_chk)
            {
                return idx_chk;
            }
            if (auto dto_chk = detail::validate_dto_ddl_identifiers<DTO>(); !dto_chk)
            {
                return dto_chk;
            }
            const std::string sql = sqlgen::sqlite::to_sql(
                sqlgen::CreateIndex<IndexName, DTO, sqlgen::Nothing, ColTypes...>{
                    .unique_ = unique, .if_not_exists_ = true, .where_ = sqlgen::Nothing{} });
            return execute_prepared(sql);
        }

        template<rfl::internal::StringLiteral IndexName, typename DTO, typename WhereCond, typename... ColTypes>
            requires(sizeof...(ColTypes) >= 1)
        [[nodiscard]] std::expected<void, Core::DbError> ensure_filtered_index_created(
            bool unique, const WhereCond& where_cond, const ColTypes&...)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot create index: database connection is closed") };
            }
            if (auto idx_chk = detail::validate_ddl_identifier(IndexName.string_view()); !idx_chk)
            {
                return idx_chk;
            }
            if (auto dto_chk = detail::validate_dto_ddl_identifiers<DTO>(); !dto_chk)
            {
                return dto_chk;
            }
            std::string base_sql = sqlgen::sqlite::to_sql(
                sqlgen::CreateIndex<IndexName, DTO, sqlgen::Nothing, ColTypes...>{
                    .unique_ = unique, .if_not_exists_ = true, .where_ = sqlgen::Nothing{} });
            while (!base_sql.empty() &&
                   (base_sql.back() == ' ' || base_sql.back() == '\t' || base_sql.back() == '\n' || base_sql.back() == '\r'))
            {
                base_sql.pop_back();
            }
            if (!base_sql.empty() && base_sql.back() == ';')
            {
                base_sql.pop_back();
            }
            detail::SqlAstCompiler ddl_compiler(/*inline_ddl_literals=*/true);
            auto where_sql = ddl_compiler.template compile_where_expr<DTO>(where_cond);
            if (!where_sql)
            {
                return std::unexpected<Core::DbError>{ where_sql.error() };
            }
            base_sql += " WHERE ";
            base_sql += *where_sql;
            base_sql += ";";
            return execute_prepared(base_sql);
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> ensure_table_dropped()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot drop table: database connection is closed") };
            }
            if (auto dto_chk = detail::validate_dto_ddl_identifiers<DTO>(); !dto_chk)
            {
                return dto_chk;
            }
            const std::string sql = sqlgen::sqlite::to_sql(
                sqlgen::Drop<DTO>{ .what_ = sqlgen::transpilation::get_table_or_view<DTO>(), .cascade_ = false, .if_exists_ = true });
            return execute_prepared(sql);
        }

        [[nodiscard]] std::expected<void, Core::DbError> enable_foreign_keys()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot enable foreign keys: database connection is closed") };
            }
            return exec_cstr("PRAGMA foreign_keys = ON;");
        }

        [[nodiscard]] std::expected<void, Core::DbError> begin_transaction(TransactionMode mode = TransactionMode::Deferred)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot begin transaction: database connection is closed") };
            }
            if (in_transaction())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Transaction is already active") };
            }
            switch (mode)
            {
            case TransactionMode::Deferred:
                return exec_cstr("BEGIN TRANSACTION;");
            case TransactionMode::Immediate:
                return exec_cstr("BEGIN IMMEDIATE;");
            case TransactionMode::Exclusive:
                return exec_cstr("BEGIN EXCLUSIVE;");
            }
            return exec_cstr("BEGIN TRANSACTION;");
        }

        [[nodiscard]] std::expected<void, Core::DbError> begin_immediate_transaction()
        {
            return begin_transaction(TransactionMode::Immediate);
        }

        [[nodiscard]] std::expected<void, Core::DbError> commit()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot commit transaction: database connection is closed") };
            }
            if (!in_transaction())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("No active transaction to commit") };
            }
            return exec_cstr("COMMIT;");
        }

        [[nodiscard]] std::expected<void, Core::DbError> rollback()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                    "Cannot rollback transaction: database connection is closed") };
            }
            if (!in_transaction())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("No active transaction to rollback") };
            }
            finalize_active_cursors();
            return exec_cstr("ROLLBACK;");
        }

        [[nodiscard]] bool in_transaction() const noexcept
        {
            if (!is_open())
            {
                return false;
            }
            return sqlite3_get_autocommit(db_) == 0;
        }

        [[nodiscard]] bool is_open() const noexcept
        {
            return is_open_ && db_ != nullptr;
        }

        template<typename DTO>
        [[nodiscard]] std::expected<std::vector<DTO>, Core::DbError> try_fetch_all() const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const std::string sql = sqlgen::sqlite::to_sql(sqlgen::read<std::vector<DTO>>);
            return execute_typed_sql<DTO>(sql);
        }

        template<typename DTO>
        [[nodiscard]] std::vector<DTO> fetch_all() const
        {
            auto res = try_fetch_all<DTO>();
            if (res)
            {
                return std::move(res.value());
            }
            return {};
        }

        template<typename DTO, typename IdType>
        [[nodiscard]] std::expected<std::optional<DTO>, Core::DbError> try_get_by_id(const IdType& id) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            constexpr auto pk_m = DAL::Schema::primary_key_member<DTO>();
            const std::string sql = std::format(
                "SELECT {} FROM \"{}\" WHERE \"{}\" = ? LIMIT 1;",
                build_select_columns_sql<DTO>(),
                std::string_view{ DTO::tablename },
                std::meta::identifier_of(pk_m));
            auto res = execute_typed_sql_bound<DTO>(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_typed_field(db, stmt, 1, id, false);
                });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res.value().empty())
            {
                return std::optional<DTO>{ std::nullopt };
            }
            return std::optional<DTO>{ std::move(res.value().front()) };
        }

        template<typename DTO, typename IdType>
        [[nodiscard]] std::optional<DTO> get_by_id(const IdType& id) const
        {
            auto res = try_get_by_id<DTO>(id);
            if (res)
            {
                return std::move(res.value());
            }
            return std::nullopt;
        }

        template<typename DTO, typename... Parts>
        [[nodiscard]] std::expected<std::optional<DTO>, Core::DbError> try_get_by_composite_id(const Parts&... parts) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            const std::string sql = std::format(
                "SELECT {} FROM \"{}\" WHERE {} LIMIT 1;",
                build_select_columns_sql<DTO>(),
                std::string_view{ DTO::tablename },
                build_key_where_sql<DTO>());
            auto res = execute_typed_sql_bound<DTO>(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_variadic_fields(db, stmt, 1, parts...);
                });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res.value().empty())
            {
                return std::optional<DTO>{ std::nullopt };
            }
            return std::optional<DTO>{ std::move(res.value().front()) };
        }

        template<typename DTO, typename... Parts>
        [[nodiscard]] std::optional<DTO> get_by_composite_id(const Parts&... parts) const
        {
            auto res = try_get_by_composite_id<DTO>(parts...);
            if (res)
            {
                return std::move(res.value());
            }
            return std::nullopt;
        }

        template<typename DTO, rfl::internal::StringLiteral ColLiteral, typename Val>
        [[nodiscard]] std::vector<DTO> fetch_where_equal(const Val& val) const
        {
            if (!is_open())
            {
                return {};
            }
            if (!detail::validate_dto_ddl_identifiers<DTO>().has_value() ||
                !detail::validate_ddl_identifier(ColLiteral.string_view()).has_value())
            {
                return {};
            }
            const std::string sql = std::format(
                "SELECT {} FROM \"{}\" WHERE \"{}\" = ?;",
                build_select_columns_sql<DTO>(),
                std::string_view{ DTO::tablename },
                ColLiteral.string_view());
            auto res = execute_typed_sql_bound<DTO>(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_typed_field(db, stmt, 1, val, false);
                });
            if (res)
            {
                return std::move(res.value());
            }
            return {};
        }

        template<typename DTO, typename Query>
        [[nodiscard]] std::expected<std::vector<DTO>, Core::DbError> try_execute_read(Query&& query) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<Query>(query));
            detail::SqlAstCompiler compiler;
            auto compiled = compiler.compile_statement(dyn_stmt);
            if (!compiled)
            {
                return std::unexpected<Core::DbError>{ compiled.error() };
            }
            return execute_typed_sql_dynamic_bound<DTO>(compiled->sql, compiled->params);
        }

        template<typename OutRowT, typename DTO, typename BaseQuery, typename Cond>
        [[nodiscard]] std::expected<std::vector<OutRowT>, Core::DbError> try_execute_read_where(
            BaseQuery&& base_without_where, const Cond& cond) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<BaseQuery>(base_without_where));
            const auto* sel = rfl::get_if<sqlgen::dynamic::SelectFrom>(&dyn_stmt.variant());
            if (sel == nullptr)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("Expected SelectFrom statement for filtered read") };
            }
            detail::SqlAstCompiler compiler;
            auto sql_res = compiler.compile_select_from(
                *sel,
                false,
                [&]()
                {
                    return compiler.template compile_where_expr<DTO>(cond);
                });
            if (!sql_res)
            {
                return std::unexpected<Core::DbError>{ sql_res.error() };
            }
            *sql_res += ";";
            const auto params = compiler.take_params();
            return execute_typed_sql_dynamic_bound<OutRowT>(*sql_res, params);
        }

        template<typename RowTuple, typename Query>
        [[nodiscard]] std::expected<std::vector<RowTuple>, Core::DbError> try_execute_tuple_read(Query&& query) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<Query>(query));
            detail::SqlAstCompiler compiler;
            auto compiled = compiler.compile_statement(dyn_stmt);
            if (!compiled)
            {
                return std::unexpected<Core::DbError>{ compiled.error() };
            }
            return execute_typed_tuple_sql_bound<RowTuple>(compiled->sql, compiled->params);
        }

        template<typename RowTuple, typename DTO, typename BaseQuery, typename Cond>
        [[nodiscard]] std::expected<std::vector<RowTuple>, Core::DbError> try_execute_tuple_read_where(
            BaseQuery&& base_without_where, const Cond& cond) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<BaseQuery>(base_without_where));
            const auto* sel = rfl::get_if<sqlgen::dynamic::SelectFrom>(&dyn_stmt.variant());
            if (sel == nullptr)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("Expected SelectFrom statement for filtered tuple read") };
            }
            detail::SqlAstCompiler compiler;
            auto sql_res = compiler.compile_select_from(
                *sel,
                false,
                [&]()
                {
                    return compiler.template compile_where_expr<DTO>(cond);
                });
            if (!sql_res)
            {
                return std::unexpected<Core::DbError>{ sql_res.error() };
            }
            *sql_res += ";";
            const auto params = compiler.take_params();
            return execute_typed_tuple_sql_bound<RowTuple>(*sql_res, params);
        }

        template<typename DTO, typename Query>
        [[nodiscard]] std::vector<DTO> execute_read(Query&& query) const
        {
            auto res = try_execute_read<DTO>(std::forward<Query>(query));
            if (res)
            {
                return std::move(res.value());
            }
            return {};
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> try_insert(const DTO& item)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const std::span<const DTO> one{ &item, 1 };
            return execute_insert_batch<DTO>(one, false);
        }

        template<typename DTO>
        [[nodiscard]] auto insert(const DTO& item)
        {
            auto res = try_insert(item);
            if (!res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> try_insert_many(const std::vector<DTO>& items)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            return execute_insert_batch<DTO>(std::span<const DTO>{ items }, false);
        }

        template<typename DTO>
        [[nodiscard]] auto insert_many(const std::vector<DTO>& items)
        {
            auto res = try_insert_many(items);
            if (!res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> try_update(const DTO& item)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return id_chk;
            }

            static constexpr auto km = DAL::Schema::key_members_of<DTO>();
            static constexpr auto nk_members = DAL::Schema::non_key_members_of<DTO>();
            if constexpr (nk_members.empty())
            {
                const std::string sql =
                    std::format("SELECT 1 FROM \"{}\" WHERE {} LIMIT 1;", std::string_view{ DTO::tablename }, build_key_where_sql<DTO>());
                auto exists_res = execute_exists_bound(
                    sql,
                    [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                    {
                        int idx = 1;
                        std::expected<void, Core::DbError> bind_res{};
                        template for (constexpr auto m : km)
                        {
                            if (bind_res)
                            {
                                bind_res = detail::bind_typed_field(db, stmt, idx++, item.[:m:], false);
                            }
                        }
                        return bind_res;
                    });
                if (!exists_res)
                {
                    return std::unexpected<Core::DbError>{ exists_res.error() };
                }
                if (!*exists_res)
                {
                    return std::unexpected<Core::DbError>{ Core::DbError::not_found("Update failed: item not found") };
                }
                return {};
            }
            else
            {
                std::string set_clause;
                std::size_t s_idx = 0;
                template for (constexpr auto m : nk_members)
                {
                    if (s_idx > 0)
                    {
                        set_clause += ", ";
                    }
                    if constexpr (DAL::Schema::has_version_column<DTO>())
                    {
                        if constexpr (m == DAL::Schema::version_member<DTO>())
                        {
                            const std::string_view vn = std::meta::identifier_of(m);
                            set_clause += std::format("\"{}\" = \"{}\" + 1", vn, vn);
                        }
                        else
                        {
                            set_clause += std::format("\"{}\" = ?", std::meta::identifier_of(m));
                        }
                    }
                    else
                    {
                        set_clause += std::format("\"{}\" = ?", std::meta::identifier_of(m));
                    }
                    ++s_idx;
                }
                std::string where_clause = build_key_where_sql<DTO>();
                if constexpr (DAL::Schema::has_version_column<DTO>())
                {
                    constexpr auto vm = DAL::Schema::version_member<DTO>();
                    using VerT = std::remove_cvref_t<decltype(item.[:vm:])>;
                    if constexpr (std::is_integral_v<VerT>)
                    {
                        if (item.[:vm:] == std::numeric_limits<VerT>::max())
                        {
                            return std::unexpected<Core::DbError>{ Core::DbError::version_exhausted(
                                "Optimistic concurrency version counter has reached its maximum representable value") };
                        }
                    }
                    where_clause += std::format(" AND \"{}\" = ?", std::meta::identifier_of(vm));
                }
                const std::string sql =
                    std::format("UPDATE \"{}\" SET {} WHERE {};", std::string_view{ DTO::tablename }, set_clause, where_clause);
                auto upd_res = execute_dml_bound(
                    sql,
                    [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                    {
                        int idx = 1;
                        std::expected<void, Core::DbError> bind_res{};
                        template for (constexpr auto m : nk_members)
                        {
                            if constexpr (DAL::Schema::has_version_column<DTO>())
                            {
                                if constexpr (m != DAL::Schema::version_member<DTO>())
                                {
                                    if (bind_res)
                                    {
                                        bind_res = detail::bind_typed_field(db, stmt, idx++, item.[:m:], false);
                                    }
                                }
                            }
                            else
                            {
                                if (bind_res)
                                {
                                    bind_res = detail::bind_typed_field(db, stmt, idx++, item.[:m:], false);
                                }
                            }
                        }
                        template for (constexpr auto m : km)
                        {
                            if (bind_res)
                            {
                                bind_res = detail::bind_typed_field(db, stmt, idx++, item.[:m:], false);
                            }
                        }
                        if constexpr (DAL::Schema::has_version_column<DTO>())
                        {
                            if (bind_res)
                            {
                                constexpr auto vm = DAL::Schema::version_member<DTO>();
                                bind_res = detail::bind_typed_field(db, stmt, idx++, item.[:vm:], false);
                            }
                        }
                        return bind_res;
                    });
                if (!upd_res)
                {
                    return upd_res;
                }
                if (sqlite3_changes(db_) == 0)
                {
                    if constexpr (DAL::Schema::has_version_column<DTO>())
                    {
                        const std::string check_sql = std::format(
                            "SELECT 1 FROM \"{}\" WHERE {} LIMIT 1;", std::string_view{ DTO::tablename }, build_key_where_sql<DTO>());
                        auto exists_res = execute_exists_bound(
                            check_sql,
                            [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                            {
                                int idx = 1;
                                std::expected<void, Core::DbError> bind_res{};
                                template for (constexpr auto m : km)
                                {
                                    if (bind_res)
                                    {
                                        bind_res = detail::bind_typed_field(db, stmt, idx++, item.[:m:], false);
                                    }
                                }
                                return bind_res;
                            });
                        if (exists_res && *exists_res)
                        {
                            return std::unexpected<Core::DbError>{ Core::DbError::concurrency_conflict(
                                "Update failed: row version was modified by another transaction") };
                        }
                    }
                    return std::unexpected<Core::DbError>{ Core::DbError::not_found("Update failed: item not found") };
                }
                return {};
            }
        }

        template<typename DTO>
        [[nodiscard]] auto update(const DTO& item)
        {
            auto res = try_update(item);
            if (!res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO, typename IdType>
        [[nodiscard]] std::expected<void, Core::DbError> try_delete_by_id(const IdType& id)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return id_chk;
            }
            constexpr auto pk_m = DAL::Schema::primary_key_member<DTO>();
            const std::string sql =
                std::format("DELETE FROM \"{}\" WHERE \"{}\" = ?;", std::string_view{ DTO::tablename }, std::meta::identifier_of(pk_m));
            return execute_dml_bound(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_typed_field(db, stmt, 1, id, false);
                });
        }

        template<typename DTO, typename IdType>
        [[nodiscard]] auto delete_by_id(const IdType& id)
        {
            auto del_res = try_delete_by_id<DTO>(id);
            if (!del_res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(del_res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO, typename... Parts>
        [[nodiscard]] std::expected<void, Core::DbError> try_delete_by_composite_id(const Parts&... parts)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return id_chk;
            }
            const std::string sql =
                std::format("DELETE FROM \"{}\" WHERE {};", std::string_view{ DTO::tablename }, build_key_where_sql<DTO>());
            return execute_dml_bound(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_variadic_fields(db, stmt, 1, parts...);
                });
        }

        template<typename DTO, typename... Parts>
        [[nodiscard]] auto delete_by_composite_id(const Parts&... parts)
        {
            auto del_res = try_delete_by_composite_id<DTO>(parts...);
            if (!del_res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(del_res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO, typename IdType>
        [[nodiscard]] bool exists(const IdType& id) const
        {
            if (!is_open() || !detail::validate_dto_ddl_identifiers<DTO>().has_value())
            {
                return false;
            }
            constexpr auto pk_m = DAL::Schema::primary_key_member<DTO>();
            const std::string sql = std::format(
                "SELECT 1 FROM \"{}\" WHERE \"{}\" = ? LIMIT 1;", std::string_view{ DTO::tablename }, std::meta::identifier_of(pk_m));
            auto res = execute_exists_bound(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_typed_field(db, stmt, 1, id, false);
                });
            return res.has_value() && *res;
        }

        template<typename DTO, typename... Parts>
        [[nodiscard]] bool exists_by_composite_id(const Parts&... parts) const
        {
            if (!is_open() || !detail::validate_dto_ddl_identifiers<DTO>().has_value())
            {
                return false;
            }
            const std::string sql =
                std::format("SELECT 1 FROM \"{}\" WHERE {} LIMIT 1;", std::string_view{ DTO::tablename }, build_key_where_sql<DTO>());
            auto res = execute_exists_bound(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_variadic_fields(db, stmt, 1, parts...);
                });
            return res.has_value() && *res;
        }

        template<typename DTO>
        [[nodiscard]] std::expected<std::size_t, Core::DbError> try_count() const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto query = sqlgen::select_from<DTO>(sqlgen::count() | sqlgen::as<"count">) | sqlgen::to<RowCount>;
            auto res = execute_typed_sql<RowCount>(sqlgen::sqlite::to_sql(query));
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->size() != 1)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown(
                    std::format("Expected 1 row for count query, got {}", res->size())) };
            }
            return res->front().count;
        }

        template<typename DTO>
        [[nodiscard]] std::size_t count() const
        {
            auto res = try_count<DTO>();
            if (res)
            {
                return res.value();
            }
            return 0;
        }

        template<typename DTO, typename Condition>
        [[nodiscard]] std::expected<std::size_t, Core::DbError> try_count_where(const Condition& cond) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto base_query = sqlgen::select_from<DTO>(sqlgen::count() | sqlgen::as<"count">) | sqlgen::to<RowCount>;
            auto res = try_execute_read_where<RowCount, DTO>(std::move(base_query), cond);
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->size() != 1)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown(
                    std::format("Expected 1 row for count query, got {}", res->size())) };
            }
            return res->front().count;
        }

        template<typename DTO, typename ResultT, typename AggExpr>
        [[nodiscard]] std::expected<std::optional<ResultT>, Core::DbError> try_aggregate(const AggExpr& agg_expr) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            using AggRow = detail::SingleValueRow<std::optional<ResultT>>;
            auto query = sqlgen::select_from<DTO>(agg_expr | sqlgen::as<"val">) | sqlgen::to<AggRow>;
            auto res = try_execute_read<AggRow>(std::move(query));
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->size() != 1)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown(
                    std::format("Expected 1 row for aggregate query, got {}", res->size())) };
            }
            return res->front().val;
        }

        template<typename DTO, typename ResultT, typename AggExpr, typename Condition>
        [[nodiscard]] std::expected<std::optional<ResultT>, Core::DbError> try_aggregate_where(
            const AggExpr& agg_expr, const Condition& cond) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            using AggRow = detail::SingleValueRow<std::optional<ResultT>>;
            auto base_query = sqlgen::select_from<DTO>(agg_expr | sqlgen::as<"val">) | sqlgen::to<AggRow>;
            auto res = try_execute_read_where<AggRow, DTO>(std::move(base_query), cond);
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->size() != 1)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown(
                    std::format("Expected 1 row for aggregate query, got {}", res->size())) };
            }
            return res->front().val;
        }

        [[nodiscard]] std::expected<std::int64_t, Core::DbError> try_last_insert_rowid() const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            return static_cast<std::int64_t>(sqlite3_last_insert_rowid(db_));
        }

        template<typename DTO>
            requires DAL::Schema::RelationalEntity<DTO>
        [[nodiscard]] std::expected<void, Core::DbError> try_upsert(const DTO& item)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            const std::span<const DTO> one{ &item, 1 };
            return execute_insert_batch<DTO>(one, true);
        }

        template<typename DTO>
            requires DAL::Schema::RelationalEntity<DTO>
        [[nodiscard]] auto upsert(const DTO& item)
        {
            auto res = try_upsert(item);
            if (!res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO>
            requires DAL::Schema::RelationalEntity<DTO>
        [[nodiscard]] std::expected<void, Core::DbError> try_upsert_many(const std::vector<DTO>& items)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            return execute_insert_batch<DTO>(std::span<const DTO>{ items }, true);
        }

        template<typename DTO>
            requires DAL::Schema::RelationalEntity<DTO>
        [[nodiscard]] auto upsert_many(const std::vector<DTO>& items)
        {
            auto res = try_upsert_many(items);
            if (!res)
            {
                return sqlgen::Result<sqlgen::Nothing>{ sqlgen::error(res.error().message) };
            }
            return sqlgen::Result<sqlgen::Nothing>{ sqlgen::Nothing{} };
        }

        template<typename DTO>
            requires DAL::Schema::SinglePrimaryKey<DTO>
        [[nodiscard]] std::expected<std::int64_t, Core::DbError> try_insert_returning_pk(const DTO& item)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            constexpr auto pk_m = DAL::Schema::primary_key_member<DTO>();
            const std::string returning = std::format("\"{}\"", std::meta::identifier_of(pk_m));
            const std::string sql = build_insert_sql<DTO>(false, returning);
            return execute_single_insert_returning_pk<DTO>(sql, item, "Insert did not produce a row (ignored by trigger or constraint)");
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> try_insert_exact_one(const DTO& item)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return id_chk;
            }
            const std::string sql = build_insert_sql<DTO>(false, "1");
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = bind_dto_fields(stmt.raw(), item, true); !bind_res)
            {
                return bind_res;
            }
            const int step_rc = stmt.step();
            if (step_rc == SQLITE_DONE)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(
                    "Insert did not produce a row (ignored by trigger or constraint)") };
            }
            if (step_rc != SQLITE_ROW)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            const int end_rc = stmt.step();
            if (end_rc != SQLITE_DONE)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            return {};
        }

        template<typename DTO>
            requires DAL::Schema::RelationalEntity<DTO> && DAL::Schema::SinglePrimaryKey<DTO>
        [[nodiscard]] std::expected<std::int64_t, Core::DbError> try_upsert_returning_pk(const DTO& item)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            constexpr auto pk_m = DAL::Schema::primary_key_member<DTO>();
            const std::string returning = std::format("\"{}\"", std::meta::identifier_of(pk_m));
            const std::string sql = build_insert_sql<DTO>(true, returning);
            return execute_single_insert_returning_pk<DTO>(sql, item, "Upsert did not produce a row (ignored by trigger or constraint)");
        }

        template<typename DTO, typename Condition>
        [[nodiscard]] std::expected<std::size_t, Core::DbError> delete_where(const Condition& cond)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            detail::SqlAstCompiler compiler;
            auto where_sql = compiler.template compile_where_expr<DTO>(cond);
            if (!where_sql)
            {
                return std::unexpected<Core::DbError>{ where_sql.error() };
            }
            const std::string sql = std::format("DELETE FROM \"{}\" WHERE {};", std::string_view{ DTO::tablename }, *where_sql);
            const auto params = compiler.take_params();
            auto res = execute_prepared(sql, std::span<const DynamicCell>{ params });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            return static_cast<std::size_t>(sqlite3_changes(db_));
        }

        template<typename DTO, typename KeyTuple, typename Condition>
        [[nodiscard]] std::expected<std::vector<KeyTuple>, Core::DbError> delete_where_returning_keys(const Condition& cond)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            detail::SqlAstCompiler compiler;
            auto where_sql = compiler.template compile_where_expr<DTO>(cond);
            if (!where_sql)
            {
                return std::unexpected<Core::DbError>{ where_sql.error() };
            }
            const std::string sql = std::format(
                "DELETE FROM \"{}\" WHERE {} RETURNING {};",
                std::string_view{ DTO::tablename },
                *where_sql,
                build_returning_keys_clause<DTO>());
            const auto params = compiler.take_params();
            return execute_typed_tuple_sql_bound<KeyTuple>(sql, params);
        }

        template<typename DTO, typename KeyTuple, typename SelectQuery>
        [[nodiscard]] std::expected<std::vector<KeyTuple>, Core::DbError> delete_where_paginated_returning_keys(SelectQuery&& select_query)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<SelectQuery>(select_query));
            const auto* sel = rfl::get_if<sqlgen::dynamic::SelectFrom>(&dyn_stmt.variant());
            if (sel == nullptr)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("Unexpected SELECT shape for atomic paginated delete") };
            }
            detail::SqlAstCompiler compiler;
            auto subquery = compiler.compile_select_from(*sel, /*select_rowid_only=*/true, {});
            if (!subquery)
            {
                return std::unexpected<Core::DbError>{ subquery.error() };
            }
            const std::string sql = std::format(
                "DELETE FROM \"{}\" WHERE rowid IN ({}) RETURNING {};",
                std::string_view{ DTO::tablename },
                *subquery,
                build_returning_keys_clause<DTO>());
            const auto params = compiler.take_params();
            return execute_typed_tuple_sql_bound<KeyTuple>(sql, params);
        }

        template<typename DTO, typename KeyTuple, typename BaseQuery, typename Cond>
        [[nodiscard]] std::expected<std::vector<KeyTuple>, Core::DbError> delete_where_paginated_returning_keys_where(
            BaseQuery&& base_without_where, const Cond& cond)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<BaseQuery>(base_without_where));
            const auto* sel = rfl::get_if<sqlgen::dynamic::SelectFrom>(&dyn_stmt.variant());
            if (sel == nullptr)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("Unexpected SELECT shape for atomic paginated delete") };
            }
            detail::SqlAstCompiler compiler;
            auto subquery = compiler.compile_select_from(
                *sel,
                /*select_rowid_only=*/true,
                [&]()
                {
                    return compiler.template compile_where_expr<DTO>(cond);
                });
            if (!subquery)
            {
                return std::unexpected<Core::DbError>{ subquery.error() };
            }
            const std::string sql = std::format(
                "DELETE FROM \"{}\" WHERE rowid IN ({}) RETURNING {};",
                std::string_view{ DTO::tablename },
                *subquery,
                build_returning_keys_clause<DTO>());
            const auto params = compiler.take_params();
            return execute_typed_tuple_sql_bound<KeyTuple>(sql, params);
        }

        template<typename DTO, typename SetExpr, typename Condition>
        [[nodiscard]] std::expected<std::size_t, Core::DbError> update_where(const SetExpr& set_expr, const Condition& cond)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto compiled = compile_update_with_where<DTO>(sqlgen::update<DTO>(set_expr), cond, {});
            if (!compiled)
            {
                return std::unexpected<Core::DbError>{ compiled.error() };
            }
            auto res = execute_prepared(compiled->sql, std::span<const DynamicCell>{ compiled->params });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            return static_cast<std::size_t>(sqlite3_changes(db_));
        }

        template<typename DTO, typename KeyTuple, typename SetExpr, typename Condition>
        [[nodiscard]] std::expected<std::vector<KeyTuple>, Core::DbError> update_where_returning_keys(
            const SetExpr& set_expr, const Condition& cond)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            auto compiled = compile_update_with_where<DTO>(sqlgen::update<DTO>(set_expr), cond, build_returning_keys_clause<DTO>());
            if (!compiled)
            {
                return std::unexpected<Core::DbError>{ compiled.error() };
            }
            return execute_typed_tuple_sql_bound<KeyTuple>(compiled->sql, compiled->params);
        }

        template<typename DTO, typename Condition, typename... SetExprs>
            requires(sizeof...(SetExprs) >= 2)
        [[nodiscard]] std::expected<std::size_t, Core::DbError> update_where_many(const Condition& cond, const SetExprs&... set_exprs)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto compiled = compile_update_with_where<DTO>(sqlgen::update<DTO>(set_exprs...), cond, {});
            if (!compiled)
            {
                return std::unexpected<Core::DbError>{ compiled.error() };
            }
            auto res = execute_prepared(compiled->sql, std::span<const DynamicCell>{ compiled->params });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            return static_cast<std::size_t>(sqlite3_changes(db_));
        }

        template<typename DTO, typename KeyTuple, typename Condition, typename... SetExprs>
            requires(sizeof...(SetExprs) >= 2)
        [[nodiscard]] std::expected<std::vector<KeyTuple>, Core::DbError> update_where_many_returning_keys(
            const Condition& cond, const SetExprs&... set_exprs)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            auto compiled = compile_update_with_where<DTO>(sqlgen::update<DTO>(set_exprs...), cond, build_returning_keys_clause<DTO>());
            if (!compiled)
            {
                return std::unexpected<Core::DbError>{ compiled.error() };
            }
            return execute_typed_tuple_sql_bound<KeyTuple>(compiled->sql, compiled->params);
        }

        [[nodiscard]] std::expected<void, Core::DbError> savepoint(std::string_view name)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (!detail::is_valid_sql_identifier(name))
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("Invalid savepoint identifier") };
            }
            return exec_cstr(std::format("SAVEPOINT \"{}\";", name));
        }

        [[nodiscard]] std::expected<void, Core::DbError> release_savepoint(std::string_view name)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (!detail::is_valid_sql_identifier(name))
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("Invalid savepoint identifier") };
            }
            return exec_cstr(std::format("RELEASE SAVEPOINT \"{}\";", name));
        }

        [[nodiscard]] std::expected<void, Core::DbError> rollback_to_savepoint(std::string_view name)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (!detail::is_valid_sql_identifier(name))
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("Invalid savepoint identifier") };
            }
            finalize_active_cursors();
            return exec_cstr(std::format("ROLLBACK TO SAVEPOINT \"{}\"; RELEASE SAVEPOINT \"{}\";", name, name));
        }

        [[nodiscard]] std::expected<void, Core::DbError> set_busy_timeout(std::chrono::milliseconds timeout)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (timeout.count() < 0 || timeout.count() > std::numeric_limits<int>::max())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(
                    "SQLite busy_timeout must be between 0 and INT_MAX milliseconds") };
            }
            if (sqlite3_busy_timeout(db_, static_cast<int>(timeout.count())) != SQLITE_OK)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            return {};
        }

        [[nodiscard]] std::expected<void, Core::DbError> enable_wal_mode()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto res = query_rows("PRAGMA journal_mode = WAL;");
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->rows.empty() || res->rows[0].cells.empty() || !std::holds_alternative<std::string>(res->rows[0].cells[0]))
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown(
                    "PRAGMA journal_mode = WAL did not return an effective journal mode") };
            }
            const std::string& effective = std::get<std::string>(res->rows[0].cells[0]);
            std::string lower;
            lower.reserve(effective.size());
            for (const char raw_ch : effective)
            {
                lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw_ch))));
            }
            if (lower != "wal")
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(
                    std::format("Failed to activate WAL journal mode (effective mode: '{}')", effective)) };
            }
            return {};
        }

        [[nodiscard]] std::expected<std::int32_t, Core::DbError> try_user_version() const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto res = query_rows("PRAGMA user_version;");
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->rows.empty() || res->rows[0].cells.empty() || !std::holds_alternative<std::int64_t>(res->rows[0].cells[0]))
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("PRAGMA user_version did not return an integer") };
            }
            const std::int64_t val = std::get<std::int64_t>(res->rows[0].cells[0]);
            if (!std::in_range<std::int32_t>(val))
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("PRAGMA user_version exceeds int32_t range") };
            }
            return static_cast<std::int32_t>(val);
        }

        [[nodiscard]] std::expected<void, Core::DbError> set_user_version(std::int32_t version)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (version < 0)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("Schema user_version cannot be negative") };
            }
            if (auto res = execute_prepared(std::format("PRAGMA user_version = {};", version)); !res)
            {
                return res;
            }
            auto readback = try_user_version();
            if (!readback)
            {
                return std::unexpected<Core::DbError>{ readback.error() };
            }
            if (*readback != version)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(
                    std::format("Failed to persist PRAGMA user_version = {} (read back {})", version, *readback)) };
            }
            return {};
        }

        [[nodiscard]] std::expected<std::vector<std::string>, Core::DbError> list_tables() const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto res = query_rows("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name;");
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            std::vector<std::string> tables;
            tables.reserve(res->rows.size());
            for (const auto& row : res->rows)
            {
                if (!row.cells.empty() && std::holds_alternative<std::string>(row.cells[0]))
                {
                    tables.push_back(std::get<std::string>(row.cells[0]));
                }
            }
            return tables;
        }

        [[nodiscard]] std::expected<std::vector<TableColumnInfo>, Core::DbError> table_info(std::string_view table_name) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (table_name.empty() || table_name.find('\0') != std::string_view::npos ||
                table_name.find_first_of("'\";\r\n") != std::string_view::npos)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("Invalid table name for table_info()") };
            }
            const std::array<DynamicCell, 1> params{ std::string{ table_name } };
            auto res = query_rows(
                "SELECT cid, name, type, \"notnull\", dflt_value, pk FROM pragma_table_info(?);", std::span<const DynamicCell>{ params });
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            std::vector<TableColumnInfo> cols;
            cols.reserve(res->rows.size());
            for (const auto& row : res->rows)
            {
                if (row.cells.size() < 6)
                {
                    continue;
                }
                TableColumnInfo info;
                if (const auto* v = std::get_if<std::int64_t>(&row.cells[0]))
                {
                    info.cid = *v;
                }
                if (const auto* v = std::get_if<std::string>(&row.cells[1]))
                {
                    info.name = *v;
                }
                if (const auto* v = std::get_if<std::string>(&row.cells[2]))
                {
                    info.type = *v;
                }
                if (const auto* v = std::get_if<std::int64_t>(&row.cells[3]))
                {
                    info.not_null = (*v != 0);
                }
                if (const auto* v = std::get_if<std::string>(&row.cells[4]))
                {
                    info.default_value = *v;
                }
                if (const auto* v = std::get_if<std::int64_t>(&row.cells[5]))
                {
                    info.pk_index = *v;
                }
                cols.push_back(std::move(info));
            }
            return cols;
        }

        [[nodiscard]] std::expected<void, Core::DbError> execute_raw(std::string_view sql)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (sql.empty())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("SQL statement cannot be empty") };
            }
            if (sql.find('\0') != std::string_view::npos)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("SQL statement contains embedded NUL") };
            }
            return exec_cstr(std::string{ sql });
        }

        [[nodiscard]] std::expected<DynamicQueryResult, Core::DbError> query_rows(
            std::string_view sql, std::span<const DynamicCell> params = {}) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto lim = detail::check_variable_limit(db_, params.size()); !lim)
            {
                return std::unexpected<Core::DbError>{ lim.error() };
            }
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = detail::bind_dynamic_params(db_, stmt.raw(), params); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }

            DynamicQueryResult result;
            const int col_count = stmt.column_count();
            result.columns.reserve(static_cast<std::size_t>(col_count));
            for (int c = 0; c < col_count; ++c)
            {
                const char* col_name = sqlite3_column_name(stmt.raw(), c);
                result.columns.emplace_back(col_name != nullptr ? col_name : "");
            }

            while (true)
            {
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    break;
                }
                if (step_rc != SQLITE_ROW)
                {
                    return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                }

                DynamicRow row;
                row.cells.reserve(static_cast<std::size_t>(col_count));
                for (int c = 0; c < col_count; ++c)
                {
                    switch (sqlite3_column_type(stmt.raw(), c))
                    {
                    case SQLITE_NULL:
                        row.cells.emplace_back(std::monostate{});
                        break;
                    case SQLITE_INTEGER:
                        row.cells.emplace_back(static_cast<std::int64_t>(sqlite3_column_int64(stmt.raw(), c)));
                        break;
                    case SQLITE_FLOAT:
                        row.cells.emplace_back(sqlite3_column_double(stmt.raw(), c));
                        break;
                    case SQLITE_TEXT:
                        {
                            const auto* txt = reinterpret_cast<const char*>(sqlite3_column_text(stmt.raw(), c));
                            const int len = sqlite3_column_bytes(stmt.raw(), c);
                            if (txt == nullptr && sqlite3_errcode(db_) == SQLITE_NOMEM)
                            {
                                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                            }
                            if (txt != nullptr && len > 0)
                            {
                                row.cells.emplace_back(std::string(txt, static_cast<std::size_t>(len)));
                            }
                            else
                            {
                                row.cells.emplace_back(std::string{});
                            }
                            break;
                        }
                    case SQLITE_BLOB:
                        {
                            const auto* blob = static_cast<const std::byte*>(sqlite3_column_blob(stmt.raw(), c));
                            const int len = sqlite3_column_bytes(stmt.raw(), c);
                            if (blob == nullptr && sqlite3_errcode(db_) == SQLITE_NOMEM)
                            {
                                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                            }
                            if (blob != nullptr && len > 0)
                            {
                                row.cells.emplace_back(std::vector<std::byte>(blob, blob + len));
                            }
                            else
                            {
                                row.cells.emplace_back(std::vector<std::byte>{});
                            }
                            break;
                        }
                    default:
                        row.cells.emplace_back(std::monostate{});
                        break;
                    }
                }
                result.rows.push_back(std::move(row));
            }
            return result;
        }

        [[nodiscard]] std::expected<void, Core::DbError> execute_prepared(std::string_view sql, std::span<const DynamicCell> params = {})
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto lim = detail::check_variable_limit(db_, params.size()); !lim)
            {
                return lim;
            }
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = detail::bind_dynamic_params(db_, stmt.raw(), params); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }
            int step_rc = SQLITE_OK;
            while ((step_rc = stmt.step()) == SQLITE_ROW)
            {
            }
            if (step_rc != SQLITE_DONE)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            return {};
        }

        // Typed ad-hoc SQL hydration into any reflected C++ struct (maps by column name with positional fallback).
        template<typename RowT>
        [[nodiscard]] std::expected<std::vector<RowT>, Core::DbError> query_as(
            std::string_view sql, std::span<const DynamicCell> params = {}) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto lim = detail::check_variable_limit(db_, params.size()); !lim)
            {
                return std::unexpected<Core::DbError>{ lim.error() };
            }
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = detail::bind_dynamic_params(db_, stmt.raw(), params); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }
            std::vector<RowT> result;
            while (true)
            {
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    break;
                }
                if (step_rc != SQLITE_ROW)
                {
                    return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                }
                auto row_res = detail::decode_row_by_name<RowT>(db_, stmt.raw());
                if (!row_res)
                {
                    return std::unexpected<Core::DbError>{ row_res.error() };
                }
                result.push_back(std::move(*row_res));
            }
            return result;
        }

        template<typename RowT, typename... Args>
            requires(sizeof...(Args) >= 1) && (!std::same_as<std::remove_cvref_t<Args...[0]>, std::span<const DynamicCell>>)
        [[nodiscard]] std::expected<std::vector<RowT>, Core::DbError> query_as(std::string_view sql, const Args&... args) const
        {
            std::vector<DynamicCell> params;
            params.reserve(sizeof...(Args));
            std::optional<Core::DbError> conv_err;
            (
                [&]()
                {
                    if (!conv_err)
                    {
                        auto c = detail::to_dynamic_cell(args);
                        if (!c)
                        {
                            conv_err = std::move(c.error());
                        }
                        else
                        {
                            params.push_back(std::move(*c));
                        }
                    }
                }(),
                ...);
            if (conv_err)
            {
                return std::unexpected<Core::DbError>{ std::move(*conv_err) };
            }
            return query_as<RowT>(sql, std::span<const DynamicCell>{ params });
        }

        // Lazy C++26 std::generator streaming over arbitrary typed SQL queries (O(1) memory).
        // Synchronously retains owning shared_ptr (when managed) before coroutine initial suspension.
        template<typename RowT>
        [[nodiscard]] std::generator<std::expected<RowT, Core::DbError>> stream_as(
            std::string sql, std::vector<DynamicCell> params = {}) const
        {
            return stream_as_impl<RowT>(weak_from_this().lock(), this, std::move(sql), std::move(params));
        }

        template<typename RowT>
        [[nodiscard]] std::generator<std::expected<RowT, Core::DbError>> stream_typed_sql_bound(
            std::string sql, std::vector<DynamicCell> params) const
        {
            return stream_typed_sql_bound_impl<RowT>(weak_from_this().lock(), this, std::move(sql), std::move(params));
        }

        template<typename OutRowT, typename Query>
        [[nodiscard]] std::generator<std::expected<OutRowT, Core::DbError>> stream_typed_read(Query query) const
        {
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::move(query));
            detail::SqlAstCompiler compiler;
            auto compiled = compiler.compile_statement(dyn_stmt);
            if (!compiled)
            {
                co_yield std::unexpected<Core::DbError>{ compiled.error() };
                co_return;
            }
            for (auto&& row : stream_typed_sql_bound<OutRowT>(std::move(compiled->sql), std::move(compiled->params)))
            {
                co_yield std::move(row);
            }
        }

        template<typename OutRowT, typename DTO, typename BaseQuery, typename Cond>
        [[nodiscard]] std::generator<std::expected<OutRowT, Core::DbError>> stream_typed_read_where(
            BaseQuery base_without_where, Cond cond) const
        {
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::move(base_without_where));
            const auto* sel = rfl::get_if<sqlgen::dynamic::SelectFrom>(&dyn_stmt.variant());
            if (sel == nullptr)
            {
                co_yield std::unexpected<Core::DbError>{ Core::DbError::unknown("Expected SelectFrom statement for streaming read") };
                co_return;
            }
            detail::SqlAstCompiler compiler;
            auto sql_res = compiler.compile_select_from(
                *sel,
                false,
                [&]()
                {
                    return compiler.template compile_where_expr<DTO>(cond);
                });
            if (!sql_res)
            {
                co_yield std::unexpected<Core::DbError>{ sql_res.error() };
                co_return;
            }
            *sql_res += ";";
            for (auto&& row : stream_typed_sql_bound<OutRowT>(std::move(*sql_res), compiler.take_params()))
            {
                co_yield std::move(row);
            }
        }

        // Grouped aggregate queries (GROUP BY single column with optional WHERE).
        template<typename DTO, typename GroupT, typename AggT>
        [[nodiscard]] std::expected<std::vector<std::pair<GroupT, AggT>>, Core::DbError> try_grouped_aggregate_sql(
            std::string_view group_col,
            std::string_view agg_sql,
            std::string_view where_sql = {},
            std::span<const DynamicCell> params = {}) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return std::unexpected<Core::DbError>{ id_chk.error() };
            }
            if (auto col_chk = detail::validate_ddl_identifier(group_col); !col_chk)
            {
                return std::unexpected<Core::DbError>{ col_chk.error() };
            }
            std::string sql = std::format("SELECT \"{}\", {} FROM \"{}\"", group_col, agg_sql, std::string_view{ DTO::tablename });
            if (!where_sql.empty())
            {
                sql += " WHERE ";
                sql += where_sql;
            }
            sql += std::format(" GROUP BY \"{}\" ORDER BY \"{}\";", group_col, group_col);

            using PairTuple = std::tuple<GroupT, AggT>;
            auto rows = execute_typed_tuple_sql_bound<PairTuple>(sql, params);
            if (!rows)
            {
                return std::unexpected<Core::DbError>{ rows.error() };
            }
            std::vector<std::pair<GroupT, AggT>> out;
            out.reserve(rows->size());
            for (auto& t : *rows)
            {
                out.emplace_back(std::move(std::get<0>(t)), std::move(std::get<1>(t)));
            }
            return out;
        }

        template<typename DTO, typename GroupT, typename AggT, typename Cond>
        [[nodiscard]] std::expected<std::vector<std::pair<GroupT, AggT>>, Core::DbError> try_grouped_aggregate_where_sql(
            std::string_view group_col, std::string_view agg_sql, const Cond& cond) const
        {
            detail::SqlAstCompiler compiler;
            auto where_sql = compiler.template compile_where_expr<DTO>(cond);
            if (!where_sql)
            {
                return std::unexpected<Core::DbError>{ where_sql.error() };
            }
            const auto params = compiler.take_params();
            return try_grouped_aggregate_sql<DTO, GroupT, AggT>(group_col, agg_sql, *where_sql, std::span<const DynamicCell>{ params });
        }

        // Single-query SQL INNER JOIN / LEFT JOIN across two related DTOs.
        template<typename LeftDTO, typename RightDTO>
        [[nodiscard]] std::expected<std::vector<std::pair<LeftDTO, RightDTO>>, Core::DbError> try_inner_join_read(
            std::string_view left_col, std::string_view right_col) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto lchk = detail::validate_dto_ddl_identifiers<LeftDTO>(); !lchk)
            {
                return std::unexpected<Core::DbError>{ lchk.error() };
            }
            if (auto rchk = detail::validate_dto_ddl_identifiers<RightDTO>(); !rchk)
            {
                return std::unexpected<Core::DbError>{ rchk.error() };
            }
            if (auto lc = detail::validate_ddl_identifier(left_col); !lc)
            {
                return std::unexpected<Core::DbError>{ lc.error() };
            }
            if (auto rc = detail::validate_ddl_identifier(right_col); !rc)
            {
                return std::unexpected<Core::DbError>{ rc.error() };
            }
            const std::string sql = std::format(
                "SELECT {}, {} FROM \"{}\" AS \"__l\" INNER JOIN \"{}\" AS \"__r\" ON \"__l\".\"{}\" = \"__r\".\"{}\";",
                build_aliased_select_columns_sql<LeftDTO>("__l"),
                build_aliased_select_columns_sql<RightDTO>("__r"),
                std::string_view{ LeftDTO::tablename },
                std::string_view{ RightDTO::tablename },
                left_col,
                right_col);
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            constexpr int left_cols = static_cast<int>(DAL::Schema::members_v<LeftDTO>.size());
            std::vector<std::pair<LeftDTO, RightDTO>> out;
            while (true)
            {
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    break;
                }
                if (step_rc != SQLITE_ROW)
                {
                    return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                }
                auto lrow = detail::decode_row_at<LeftDTO>(db_, stmt.raw(), 0);
                if (!lrow)
                {
                    return std::unexpected<Core::DbError>{ lrow.error() };
                }
                auto rrow = detail::decode_row_at<RightDTO>(db_, stmt.raw(), left_cols);
                if (!rrow)
                {
                    return std::unexpected<Core::DbError>{ rrow.error() };
                }
                out.emplace_back(std::move(*lrow), std::move(*rrow));
            }
            return out;
        }

        template<typename LeftDTO, typename RightDTO>
        [[nodiscard]] std::expected<std::vector<std::pair<LeftDTO, std::optional<RightDTO>>>, Core::DbError> try_left_join_read(
            std::string_view left_col, std::string_view right_col) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto lchk = detail::validate_dto_ddl_identifiers<LeftDTO>(); !lchk)
            {
                return std::unexpected<Core::DbError>{ lchk.error() };
            }
            if (auto rchk = detail::validate_dto_ddl_identifiers<RightDTO>(); !rchk)
            {
                return std::unexpected<Core::DbError>{ rchk.error() };
            }
            if (auto lc = detail::validate_ddl_identifier(left_col); !lc)
            {
                return std::unexpected<Core::DbError>{ lc.error() };
            }
            if (auto rc = detail::validate_ddl_identifier(right_col); !rc)
            {
                return std::unexpected<Core::DbError>{ rc.error() };
            }
            const std::string sql = std::format(
                "SELECT {}, {} FROM \"{}\" AS \"__l\" LEFT JOIN \"{}\" AS \"__r\" ON \"__l\".\"{}\" = \"__r\".\"{}\";",
                build_aliased_select_columns_sql<LeftDTO>("__l"),
                build_aliased_select_columns_sql<RightDTO>("__r"),
                std::string_view{ LeftDTO::tablename },
                std::string_view{ RightDTO::tablename },
                left_col,
                right_col);
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            constexpr int left_cols = static_cast<int>(DAL::Schema::members_v<LeftDTO>.size());
            constexpr int right_cols = static_cast<int>(DAL::Schema::members_v<RightDTO>.size());
            std::vector<std::pair<LeftDTO, std::optional<RightDTO>>> out;
            while (true)
            {
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    break;
                }
                if (step_rc != SQLITE_ROW)
                {
                    return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                }
                auto lrow = detail::decode_row_at<LeftDTO>(db_, stmt.raw(), 0);
                if (!lrow)
                {
                    return std::unexpected<Core::DbError>{ lrow.error() };
                }
                bool all_right_null = true;
                for (int c = 0; c < right_cols; ++c)
                {
                    if (sqlite3_column_type(stmt.raw(), left_cols + c) != SQLITE_NULL)
                    {
                        all_right_null = false;
                        break;
                    }
                }
                if (all_right_null)
                {
                    out.emplace_back(std::move(*lrow), std::nullopt);
                }
                else
                {
                    auto rrow = detail::decode_row_at<RightDTO>(db_, stmt.raw(), left_cols);
                    if (!rrow)
                    {
                        return std::unexpected<Core::DbError>{ rrow.error() };
                    }
                    out.emplace_back(std::move(*lrow), std::move(*rrow));
                }
            }
            return out;
        }

        // Introspects indexes declared on a table via PRAGMA index_list.
        [[nodiscard]] std::expected<std::vector<TableIndexInfo>, Core::DbError> list_indexes(std::string_view table_name) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto chk = detail::validate_ddl_identifier(table_name); !chk)
            {
                return std::unexpected<Core::DbError>{ chk.error() };
            }
            auto rows = query_rows(std::format("PRAGMA main.index_list(\"{}\");", table_name));
            if (!rows)
            {
                return std::unexpected<Core::DbError>{ rows.error() };
            }
            std::vector<TableIndexInfo> out;
            out.reserve(rows->rows.size());
            for (const auto& r : rows->rows)
            {
                if (r.cells.size() < 5)
                {
                    continue;
                }
                TableIndexInfo info{};
                if (std::holds_alternative<std::string>(r.cells[1]))
                {
                    info.name = std::get<std::string>(r.cells[1]);
                }
                if (std::holds_alternative<std::int64_t>(r.cells[2]))
                {
                    info.unique = std::get<std::int64_t>(r.cells[2]) != 0;
                }
                if (std::holds_alternative<std::string>(r.cells[3]))
                {
                    info.origin = std::get<std::string>(r.cells[3]);
                }
                if (std::holds_alternative<std::int64_t>(r.cells[4]))
                {
                    info.partial = std::get<std::int64_t>(r.cells[4]) != 0;
                }
                out.push_back(std::move(info));
            }
            return out;
        }

        // Online SQLite backup using sqlite3_backup API (safe under active WAL traffic).
        [[nodiscard]] std::expected<void, Core::DbError> backup_to(
            const std::filesystem::path& dest_path, const SQLiteConnectionOptions& dest_options = {}) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto dest_res = connect(dest_path, dest_options);
            if (!dest_res)
            {
                return std::unexpected<Core::DbError>{ dest_res.error() };
            }
            auto dest = std::move(*dest_res);
            sqlite3_backup* backup = sqlite3_backup_init(dest->db_, "main", db_, "main");
            if (backup == nullptr)
            {
                return std::unexpected<Core::DbError>{ dest->map_sqlite_error(sqlite3_errmsg(dest->db_)) };
            }
            const int step_rc = sqlite3_backup_step(backup, -1);
            const int finish_rc = sqlite3_backup_finish(backup);
            if (step_rc != SQLITE_DONE || finish_rc != SQLITE_OK)
            {
                return std::unexpected<Core::DbError>{ dest->map_sqlite_error(sqlite3_errmsg(dest->db_)) };
            }
            return {};
        }

        // Triggers a WAL checkpoint on the main database.
        [[nodiscard]] std::expected<void, Core::DbError> checkpoint_wal(WalCheckpointMode mode = WalCheckpointMode::Passive)
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            int sqlite_mode = SQLITE_CHECKPOINT_PASSIVE;
            switch (mode)
            {
            case WalCheckpointMode::Passive:
                sqlite_mode = SQLITE_CHECKPOINT_PASSIVE;
                break;
            case WalCheckpointMode::Full:
                sqlite_mode = SQLITE_CHECKPOINT_FULL;
                break;
            case WalCheckpointMode::Restart:
                sqlite_mode = SQLITE_CHECKPOINT_RESTART;
                break;
            case WalCheckpointMode::Truncate:
                sqlite_mode = SQLITE_CHECKPOINT_TRUNCATE;
                break;
            }
            const int rc = sqlite3_wal_checkpoint_v2(db_, "main", sqlite_mode, nullptr, nullptr);
            if (rc != SQLITE_OK)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            return {};
        }

        [[nodiscard]] std::expected<void, Core::DbError> vacuum()
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            // SQLite's VACUUM internally attaches a transient vacuum_db; temporarily allow 1 attached DB
            // for this hardcoded maintenance statement and always restore the prior limit on exit.
            const int prev_attached = sqlite3_limit(db_, SQLITE_LIMIT_ATTACHED, -1);
            struct AttachedLimitRestoreGuard
            {
                sqlite3* db;
                int prev;
                bool active;
                ~AttachedLimitRestoreGuard() noexcept
                {
                    if (active && db != nullptr)
                    {
                        sqlite3_limit(db, SQLITE_LIMIT_ATTACHED, prev);
                    }
                }
            } guard{ db_, prev_attached, prev_attached < 1 };
            if (guard.active)
            {
                sqlite3_limit(db_, SQLITE_LIMIT_ATTACHED, 1);
            }
            return execute_prepared("VACUUM;");
        }

        [[nodiscard]] std::expected<void, Core::DbError> integrity_check() const
        {
            auto res = query_rows("PRAGMA integrity_check;");
            if (!res)
            {
                return std::unexpected<Core::DbError>{ res.error() };
            }
            if (res->rows.size() == 1 && !res->rows[0].cells.empty() && std::holds_alternative<std::string>(res->rows[0].cells[0]) &&
                std::get<std::string>(res->rows[0].cells[0]) == "ok")
            {
                return {};
            }
            return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("SQLite integrity_check reported corruption") };
        }

        [[nodiscard]] Core::DbError map_error(std::string_view msg) const
        {
            return map_sqlite_error(msg);
        }

    private:
        [[nodiscard]] std::expected<void, Core::DbError> exec_cstr(const std::string& sql) const
        {
            char* errmsg = nullptr;
            const int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errmsg);
            if (rc != SQLITE_OK)
            {
                const std::string msg = errmsg != nullptr ? std::string(errmsg) : std::string(sqlite3_errmsg(db_));
                if (errmsg != nullptr)
                {
                    sqlite3_free(errmsg);
                }
                return std::unexpected<Core::DbError>{ map_sqlite_error(msg) };
            }
            if (errmsg != nullptr)
            {
                sqlite3_free(errmsg);
            }
            return {};
        }

        template<typename DTO>
        [[nodiscard]] static std::string build_select_columns_sql()
        {
            std::string cols;
            std::size_t idx = 0;
            template for (constexpr auto m : DAL::Schema::members_v<DTO>)
            {
                if (idx > 0)
                {
                    cols += ", ";
                }
                cols += std::format("\"{}\"", std::meta::identifier_of(m));
                ++idx;
            }
            return cols;
        }

        template<typename DTO>
        [[nodiscard]] static std::string build_key_where_sql()
        {
            static constexpr auto km = DAL::Schema::key_members_of<DTO>();
            std::string clause;
            std::size_t idx = 0;
            template for (constexpr auto m : km)
            {
                if (idx > 0)
                {
                    clause += " AND ";
                }
                clause += std::format("\"{}\" = ?", std::meta::identifier_of(m));
                ++idx;
            }
            return clause;
        }

        template<typename BindFn>
        [[nodiscard]] std::expected<void, Core::DbError> execute_dml_bound(std::string_view sql, BindFn&& bind_fn) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = std::forward<BindFn>(bind_fn)(db_, stmt.raw()); !bind_res)
            {
                return bind_res;
            }
            int step_rc = SQLITE_OK;
            while ((step_rc = stmt.step()) == SQLITE_ROW)
            {
            }
            if (step_rc != SQLITE_DONE)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            return {};
        }

        template<typename BindFn>
        [[nodiscard]] std::expected<bool, Core::DbError> execute_exists_bound(std::string_view sql, BindFn&& bind_fn) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = std::forward<BindFn>(bind_fn)(db_, stmt.raw()); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }
            const int step_rc = stmt.step();
            if (step_rc == SQLITE_ROW)
            {
                return true;
            }
            if (step_rc == SQLITE_DONE)
            {
                return false;
            }
            return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
        }

        class BatchTxGuard
        {
        public:
            explicit BatchTxGuard(SQLiteConnection& conn) noexcept
                : conn_(conn)
            {
            }

            BatchTxGuard(const BatchTxGuard&) = delete;
            BatchTxGuard& operator=(const BatchTxGuard&) = delete;

            [[nodiscard]] std::expected<void, Core::DbError> begin()
            {
                if (!conn_.in_transaction())
                {
                    if (auto res = conn_.begin_transaction(); !res)
                    {
                        return res;
                    }
                    started_tx_ = true;
                    active_ = true;
                    return {};
                }
                sp_name_ = std::format("_codefirst_batch_{}", ++g_batch_sp_counter_);
                if (auto res = conn_.savepoint(sp_name_); !res)
                {
                    return res;
                }
                started_sp_ = true;
                active_ = true;
                return {};
            }

            [[nodiscard]] std::expected<void, Core::DbError> commit()
            {
                if (!active_)
                {
                    return {};
                }
                active_ = false;
                if (started_sp_)
                {
                    if (auto res = conn_.release_savepoint(sp_name_); !res)
                    {
                        (void)conn_.rollback_to_savepoint(sp_name_);
                        return res;
                    }
                    return {};
                }
                if (started_tx_)
                {
                    if (auto res = conn_.commit(); !res)
                    {
                        if (conn_.in_transaction())
                        {
                            (void)conn_.rollback();
                        }
                        return res;
                    }
                }
                return {};
            }

            ~BatchTxGuard() noexcept
            {
                if (!active_)
                {
                    return;
                }
                active_ = false;
                try
                {
                    if (started_sp_)
                    {
                        (void)conn_.rollback_to_savepoint(sp_name_);
                    }
                    else if (started_tx_ && conn_.in_transaction())
                    {
                        (void)conn_.rollback();
                    }
                } catch (...)
                {
                }
            }

        private:
            SQLiteConnection& conn_;
            std::string sp_name_{};
            bool started_tx_{ false };
            bool started_sp_{ false };
            bool active_{ false };
        };

        template<typename DTO>
        [[nodiscard]] static std::string build_returning_keys_clause()
        {
            static constexpr auto km = DAL::Schema::key_members_of<DTO>();
            std::string cols;
            std::size_t idx = 0;
            template for (constexpr auto m : km)
            {
                if (idx > 0)
                {
                    cols += ", ";
                }
                cols += std::format("\"{}\"", std::meta::identifier_of(m));
                ++idx;
            }
            return cols;
        }

        [[nodiscard]] static std::string append_returning_clause(std::string sql, std::string_view returning_cols)
        {
            while (!sql.empty() && (sql.back() == ' ' || sql.back() == '\t' || sql.back() == '\n' || sql.back() == '\r'))
            {
                sql.pop_back();
            }
            if (!sql.empty() && sql.back() == ';')
            {
                sql.pop_back();
            }
            sql += " RETURNING ";
            sql += returning_cols;
            sql += ";";
            return sql;
        }

        template<typename DTO>
        [[nodiscard]] static std::string build_insert_sql(bool on_conflict_update, std::string_view returning_cols = {})
        {
            std::string cols;
            std::string placeholders;
            std::size_t col_idx = 0;
            template for (constexpr auto m : DAL::Schema::members_v<DTO>)
            {
                if (col_idx > 0)
                {
                    cols += ", ";
                    placeholders += ", ";
                }
                cols += std::format("\"{}\"", std::meta::identifier_of(m));
                placeholders += "?";
                ++col_idx;
            }

            std::string sql = std::format("INSERT INTO \"{}\" ({}) VALUES ({})", std::string_view{ DTO::tablename }, cols, placeholders);
            if (on_conflict_update)
            {
                static constexpr auto km = DAL::Schema::key_members_of<DTO>();
                static constexpr auto nk_members = DAL::Schema::non_key_members_of<DTO>();
                std::string conflict_cols;
                std::size_t k_idx = 0;
                template for (constexpr auto m : km)
                {
                    if (k_idx > 0)
                    {
                        conflict_cols += ", ";
                    }
                    conflict_cols += std::format("\"{}\"", std::meta::identifier_of(m));
                    ++k_idx;
                }
                sql += std::format(" ON CONFLICT ({})", conflict_cols);
                if constexpr (nk_members.empty())
                {
                    sql += " DO NOTHING";
                }
                else
                {
                    sql += " DO UPDATE SET ";
                    std::size_t nk_idx = 0;
                    template for (constexpr auto m : nk_members)
                    {
                        if (nk_idx > 0)
                        {
                            sql += ", ";
                        }
                        const std::string_view name = std::meta::identifier_of(m);
                        sql += std::format("\"{}\" = excluded.\"{}\"", name, name);
                        ++nk_idx;
                    }
                }
            }
            if (!returning_cols.empty())
            {
                sql += " RETURNING ";
                sql += returning_cols;
            }
            sql += ";";
            return sql;
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> bind_dto_fields(
            sqlite3_stmt* stmt, const DTO& item, bool null_zero_auto_incr) const
        {
            int bind_idx = 1;
            std::expected<void, Core::DbError> bind_res{};
            template for (constexpr auto m : DAL::Schema::members_v<DTO>)
            {
                if (bind_res)
                {
                    bind_res = detail::bind_typed_field(db_, stmt, bind_idx++, item.[:m:], null_zero_auto_incr);
                }
            }
            return bind_res;
        }

        template<typename DTO>
        [[nodiscard]] std::expected<std::int64_t, Core::DbError> execute_single_insert_returning_pk(
            std::string_view sql, const DTO& item, std::string_view empty_msg) const
        {
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = bind_dto_fields(stmt.raw(), item, true); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }
            const int step_rc = stmt.step();
            if (step_rc == SQLITE_DONE)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation(std::string{ empty_msg }) };
            }
            if (step_rc != SQLITE_ROW)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            auto pk_res = detail::decode_column<std::int64_t>(db_, stmt.raw(), 0);
            if (!pk_res)
            {
                return std::unexpected<Core::DbError>{ pk_res.error() };
            }
            const int end_rc = stmt.step();
            if (end_rc != SQLITE_DONE)
            {
                return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
            }
            return *pk_res;
        }

        template<typename DTO>
        [[nodiscard]] std::expected<void, Core::DbError> execute_insert_batch(std::span<const DTO> items, bool on_conflict_update)
        {
            if (items.empty())
            {
                return {};
            }
            if (auto id_chk = detail::validate_dto_ddl_identifiers<DTO>(); !id_chk)
            {
                return id_chk;
            }

            const std::string sql = build_insert_sql<DTO>(on_conflict_update);
            std::optional<BatchTxGuard> tx_guard;
            if (items.size() > 1)
            {
                tx_guard.emplace(*this);
                if (auto begin_res = tx_guard->begin(); !begin_res)
                {
                    return begin_res;
                }
            }

            {
                auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
                if (!stmt_res)
                {
                    return std::unexpected<Core::DbError>{ stmt_res.error() };
                }
                auto& stmt = *stmt_res;

                for (const DTO& item : items)
                {
                    if (auto bind_res = bind_dto_fields(stmt.raw(), item, true); !bind_res)
                    {
                        return bind_res;
                    }

                    const int step_rc = stmt.step();
                    if (step_rc != SQLITE_DONE)
                    {
                        return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                    }
                    if (auto reset_res = stmt.reset_and_clear(); !reset_res)
                    {
                        return reset_res;
                    }
                }
            }

            if (tx_guard)
            {
                if (auto commit_res = tx_guard->commit(); !commit_res)
                {
                    return commit_res;
                }
            }
            return {};
        }

        template<typename RowT, typename BindFn>
        [[nodiscard]] std::expected<std::vector<RowT>, Core::DbError> execute_typed_sql_bound(std::string_view sql, BindFn&& bind_fn) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = std::forward<BindFn>(bind_fn)(db_, stmt.raw()); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }

            std::vector<RowT> result;
            while (true)
            {
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    break;
                }
                if (step_rc != SQLITE_ROW)
                {
                    return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                }
                auto row_res = detail::decode_row<RowT>(db_, stmt.raw());
                if (!row_res)
                {
                    return std::unexpected<Core::DbError>{ row_res.error() };
                }
                result.push_back(std::move(*row_res));
            }
            return result;
        }

        template<typename DTO, typename UpdateBase, typename Cond>
        [[nodiscard]] std::expected<detail::BoundSqlQuery, Core::DbError> compile_update_with_where(
            UpdateBase&& update_base, const Cond& cond, std::string_view returning_cols) const
        {
            const sqlgen::dynamic::Statement dyn_stmt = sqlgen::transpilation::to_sql(std::forward<UpdateBase>(update_base));
            const auto* upd = rfl::get_if<sqlgen::dynamic::Update>(&dyn_stmt.variant());
            if (upd == nullptr)
            {
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("Expected Update statement for bulk update") };
            }
            detail::SqlAstCompiler compiler;
            auto sql_res = compiler.compile_update(*upd);
            if (!sql_res)
            {
                return std::unexpected<Core::DbError>{ sql_res.error() };
            }
            auto where_sql = compiler.template compile_where_expr<DTO>(cond);
            if (!where_sql)
            {
                return std::unexpected<Core::DbError>{ where_sql.error() };
            }
            *sql_res += " WHERE ";
            *sql_res += *where_sql;
            if (!returning_cols.empty())
            {
                *sql_res += " RETURNING ";
                *sql_res += returning_cols;
            }
            *sql_res += ";";
            return detail::BoundSqlQuery{ std::move(*sql_res), compiler.take_params() };
        }

        template<typename RowT>
        [[nodiscard]] std::expected<std::vector<RowT>, Core::DbError> execute_typed_sql_dynamic_bound(
            std::string_view sql, std::span<const DynamicCell> params) const
        {
            if (auto lim = detail::check_variable_limit(db_, params.size()); !lim)
            {
                return std::unexpected<Core::DbError>{ lim.error() };
            }
            return execute_typed_sql_bound<RowT>(
                sql,
                [&](sqlite3* db, sqlite3_stmt* stmt) -> std::expected<void, Core::DbError>
                {
                    return detail::bind_dynamic_params(db, stmt, params);
                });
        }

        template<typename RowT>
        [[nodiscard]] std::expected<std::vector<RowT>, Core::DbError> execute_typed_sql(std::string_view sql) const
        {
            return execute_typed_sql_bound<RowT>(
                sql,
                [](sqlite3*, sqlite3_stmt*) -> std::expected<void, Core::DbError>
                {
                    return {};
                });
        }

        template<typename RowTuple>
        [[nodiscard]] std::expected<std::vector<RowTuple>, Core::DbError> execute_typed_tuple_sql_bound(
            std::string_view sql, std::span<const DynamicCell> params) const
        {
            if (!is_open())
            {
                return std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
            }
            if (auto lim = detail::check_variable_limit(db_, params.size()); !lim)
            {
                return std::unexpected<Core::DbError>{ lim.error() };
            }
            QueryTraceGuard trace_guard(*this, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(db_, sql);
            if (!stmt_res)
            {
                return std::unexpected<Core::DbError>{ stmt_res.error() };
            }
            auto& stmt = *stmt_res;
            if (auto bind_res = detail::bind_dynamic_params(db_, stmt.raw(), params); !bind_res)
            {
                return std::unexpected<Core::DbError>{ bind_res.error() };
            }

            std::vector<RowTuple> result;
            while (true)
            {
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    break;
                }
                if (step_rc != SQLITE_ROW)
                {
                    return std::unexpected<Core::DbError>{ map_sqlite_error(sqlite3_errmsg(db_)) };
                }
                auto tuple_res = detail::decode_tuple<RowTuple>(db_, stmt.raw());
                if (!tuple_res)
                {
                    return std::unexpected<Core::DbError>{ tuple_res.error() };
                }
                result.push_back(std::move(*tuple_res));
            }
            return result;
        }

        template<typename RowTuple>
        [[nodiscard]] std::expected<std::vector<RowTuple>, Core::DbError> execute_typed_tuple_sql(std::string_view sql) const
        {
            return execute_typed_tuple_sql_bound<RowTuple>(sql, {});
        }

        template<typename DTO>
        [[nodiscard]] static std::string build_aliased_select_columns_sql(std::string_view alias)
        {
            std::string cols;
            std::size_t idx = 0;
            template for (constexpr auto m : DAL::Schema::members_v<DTO>)
            {
                if (idx > 0)
                {
                    cols += ", ";
                }
                cols += std::format("\"{}\".\"{}\"", alias, std::meta::identifier_of(m));
                ++idx;
            }
            return cols;
        }

        class QueryTraceGuard
        {
        public:
            QueryTraceGuard(const SQLiteConnection& conn, std::string_view sql) noexcept
                : conn_(conn)
                , sql_(sql)
                , active_(static_cast<bool>(conn.query_tracer_))
                , start_(active_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{})
            {
            }

            ~QueryTraceGuard() noexcept
            {
                if (active_ && conn_.query_tracer_)
                {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_);
                    try
                    {
                        conn_.query_tracer_(sql_, elapsed);
                    } catch (...)
                    {
                    }
                }
            }

            QueryTraceGuard(const QueryTraceGuard&) = delete;
            QueryTraceGuard& operator=(const QueryTraceGuard&) = delete;

        private:
            const SQLiteConnection& conn_;
            std::string_view sql_;
            bool active_{ false };
            std::chrono::steady_clock::time_point start_{};
        };

        class CursorRegGuard
        {
        public:
            CursorRegGuard(const SQLiteConnection& conn, detail::SQLiteStatement* stmt)
                : conn_(conn)
                , stmt_(stmt)
            {
                conn_.active_cursors_.push_back(stmt_);
            }

            ~CursorRegGuard() noexcept
            {
                auto& v = conn_.active_cursors_;
                std::erase(v, stmt_);
            }

            CursorRegGuard(const CursorRegGuard&) = delete;
            CursorRegGuard& operator=(const CursorRegGuard&) = delete;

        private:
            const SQLiteConnection& conn_;
            detail::SQLiteStatement* stmt_;
        };

        template<typename RowT>
        static std::generator<std::expected<RowT, Core::DbError>> stream_as_impl(
            std::shared_ptr<const SQLiteConnection> owner,
            const SQLiteConnection* raw_self,
            std::string sql,
            std::vector<DynamicCell> params)
        {
            const SQLiteConnection* self = owner ? owner.get() : raw_self;
            if (self == nullptr || !self->is_open())
            {
                co_yield std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
                co_return;
            }
            if (auto lim = detail::check_variable_limit(self->db_, params.size()); !lim)
            {
                co_yield std::unexpected<Core::DbError>{ lim.error() };
                co_return;
            }
            QueryTraceGuard trace_guard(*self, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(self->db_, sql);
            if (!stmt_res)
            {
                co_yield std::unexpected<Core::DbError>{ stmt_res.error() };
                co_return;
            }
            auto& stmt = *stmt_res;
            CursorRegGuard cursor_guard(*self, &stmt);
            if (auto bind_res = detail::bind_dynamic_params(self->db_, stmt.raw(), std::span<const DynamicCell>{ params }); !bind_res)
            {
                co_yield std::unexpected<Core::DbError>{ bind_res.error() };
                co_return;
            }
            while (true)
            {
                if (stmt.raw() == nullptr)
                {
                    co_yield std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                        "Stream cursor finalized by transaction rollback or connection close") };
                    co_return;
                }
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    co_return;
                }
                if (step_rc != SQLITE_ROW)
                {
                    co_yield std::unexpected<Core::DbError>{ detail::map_sqlite_db_error(self->db_) };
                    co_return;
                }
                auto row_res = detail::decode_row_by_name<RowT>(self->db_, stmt.raw());
                if (!row_res)
                {
                    co_yield std::unexpected<Core::DbError>{ row_res.error() };
                    co_return;
                }
                co_yield std::move(*row_res);
            }
        }

        template<typename RowT>
        static std::generator<std::expected<RowT, Core::DbError>> stream_typed_sql_bound_impl(
            std::shared_ptr<const SQLiteConnection> owner,
            const SQLiteConnection* raw_self,
            std::string sql,
            std::vector<DynamicCell> params)
        {
            const SQLiteConnection* self = owner ? owner.get() : raw_self;
            if (self == nullptr || !self->is_open())
            {
                co_yield std::unexpected<Core::DbError>{ Core::DbError::connection_error("Database connection is closed") };
                co_return;
            }
            if (auto lim = detail::check_variable_limit(self->db_, params.size()); !lim)
            {
                co_yield std::unexpected<Core::DbError>{ lim.error() };
                co_return;
            }
            QueryTraceGuard trace_guard(*self, sql);
            auto stmt_res = detail::SQLiteStatement::prepare_single(self->db_, sql);
            if (!stmt_res)
            {
                co_yield std::unexpected<Core::DbError>{ stmt_res.error() };
                co_return;
            }
            auto& stmt = *stmt_res;
            CursorRegGuard cursor_guard(*self, &stmt);
            if (auto bind_res = detail::bind_dynamic_params(self->db_, stmt.raw(), std::span<const DynamicCell>{ params }); !bind_res)
            {
                co_yield std::unexpected<Core::DbError>{ bind_res.error() };
                co_return;
            }
            while (true)
            {
                if (stmt.raw() == nullptr)
                {
                    co_yield std::unexpected<Core::DbError>{ Core::DbError::connection_error(
                        "Stream cursor finalized by transaction rollback or connection close") };
                    co_return;
                }
                const int step_rc = stmt.step();
                if (step_rc == SQLITE_DONE)
                {
                    co_return;
                }
                if (step_rc != SQLITE_ROW)
                {
                    co_yield std::unexpected<Core::DbError>{ detail::map_sqlite_db_error(self->db_) };
                    co_return;
                }
                auto row_res = detail::decode_row<RowT>(self->db_, stmt.raw());
                if (!row_res)
                {
                    co_yield std::unexpected<Core::DbError>{ row_res.error() };
                    co_return;
                }
                co_yield std::move(*row_res);
            }
        }

        [[nodiscard]] Core::DbError map_sqlite_error(std::string_view msg) const
        {
            return detail::map_sqlite_db_error(db_, msg);
        }

        inline static std::atomic<std::uint64_t> g_batch_sp_counter_{ 0 };
        sqlite3* db_{ nullptr };
        bool is_open_{ false };
        mutable std::move_only_function<void(std::string_view sql, std::chrono::nanoseconds elapsed)> query_tracer_{};
        mutable std::vector<detail::SQLiteStatement*> active_cursors_{};
    };

} // namespace DAL
