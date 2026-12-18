#include <gtest/gtest.h>
#include <sqlgen.hpp>
#include <sqlgen/sqlite.hpp>

import std;
import codefirst.core;
import codefirst.dal;
import codefirst.samples;

#include "TestSupport.hpp"

namespace
{
    TEST(Phase8PocoModeTest, IdentityMapperAndInferredKeyTraits)
    {
        // Identity fast-path
        static_assert(DAL::Mappers::Mappable<PocoUser, PocoUser>);
        static_assert(DAL::Mappers::Mappable<PocoUserRole, PocoUserRole>);

        PocoUser u{ .user_id = 42, .username = "alice" };
        auto mappedDomain = DAL::Mappers::MapperTraits<PocoUser, PocoUser>::to_domain(u);
        auto mappedDto = DAL::Mappers::MapperTraits<PocoUser, PocoUser>::to_dto(u);
        EXPECT_EQ(mappedDomain.user_id.value(), 42);
        EXPECT_EQ(mappedDomain.username, "alice");
        EXPECT_EQ(mappedDto.user_id.value(), 42);

        // InferredKey_t & EntityKey_t
        static_assert(std::same_as<DAL::Schema::InferredKey_t<PocoUser>, Core::SingleKey<std::int32_t>>);
        static_assert(std::same_as<DAL::Schema::InferredKey_t<PocoUserRole>, Core::CompositeKey<std::int32_t, std::int32_t>>);
        static_assert(std::same_as<DAL::Schema::EntityKey_t<PocoUser>, Core::SingleKey<std::int32_t>>);
        static_assert(std::same_as<DAL::Schema::EntityKey_t<PocoUserRole>, Core::CompositeKey<std::int32_t, std::int32_t>>);
        static_assert(std::same_as<DAL::Schema::EntityKey_t<Core::Person>, Core::Person::Key>);

        // EntityMetadata on POCO structs
        using UserMeta = DAL::Schema::EntityMetadata<PocoUser>;
        static_assert(UserMeta::table_name == "PocoUsers");
        static_assert(!UserMeta::is_composite_key);
        static_assert(UserMeta::key_arity == 1);
        EXPECT_EQ(UserMeta::extract_key(u), Core::SingleKey<std::int32_t>{ 42 });

        using UserRoleMeta = DAL::Schema::EntityMetadata<PocoUserRole>;
        static_assert(UserRoleMeta::table_name == "PocoUserRoles");
        static_assert(UserRoleMeta::is_composite_key);
        static_assert(UserRoleMeta::key_arity == 2);
        PocoUserRole ur{ .user_id = 42, .role_id = 7, .assigned_by = "admin" };
        EXPECT_EQ(UserRoleMeta::extract_key(ur), (Core::CompositeKey<std::int32_t, std::int32_t>{ 42, 7 }));
    }

    TEST(Phase8PocoModeTest, ZeroDtoPocoCrudWithLiveSQLite)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());

        PocoDbContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        ASSERT_TRUE(db.users.add(PocoUser{ .username = "alice" }).has_value());
        ASSERT_TRUE(db.roles.add(PocoRole{ .role_name = "Admin" }).has_value());
        ASSERT_TRUE(db.userRoles.add(PocoUserRole{ .user_id = 1, .role_id = 1, .assigned_by = "system" }).has_value());

        EXPECT_EQ(db.users.count(), 1u);
        EXPECT_EQ(db.roles.count(), 1u);
        EXPECT_EQ(db.userRoles.count(), 1u);

        // Single-key POCO find & update
        auto foundUser = db.users.find(1);
        ASSERT_TRUE(foundUser.has_value());
        EXPECT_EQ(foundUser->username, "alice");

        ASSERT_TRUE(db.users.update(PocoUser{ .user_id = 1, .username = "alice_updated" }).has_value());
        auto reloadedUser = db.users.try_find(1);
        ASSERT_TRUE(reloadedUser.has_value());
        ASSERT_TRUE(reloadedUser->has_value());
        EXPECT_EQ(reloadedUser->value().username, "alice_updated");

        // Composite-key POCO find, update, contains, remove
        auto foundLink = db.userRoles.find(1, 1);
        ASSERT_TRUE(foundLink.has_value());
        EXPECT_EQ(foundLink->assigned_by, "system");

        ASSERT_TRUE(db.userRoles.update(PocoUserRole{ .user_id = 1, .role_id = 1, .assigned_by = "root" }).has_value());
        auto reloadedLink = db.userRoles.find(1, 1);
        ASSERT_TRUE(reloadedLink.has_value());
        EXPECT_EQ(reloadedLink->assigned_by, "root");

        EXPECT_TRUE(db.userRoles.contains(1, 1));
        ASSERT_TRUE(db.userRoles.remove(1, 1).has_value());
        EXPECT_FALSE(db.userRoles.contains(1, 1));
        EXPECT_EQ(db.userRoles.count(), 0u);

        ASSERT_TRUE(db.ensure_deleted().has_value());
    }

    // =========================================================================
    // Phase 9 Tests: Compile-Time Topological Foreign-Key Sorting
    // =========================================================================

    class ReversedOrderPocoDbContext : public DAL::DbContextBase<DAL::SQLiteConnection>
    {
    public:
        // Child junction table intentionally declared FIRST, parents AFTER
        Set<PocoUserRole> userRoles{ this };
        Set<PocoRole> roles{ this };
        Set<PocoUser> users{ this };

        explicit ReversedOrderPocoDbContext(std::shared_ptr<DAL::SQLiteConnection> conn)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(conn))
        {
        }
    };

    TEST(Phase9TopologicalFkSortTest, CompileTimeTopologicalOrder_ParentsBeforeChildren)
    {
        // Input order: 0 = PocoUserRole (child), 1 = PocoRole (parent), 2 = PocoUser (parent)
        constexpr auto order = DAL::Schema::topological_dto_order<PocoUserRole, PocoRole, PocoUser>();
        static_assert(order[0] == 1); // PocoRole
        static_assert(order[1] == 2); // PocoUser
        static_assert(order[2] == 0); // PocoUserRole (after both parents)

        constexpr auto rev = DAL::Schema::reverse_index_array(order);
        static_assert(rev[0] == 0); // PocoUserRole dropped first
        static_assert(rev[1] == 2); // PocoUser
        static_assert(rev[2] == 1); // PocoRole
        SUCCEED();
    }

    TEST(Phase9TopologicalFkSortTest, EnsureCreatedAndDeleted_IndependentOfMemberDeclarationOrder)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());

        ReversedOrderPocoDbContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        ASSERT_TRUE(db.users.add(PocoUser{ .username = "bob" }).has_value());
        ASSERT_TRUE(db.roles.add(PocoRole{ .role_name = "Editor" }).has_value());
        ASSERT_TRUE(db.userRoles.add(PocoUserRole{ .user_id = 1, .role_id = 1, .assigned_by = "admin" }).has_value());

        EXPECT_EQ(db.users.count(), 1u);
        EXPECT_EQ(db.roles.count(), 1u);
        EXPECT_EQ(db.userRoles.count(), 1u);

        // Even with PRAGMA foreign_keys = ON and child declared first, ensure_deleted()
        // drops PocoUserRoles before PocoUsers and PocoRoles without FK errors.
        auto dropRes = db.ensure_deleted();
        ASSERT_TRUE(dropRes.has_value()) << dropRes.error().to_string();

        // Recreate cleanly
        ASSERT_TRUE(db.ensure_created().has_value());
        EXPECT_EQ(db.users.count(), 0u);
        EXPECT_EQ(db.roles.count(), 0u);
        EXPECT_EQ(db.userRoles.count(), 0u);
    }

    struct Phase31Member
    {
        static constexpr const char* tablename = "phase31_members";
        sqlgen::PrimaryKey<std::int32_t, true> id{ 0 };
        std::string email{};
        std::optional<std::string> nickname{};
    };

    TEST(Phase31IndexAndPartialIndexDdlTest, CompositeUniqueAndPartialIndexes)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        auto conn = connRes.value();
        ASSERT_TRUE(conn->ensure_table_created<DAL::Schema::PersonDTO>().has_value());
        ASSERT_TRUE(conn->ensure_table_created<Phase31Member>().has_value());

        DAL::DbSet<Core::Person, DAL::Schema::PersonDTO, DAL::SQLiteConnection> people(conn);
        ASSERT_TRUE((people.ensure_index_created<"idx_person_name", "lastName", "firstName">().has_value()));
        ASSERT_TRUE((people.ensure_unique_index_created<"idx_person_unique_name", "firstName", "lastName">().has_value()));

        ASSERT_TRUE(people.add(Core::Person(Core::PersonId{ 1 }, "Ada", "Lovelace")).has_value());
        auto dupPerson = people.add(Core::Person(Core::PersonId{ 2 }, "Ada", "Lovelace"));
        ASSERT_FALSE(dupPerson.has_value());
        EXPECT_EQ(dupPerson.error().code, Core::DbErrorCode::DuplicateKey);

        // Partial unique index: multiple NULL nicknames allowed, duplicate non-NULL fails
        DAL::DbSet<Phase31Member, Phase31Member, DAL::SQLiteConnection> members(conn);
        ASSERT_TRUE((members.where_not_null<"nickname">().ensure_unique_index_created<"idx_unique_nickname", "nickname">().has_value()));

        ASSERT_TRUE(members.add(Phase31Member{ .email = "a@example.com", .nickname = std::nullopt }).has_value());
        ASSERT_TRUE(members.add(Phase31Member{ .email = "b@example.com", .nickname = std::nullopt }).has_value());
        ASSERT_TRUE(members.add(Phase31Member{ .email = "c@example.com", .nickname = "ada" }).has_value());
        auto dupNick = members.add(Phase31Member{ .email = "d@example.com", .nickname = "ada" });
        ASSERT_FALSE(dupNick.has_value());
        EXPECT_EQ(dupNick.error().code, Core::DbErrorCode::DuplicateKey);
    }

    // =========================================================================
    // Phase 32: Multi-Column Server-Side Tuple Projections
    // =========================================================================

    TEST(Phase37SqliteHardeningTest, CompositePkUniqueAndFkEnforcementOnFreshConnect)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase30DbContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        // Foreign keys must be enforced automatically on fresh connect()
        auto badFk = db.personSomethings.add(Core::Person_Something(Core::PersonId{ 999 }, Core::SomethingId{ 999 }, "Invalid"));
        ASSERT_FALSE(badFk.has_value());

        auto pRes = db.people.add(Core::Person(Core::PersonId{ 0 }, "Ada", "Lovelace"));
        ASSERT_TRUE(pRes.has_value()) << pRes.error().to_string();
        auto sRes = db.somethings.add(Core::Something(Core::SomethingId{ 0 }, "Engine", "Tech"));
        ASSERT_TRUE(sRes.has_value()) << sRes.error().to_string();

        const auto pid = Core::PersonId{ 1 };
        const auto sid = Core::SomethingId{ 1 };

        auto okAssoc = db.personSomethings.add(Core::Person_Something(pid, sid, "Creator"));
        ASSERT_TRUE(okAssoc.has_value()) << okAssoc.error().to_string();

        // Duplicate composite key must fail with DuplicateKey
        auto dupAssoc = db.personSomethings.add(Core::Person_Something(pid, sid, "Duplicate"));
        ASSERT_FALSE(dupAssoc.has_value());
        EXPECT_EQ(dupAssoc.error().code, Core::DbErrorCode::DuplicateKey);

        // Update existing composite-key row in-place
        auto updateAssoc = db.personSomethings.update(Core::Person_Something(pid, sid, "Maintainer"));
        ASSERT_TRUE(updateAssoc.has_value()) << updateAssoc.error().to_string();

        auto all = db.personSomethings.to_vector();
        ASSERT_EQ(all.size(), 1u);
        EXPECT_EQ(all[0].getAssociationType(), "Maintainer");
    }

    // =========================================================================
    // Phase 38: Runtime SQLite Schema & Table Introspection API
    // =========================================================================

    struct CompositePkPairDTO
    {
        static constexpr const char* tablename = "CompositePkPairs";
        sqlgen::PrimaryKey<std::string, false> first{};
        sqlgen::PrimaryKey<std::string, false> second{};
        std::string value{};
    };

    TEST(Phase38SchemaIntrospectionTest, ListTablesTableInfoAndExecuteRaw)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase30DbContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        auto tablesRes = db.list_tables();
        ASSERT_TRUE(tablesRes.has_value()) << tablesRes.error().to_string();
        const auto& tables = *tablesRes;
        EXPECT_NE(std::ranges::find(tables, std::string_view("Person")), tables.end());
        EXPECT_NE(std::ranges::find(tables, std::string_view("Something")), tables.end());
        EXPECT_NE(std::ranges::find(tables, std::string_view("Person_Something")), tables.end());

        auto personColsRes = db.table_info("Person");
        ASSERT_TRUE(personColsRes.has_value()) << personColsRes.error().to_string();
        ASSERT_EQ(personColsRes->size(), 3u);
        EXPECT_EQ((*personColsRes)[0].name, "id");
        EXPECT_EQ((*personColsRes)[0].pk_index, 1);
        EXPECT_EQ((*personColsRes)[1].name, "first_name");
        EXPECT_EQ((*personColsRes)[2].name, "last_name");

        auto somethingColsRes = db.table_info("Something");
        ASSERT_TRUE(somethingColsRes.has_value()) << somethingColsRes.error().to_string();
        ASSERT_EQ(somethingColsRes->size(), 4u);
        EXPECT_EQ((*somethingColsRes)[3].name, "description");
        EXPECT_FALSE((*somethingColsRes)[3].not_null);

        auto psColsRes = db.table_info("Person_Something");
        ASSERT_TRUE(psColsRes.has_value()) << psColsRes.error().to_string();
        ASSERT_EQ(psColsRes->size(), 3u);
        EXPECT_EQ((*psColsRes)[0].name, "person_id");
        EXPECT_EQ((*psColsRes)[0].pk_index, 1);
        EXPECT_EQ((*psColsRes)[1].name, "something_id");
        EXPECT_EQ((*psColsRes)[1].pk_index, 2);
        EXPECT_EQ((*psColsRes)[2].name, "association_type");
        EXPECT_EQ((*psColsRes)[2].pk_index, 0);

        ASSERT_TRUE(connRes.value()->ensure_table_created<CompositePkPairDTO>().has_value());
        auto pairColsRes = db.table_info("CompositePkPairs");
        ASSERT_TRUE(pairColsRes.has_value()) << pairColsRes.error().to_string();
        ASSERT_EQ(pairColsRes->size(), 3u);
        EXPECT_EQ((*pairColsRes)[0].name, "first");
        EXPECT_EQ((*pairColsRes)[0].pk_index, 1);
        EXPECT_EQ((*pairColsRes)[1].name, "second");
        EXPECT_EQ((*pairColsRes)[1].pk_index, 2);
        EXPECT_EQ((*pairColsRes)[2].name, "value");
        EXPECT_EQ((*pairColsRes)[2].pk_index, 0);
        DAL::DbSet<CompositePkPairDTO, CompositePkPairDTO, DAL::SQLiteConnection> pairSet(connRes.value());
        EXPECT_TRUE(pairSet.add(CompositePkPairDTO{ .first = "a", .second = "b", .value = "v1" }).has_value());
        EXPECT_TRUE(pairSet.add(CompositePkPairDTO{ .first = "a", .second = "c", .value = "v2" }).has_value());
        auto dupPair = pairSet.add(CompositePkPairDTO{ .first = "a", .second = "b", .value = "dup" });
        ASSERT_FALSE(dupPair.has_value());
        EXPECT_EQ(dupPair.error().code, Core::DbErrorCode::DuplicateKey);

        EXPECT_TRUE(db.execute_raw("CREATE INDEX IF NOT EXISTS idx_person_last ON Person (last_name);").has_value());
        EXPECT_FALSE(db.execute_raw("").has_value());
    }

    // =========================================================================
    // Phase 39: Transactional Correctness, Strong-ID Safety & Lifecycle Hardening
    // =========================================================================

    TEST(Phase40ErrorCodesAndOptionsTest, ExtendedNativeCodesAndConnectionOptions)
    {
        DAL::SQLiteConnectionOptions opts{ .foreign_keys = true, .busy_timeout = std::chrono::milliseconds{ 2500 }, .wal_mode = false };
        auto connRes = DAL::SQLiteConnection::connect(":memory:", opts);
        ASSERT_TRUE(connRes.has_value());
        Phase30DbContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        // Trigger foreign key violation and verify native_code is populated (SQLITE_CONSTRAINT_FOREIGNKEY = 787)
        auto fkErr = db.personSomethings.add(Core::Person_Something(Core::PersonId{ 100 }, Core::SomethingId{ 200 }, "BadFK"));
        ASSERT_FALSE(fkErr.has_value());
        EXPECT_EQ(fkErr.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_NE(fkErr.error().native_code, 0);
    }

    // =========================================================================
    // Phase 41: Parameterized Dynamic Row Query API (query_rows / execute_prepared)
    // =========================================================================

    TEST(Phase41DynamicQueryTest, QueryRowsAndExecutePreparedWithAllCellTypes)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase30DbContext db(connRes.value());

        ASSERT_TRUE(
            db.execute_raw("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT, price REAL, note TEXT, payload BLOB);").has_value());

        const std::vector<std::byte> blobData{ std::byte{ 0xDE }, std::byte{ 0xAD }, std::byte{ 0xBE }, std::byte{ 0xEF } };
        const std::array<DAL::DynamicCell, 5> insertParams{ std::int64_t{ 1 }, std::string{ "Widget" }, 19.99, std::monostate{}, blobData };
        ASSERT_TRUE(db.execute_prepared(
                          "INSERT INTO items (id, name, price, note, payload) VALUES (?, ?, ?, ?, ?);",
                          std::span<const DAL::DynamicCell>{ insertParams })
                        .has_value());

        const std::array<DAL::DynamicCell, 1> queryParams{ std::string{ "Widget" } };
        auto res = db.query_rows(
            "SELECT id, name, price, note, payload FROM items WHERE name = ?;", std::span<const DAL::DynamicCell>{ queryParams });
        ASSERT_TRUE(res.has_value()) << res.error().to_string();
        ASSERT_EQ(res->columns.size(), 5u);
        EXPECT_EQ(res->columns[1], "name");
        ASSERT_EQ(res->rows.size(), 1u);

        const auto& cells = res->rows[0].cells;
        EXPECT_EQ(std::get<std::int64_t>(cells[0]), 1);
        EXPECT_EQ(std::get<std::string>(cells[1]), "Widget");
        EXPECT_DOUBLE_EQ(std::get<double>(cells[2]), 19.99);
        EXPECT_TRUE(std::holds_alternative<std::monostate>(cells[3]));
        EXPECT_EQ(std::get<std::vector<std::byte>>(cells[4]), blobData);
    }

    TEST(Phase43ReopenForeignKeyTest, ReopeningExistingDbWithoutEnsureCreatedEnforcesForeignKeys)
    {
        const auto dbPath = make_unique_temp_db_path("codefirst_phase43_fk_reopen");
        const ScopedTempDbCleanup cleanup{ dbPath };

        {
            auto connRes = DAL::SQLiteConnection::connect(dbPath);
            ASSERT_TRUE(connRes.has_value());
            auto& conn = *connRes.value();
            ASSERT_TRUE(conn.execute_raw("CREATE TABLE Parent (id INTEGER PRIMARY KEY);").has_value());
            ASSERT_TRUE(conn.execute_raw("CREATE TABLE Child (id INTEGER PRIMARY KEY, parent_id INTEGER NOT NULL REFERENCES Parent(id));")
                            .has_value());
            ASSERT_TRUE(conn.execute_raw("INSERT INTO Parent (id) VALUES (1);").has_value());
            conn.close();
        }

        {
            // Reopen without calling ensure_created() or any schema DDL
            auto reopenedRes = DAL::SQLiteConnection::connect(dbPath);
            ASSERT_TRUE(reopenedRes.has_value());
            auto& reopened = *reopenedRes.value();

            auto fkRes = reopened.query_rows("PRAGMA foreign_keys;");
            ASSERT_TRUE(fkRes.has_value());
            ASSERT_EQ(fkRes->rows.size(), 1u);
            ASSERT_EQ(std::get<std::int64_t>(fkRes->rows[0].cells[0]), 1);

            // Inserting a child referencing a missing parent must fail with ConstraintViolation
            auto badInsert = reopened.execute_raw("INSERT INTO Child (id, parent_id) VALUES (10, 999);");
            ASSERT_FALSE(badInsert.has_value());
            EXPECT_EQ(badInsert.error().code, Core::DbErrorCode::ConstraintViolation);

            reopened.close();
        }
    }

    // =========================================================================
    // Phase 50 (P1): Transactional ensure_created() & PRAGMA user_version Hooks
    // =========================================================================

    struct FirstGoodSchemaDTO
    {
        static constexpr auto tablename = "FirstGoodSchema";
        sqlgen::PrimaryKey<std::int32_t, true> id{ 0 };
        std::string name;
    };

    struct SecondBadSchemaDTO
    {
        // Deliberately invalid quoted table name to force DDL failure on second table.
        static constexpr auto tablename = "Bad\"Table";
        sqlgen::PrimaryKey<std::int32_t, true> id{ 0 };
        std::string name;
    };

    struct SecondReservedSqliteSchemaDTO
    {
        // Valid identifier that passes client-side validation and triggers a genuine SQLite DDL error
        // ("object name reserved for internal use: sqlite_reserved_ddl_fail").
        static constexpr auto tablename = "sqlite_reserved_ddl_fail";
        sqlgen::PrimaryKey<std::int32_t, true> id{ 0 };
        std::string name;
    };

    struct PartialFailSchemaContext : DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<FirstGoodSchemaDTO> first{ this };
        Set<SecondBadSchemaDTO> second{ this };

        explicit PartialFailSchemaContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    struct SqliteLevelFailSchemaContext : DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<FirstGoodSchemaDTO> first{ this };
        Set<SecondReservedSqliteSchemaDTO> second{ this };

        explicit SqliteLevelFailSchemaContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    TEST(Phase50SchemaVersioningTest, EnsureCreatedIsTransactionalAndRollsBackEarlierTablesOnFailure)
    {
        // 1. Client-side identifier validation failure rolls back earlier tables.
        {
            auto connRes = DAL::SQLiteConnection::connect(":memory:");
            ASSERT_TRUE(connRes.has_value());
            PartialFailSchemaContext db(connRes.value());

            auto res = db.ensure_created();
            ASSERT_FALSE(res.has_value());
            EXPECT_FALSE(db.in_transaction());

            auto tablesRes = db.list_tables();
            ASSERT_TRUE(tablesRes.has_value());
            EXPECT_FALSE(std::ranges::contains(*tablesRes, std::string_view{ "FirstGoodSchema" }));
        }

        // 2. Genuine SQLite-level DDL execution failure also rolls back earlier created tables.
        {
            auto connRes = DAL::SQLiteConnection::connect(":memory:");
            ASSERT_TRUE(connRes.has_value());
            SqliteLevelFailSchemaContext db(connRes.value());

            auto res = db.ensure_created();
            ASSERT_FALSE(res.has_value());
            EXPECT_FALSE(db.in_transaction());

            auto tablesRes = db.list_tables();
            ASSERT_TRUE(tablesRes.has_value());
            EXPECT_FALSE(std::ranges::contains(*tablesRes, std::string_view{ "FirstGoodSchema" }));
        }
    }

    TEST(Phase50SchemaVersioningTest, UserVersionAndTransactionalMigrateToHook)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase30DbContext db(connRes.value());

        auto v0 = db.try_user_version();
        ASSERT_TRUE(v0.has_value());
        EXPECT_EQ(*v0, 0);

        // Upgrade 0 -> 1: creates base tables + adds an extra column via migration callback.
        int calls = 0;
        auto m1 = db.migrate_to(
            1,
            [&](std::int32_t from_v, std::int32_t to_v) -> std::expected<void, Core::DbError>
            {
                ++calls;
                EXPECT_EQ(from_v, 0);
                EXPECT_EQ(to_v, 1);
                return db.execute_raw("ALTER TABLE Person ADD COLUMN nickname TEXT;");
            });
        ASSERT_TRUE(m1.has_value()) << m1.error().to_string();
        EXPECT_EQ(calls, 1);
        EXPECT_EQ(db.try_user_version().value(), 1);

        // Idempotent re-run at version 1 must not re-invoke migration callback.
        auto m1Again = db.migrate_to(
            1,
            [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
            {
                ++calls;
                return {};
            });
        ASSERT_TRUE(m1Again.has_value());
        EXPECT_EQ(calls, 1);

        // Failed migration 1 -> 2 must roll back both DDL changes and user_version.
        auto m2Fail = db.migrate_to(
            2,
            [&](std::int32_t from_v, std::int32_t to_v) -> std::expected<void, Core::DbError>
            {
                EXPECT_EQ(from_v, 1);
                EXPECT_EQ(to_v, 2);
                auto ok = db.execute_raw("CREATE TABLE TempV2 (id INTEGER PRIMARY KEY);");
                if (!ok)
                {
                    return ok;
                }
                return std::unexpected<Core::DbError>{ Core::DbError::unknown("abort v2 migration") };
            });
        ASSERT_FALSE(m2Fail.has_value());
        EXPECT_EQ(db.try_user_version().value(), 1);
        auto tablesAfterFail = db.list_tables();
        ASSERT_TRUE(tablesAfterFail.has_value());
        EXPECT_FALSE(std::ranges::contains(*tablesAfterFail, std::string_view{ "TempV2" }));

        // Downgrade 1 -> 0 must be rejected cleanly.
        auto downgrade = db.migrate_to(
            0,
            [](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
            {
                return {};
            });
        ASSERT_FALSE(downgrade.has_value());
        EXPECT_EQ(downgrade.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(db.try_user_version().value(), 1);
    }

    // =========================================================================
    // Phase 54 (P1/P2): SQLite Error Fidelity, Float Precision & Escaping
    // =========================================================================

    struct ExactFloatDTO
    {
        static constexpr auto tablename = "ExactFloats";
        sqlgen::PrimaryKey<std::int32_t, false> id{ 0 };
        double val = 0.0;
    };

    struct ApostropheTableDTO
    {
        static constexpr auto tablename = "User'sNotes";
        sqlgen::PrimaryKey<std::int32_t, false> id{ 0 };
        std::string body;
    };

    struct Phase54DriverContext : DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<ExactFloatDTO> floats{ this };
        Set<ApostropheTableDTO> notes{ this };

        explicit Phase54DriverContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    TEST(Phase54SqliteDriverFidelityTest, TriggerRaiseMapsToConstraintViolationAndClientErrorIsNotStale)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        auto conn = connRes.value();
        Phase30DbContext db(conn);
        ASSERT_TRUE(db.ensure_created().has_value());

        // 1. Trigger RAISE(ABORT, 'custom rule') has SQLITE_CONSTRAINT_TRIGGER -> MUST map to ConstraintViolation.
        ASSERT_TRUE(conn->execute_raw(
                            "CREATE TRIGGER trg_reject_custom BEFORE INSERT ON Person WHEN NEW.first_name = 'Forbidden' "
                            "BEGIN SELECT RAISE(ABORT, 'custom business rule'); END;")
                        .has_value());
        auto trigRes = db.people.add(Core::Person(Core::PersonId{ 1 }, "Forbidden", "User"));
        ASSERT_FALSE(trigRes.has_value());
        EXPECT_EQ(trigRes.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_NE(trigRes.error().native_code, 0);

        // 2. Force a DuplicateKey error, then trigger client-side validation errors; stale SQLite errcode MUST NOT leak.
        ASSERT_TRUE(db.people.add(Core::Person(Core::PersonId{ 10 }, "Alice", "One")).has_value());
        auto dupRes = db.people.add(Core::Person(Core::PersonId{ 10 }, "Alice", "Dup"));
        ASSERT_FALSE(dupRes.has_value());
        EXPECT_EQ(dupRes.error().code, Core::DbErrorCode::DuplicateKey);

        auto negTimeout = conn->set_busy_timeout(std::chrono::milliseconds{ -5 });
        ASSERT_FALSE(negTimeout.has_value());
        EXPECT_EQ(negTimeout.error().code, Core::DbErrorCode::ConstraintViolation);

        auto badDtoRes = conn->try_insert(SecondBadSchemaDTO{ .id = 1, .name = "x" });
        ASSERT_FALSE(badDtoRes.has_value());
        EXPECT_EQ(badDtoRes.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(badDtoRes.error().native_code, 0);

        // 3. Missing-row update directly returns NotFound without relying on sticky SQLite errcode.
        auto missingUpd = db.people.update(Core::Person(Core::PersonId{ 999 }, "Ghost", "User"));
        ASSERT_FALSE(missingUpd.has_value());
        EXPECT_EQ(missingUpd.error().code, Core::DbErrorCode::NotFound);
    }

    TEST(Phase54SqliteDriverFidelityTest, FloatDoubleRoundTripPreservesExactIeee754Precision)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase54DriverContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        const std::vector<double> values{
            3.1415926535897931, 1.2345678901234567e-12, -9.8765432109876543e15, 0.1 + 0.2, 2.2250738585072014e-308
        };
        for (std::size_t i = 0; i < values.size(); ++i)
        {
            ASSERT_TRUE(db.floats.add(ExactFloatDTO{ .id = static_cast<std::int32_t>(i + 1), .val = values[i] }).has_value());
        }

        for (std::size_t i = 0; i < values.size(); ++i)
        {
            auto found = db.floats.find(static_cast<std::int32_t>(i + 1));
            ASSERT_TRUE(found.has_value());
            EXPECT_EQ(found->val, values[i]) << "Precision lost at index " << i;
        }
    }

    TEST(Phase54SqliteDriverFidelityTest, ApostropheQuotedTableWithEmbeddedNulWhereLiteralWorks)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase54DriverContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        const std::string withNul("alpha\0beta", 10);
        ASSERT_TRUE(db.notes.add(ApostropheTableDTO{ .id = 1, .body = withNul }).has_value());
        ASSERT_TRUE(db.notes.add(ApostropheTableDTO{ .id = 2, .body = "alpha" }).has_value());

        auto matched = db.notes.where_equal<"body">(withNul).try_to_vector();
        ASSERT_TRUE(matched.has_value()) << matched.error().to_string();
        ASSERT_EQ(matched->size(), 1u);
        EXPECT_EQ(matched->front().id.value(), 1);
        EXPECT_EQ(matched->front().body, withNul);
    }

    // =========================================================================
    // Phase 56 (P0/P1): Strict Numeric Storage, Streaming Decoder & Wide Sum
    // =========================================================================

    struct StrictNumericDTO
    {
        static constexpr auto tablename = "StrictNumerics";
        sqlgen::PrimaryKey<std::int32_t, false> id{ 0 };
        std::int8_t small_score = 0;
        std::uint64_t big_counter = 0;
    };

    struct Phase56NumericContext : DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<StrictNumericDTO> items{ this };

        explicit Phase56NumericContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    TEST(Phase56StrictNumericTest, RejectsOversizedUint64AndCorruptOrOutOfRangeReadsAndWidensSum)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        auto conn = connRes.value();
        EXPECT_NE(conn->native_handle(), nullptr);

        Phase56NumericContext db(conn);
        ASSERT_TRUE(db.ensure_created().has_value());

        // 1. Oversized uint64_t (>= 2^63) MUST be rejected before storage (never coerced to lossy REAL).
        const std::uint64_t twoPow63 = 1ULL << 63;
        auto ovfSingle = db.items.add(StrictNumericDTO{ .id = 1, .small_score = 10, .big_counter = twoPow63 });
        ASSERT_FALSE(ovfSingle.has_value());
        EXPECT_EQ(ovfSingle.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(db.items.count(), 0u);

        std::vector<StrictNumericDTO> batch{
            StrictNumericDTO{ .id = 1, .small_score = 100, .big_counter = 42 },
            StrictNumericDTO{ .id = 2, .small_score = 100, .big_counter = twoPow63 + 1ULL },
        };
        auto ovfBatch = db.items.add_range(batch);
        ASSERT_FALSE(ovfBatch.has_value());
        EXPECT_EQ(ovfBatch.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(db.items.count(), 0u);

        // 2. Valid narrow int8_t rows summing past 127 MUST widen to int64_t (200, not -56).
        ASSERT_TRUE(db.items.add(StrictNumericDTO{ .id = 1, .small_score = 100, .big_counter = 10 }).has_value());
        ASSERT_TRUE(db.items.add(StrictNumericDTO{ .id = 2, .small_score = 100, .big_counter = 20 }).has_value());
        auto sumRes = db.items.try_sum<"small_score">();
        ASSERT_TRUE(sumRes.has_value()) << sumRes.error().to_string();
        EXPECT_EQ(*sumRes, std::optional<std::int64_t>{ 200 });

        // 3. Trailing-garbage text ("17ms") and out-of-range integer (128) MUST fail strictly across
        //    entity reads, single-column projections, and tuple projections.
        ASSERT_TRUE(conn->execute_raw("INSERT INTO StrictNumerics (id, small_score, big_counter) VALUES (3, '17ms', 30);").has_value());
        auto badTextRead = db.items.try_find(3);
        ASSERT_FALSE(badTextRead.has_value());
        EXPECT_EQ(badTextRead.error().code, Core::DbErrorCode::ConstraintViolation);

        auto badTextProj = db.items.where_equal<"id">(3).try_select<"small_score">();
        ASSERT_FALSE(badTextProj.has_value());
        EXPECT_EQ(badTextProj.error().code, Core::DbErrorCode::ConstraintViolation);

        auto badTextTuple = db.items.where_equal<"id">(3).try_select_columns<"id", "small_score">();
        ASSERT_FALSE(badTextTuple.has_value());
        EXPECT_EQ(badTextTuple.error().code, Core::DbErrorCode::ConstraintViolation);

        ASSERT_TRUE(conn->execute_raw("INSERT INTO StrictNumerics (id, small_score, big_counter) VALUES (4, 128, 40);").has_value());
        auto badRangeRead = db.items.try_find(4);
        ASSERT_FALSE(badRangeRead.has_value());
        EXPECT_EQ(badRangeRead.error().code, Core::DbErrorCode::ConstraintViolation);

        auto badRangeProj = db.items.where_equal<"id">(4).try_select<"small_score">();
        ASSERT_FALSE(badRangeProj.has_value());
        EXPECT_EQ(badRangeProj.error().code, Core::DbErrorCode::ConstraintViolation);

        auto badRangeAgg = db.items.where_equal<"id">(4).try_max<"small_score">();
        ASSERT_FALSE(badRangeAgg.has_value());
        EXPECT_EQ(badRangeAgg.error().code, Core::DbErrorCode::ConstraintViolation);
    }

    // =========================================================================
    // Phase 58: Concurrent BEGIN IMMEDIATE Migrations & Declared FK Target Col
    // =========================================================================

    struct CompositeRefParentDTO
    {
        static constexpr auto tablename = "CompositeRefParents";
        static constexpr std::array<bool, 3> unique_field_flags{ false, true, false };
        sqlgen::PrimaryKey<std::int32_t> tenant_id{ 0 };
        sqlgen::PrimaryKey<std::int32_t> code_id{ 0 };
        std::string label;
    };

    struct CompositeRefChildDTO
    {
        static constexpr auto tablename = "CompositeRefChildren";
        sqlgen::PrimaryKey<std::int32_t> child_id{ 0 };
        sqlgen::ForeignKey<std::int32_t, CompositeRefParentDTO, "code_id"> parent_code{ 0 };
        std::string note;
    };

    struct Phase58FkNavContext : public DAL::DbContextBase<DAL::SQLiteConnection>
    {
        explicit Phase58FkNavContext(std::shared_ptr<DAL::SQLiteConnection> conn)
            : DbContextBase(std::move(conn))
        {
        }

        Set<CompositeRefParentDTO> parents{ this };
        Set<CompositeRefChildDTO> children{ this };
    };

    TEST(Phase58SnapshotAndFkTargetTest, ConcurrentMigrateToSerializesWithBeginImmediateAndPreventsDowngrade)
    {
        const auto dbPath = make_unique_temp_db_path("codefirst_phase58_migrate_race");
        const ScopedTempDbCleanup cleanup{ dbPath };

        DAL::SQLiteConnectionOptions opts;
        opts.foreign_keys = true;
        opts.busy_timeout = std::chrono::milliseconds(5000);
        opts.wal_mode = true;

        auto connARes = DAL::SQLiteConnection::connect(dbPath, opts);
        ASSERT_TRUE(connARes.has_value()) << connARes.error().to_string();
        auto connBRes = DAL::SQLiteConnection::connect(dbPath, opts);
        ASSERT_TRUE(connBRes.has_value()) << connBRes.error().to_string();

        auto connA = connARes.value();
        auto connB = connBRes.value();

        std::promise<void> enteredMigration;
        auto enteredFuture = enteredMigration.get_future();

        // Thread B attempts to migrate to version 2 while Thread A holds BEGIN IMMEDIATE migrating 0 -> 3.
        std::expected<void, Core::DbError> resB{};
        std::thread threadB(
            [&]()
            {
                enteredFuture.wait();
                Phase30DbContext dbB(connB);
                resB = dbB.migrate_to(
                    2,
                    [](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                    {
                        return {};
                    });
            });

        Phase30DbContext dbA(connA);
        auto resA = dbA.migrate_to(
            3,
            [&](std::int32_t from, std::int32_t to) -> std::expected<void, Core::DbError>
            {
                EXPECT_EQ(from, 0);
                EXPECT_EQ(to, 3);
                enteredMigration.set_value();
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                return connA->execute_raw("CREATE TABLE IF NOT EXISTS migrate_v3_marker (v INTEGER NOT NULL);");
            });

        threadB.join();

        ASSERT_TRUE(resA.has_value()) << resA.error().to_string();
        // Thread B MUST see version 3 inside its own BEGIN IMMEDIATE snapshot and reject downgrade 3 -> 2.
        ASSERT_FALSE(resB.has_value());
        EXPECT_EQ(resB.error().code, Core::DbErrorCode::ConstraintViolation);
        auto verRes = dbA.try_user_version();
        ASSERT_TRUE(verRes.has_value());
        EXPECT_EQ(*verRes, 3);

        // Concurrent idempotent race to version 4: callback MUST run exactly once across both connections.
        std::atomic<int> v4CallbackCount{ 0 };
        std::promise<void> v4Entered;
        auto v4Future = v4Entered.get_future();
        std::expected<void, Core::DbError> resB4{};
        std::thread threadB4(
            [&]()
            {
                v4Future.wait();
                Phase30DbContext dbB4(connB);
                resB4 = dbB4.migrate_to(
                    4,
                    [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                    {
                        ++v4CallbackCount;
                        return {};
                    });
            });
        auto resA4 = dbA.migrate_to(
            4,
            [&](std::int32_t from, std::int32_t to) -> std::expected<void, Core::DbError>
            {
                EXPECT_EQ(from, 3);
                EXPECT_EQ(to, 4);
                ++v4CallbackCount;
                v4Entered.set_value();
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                return {};
            });
        threadB4.join();

        ASSERT_TRUE(resA4.has_value()) << resA4.error().to_string();
        ASSERT_TRUE(resB4.has_value()) << resB4.error().to_string();
        EXPECT_EQ(v4CallbackCount.load(), 1);
        EXPECT_EQ(dbA.try_user_version().value_or(-1), 4);

        connA->close();
        connB->close();
    }

    TEST(Phase58SnapshotAndFkTargetTest, ForeignKeyNavigationHonorsDeclaredReferencedColumnOnCompositeParent)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase58FkNavContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        // Overlapping values between tenant_id and code_id:
        // p1 has tenant_id=10, code_id=20; p2 has tenant_id=20, code_id=10.
        // Child FK explicitly references CompositeRefParents("code_id"), NOT tenant_id.
        const CompositeRefParentDTO p1{ .tenant_id = 10, .code_id = 20, .label = "ParentCode20" };
        const CompositeRefParentDTO p2{ .tenant_id = 20, .code_id = 10, .label = "ParentCode10" };
        ASSERT_TRUE(db.parents.add(p1).has_value());
        ASSERT_TRUE(db.parents.add(p2).has_value());

        const CompositeRefChildDTO c1{ .child_id = 1, .parent_code = 20, .note = "BelongsToP1" };
        const CompositeRefChildDTO c2{ .child_id = 2, .parent_code = 10, .note = "BelongsToP2" };
        ASSERT_TRUE(db.children.add(c1).has_value());
        ASSERT_TRUE(db.children.add(c2).has_value());

        auto childrenOfP1 = db.query_children<CompositeRefChildDTO>(p1);
        ASSERT_TRUE(childrenOfP1.has_value()) << childrenOfP1.error().to_string();
        ASSERT_EQ(childrenOfP1->size(), 1u);
        EXPECT_EQ(childrenOfP1->front().note, "BelongsToP1");

        auto parentOfC1 = db.query_parent<CompositeRefParentDTO>(c1);
        ASSERT_TRUE(parentOfC1.has_value()) << parentOfC1.error().to_string();
        ASSERT_TRUE(parentOfC1->has_value());
        EXPECT_EQ((*parentOfC1)->label, "ParentCode20");

        auto batchParents = db.query_parents_batch<CompositeRefParentDTO>(std::vector<CompositeRefChildDTO>{ c1 });
        ASSERT_TRUE(batchParents.has_value()) << batchParents.error().to_string();
        ASSERT_EQ(batchParents->size(), 1u);
        EXPECT_EQ(batchParents->front().label, "ParentCode20");

        auto grouped = db.query_children_grouped<CompositeRefChildDTO>(std::vector<CompositeRefParentDTO>{ p1, p2 });
        ASSERT_TRUE(grouped.has_value()) << grouped.error().to_string();
        ASSERT_EQ(grouped->size(), 2u);
        ASSERT_EQ((*grouped)[0].second.size(), 1u);
        EXPECT_EQ((*grouped)[0].second.front().note, "BelongsToP1");
        ASSERT_EQ((*grouped)[1].second.size(), 1u);
        EXPECT_EQ((*grouped)[1].second.front().note, "BelongsToP2");
    }

    // =========================================================================
    // Phase 59: Derived DbContext Inheritance & Null-Connection Safety
    // =========================================================================

    struct Phase59BaseAuthorContext : public DAL::DbContextBase<DAL::SQLiteConnection>
    {
        explicit Phase59BaseAuthorContext(std::shared_ptr<DAL::SQLiteConnection> conn)
            : DbContextBase(std::move(conn))
        {
        }

        Set<Phase25Author> authors{ this };
    };

    struct Phase59DerivedLibraryContext : public Phase59BaseAuthorContext
    {
        explicit Phase59DerivedLibraryContext(std::shared_ptr<DAL::SQLiteConnection> conn)
            : Phase59BaseAuthorContext(std::move(conn))
        {
        }

        Set<Phase25Book> books{ this };
    };

    TEST(Phase59ContextRobustnessTest, DerivedDbContextInheritsBaseDbSetsForSchemaAndNavigation)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        Phase59DerivedLibraryContext db(connRes.value());

        ASSERT_TRUE(db.ensure_created().has_value());
        auto tablesRes = db.list_tables();
        ASSERT_TRUE(tablesRes.has_value());
        EXPECT_TRUE(std::ranges::contains(*tablesRes, std::string_view{ "phase25_authors" }));
        EXPECT_TRUE(std::ranges::contains(*tablesRes, std::string_view{ "phase25_books" }));

        auto author = db.authors.add_returning(Phase25Author{ .author_id = 0, .name = "Ada" });
        ASSERT_TRUE(author.has_value()) << author.error().to_string();
        auto book =
            db.books.add_returning(Phase25Book{ .book_id = 0, .author_id = author->author_id.value(), .title = "Notes", .genre = "Math" });
        ASSERT_TRUE(book.has_value()) << book.error().to_string();

        auto childrenRes = db.query_children<Phase25Book>(*author);
        ASSERT_TRUE(childrenRes.has_value()) << childrenRes.error().to_string();
        ASSERT_EQ(childrenRes->size(), 1u);
        EXPECT_EQ(childrenRes->front().title, "Notes");

        auto parentRes = db.query_parent<Phase25Author>(*book);
        ASSERT_TRUE(parentRes.has_value()) << parentRes.error().to_string();
        ASSERT_TRUE(parentRes->has_value());
        EXPECT_EQ((*parentRes)->name, "Ada");

        ASSERT_TRUE(db.ensure_deleted().has_value());
        auto tablesAfterDrop = db.list_tables();
        ASSERT_TRUE(tablesAfterDrop.has_value());
        EXPECT_FALSE(std::ranges::contains(*tablesAfterDrop, std::string_view{ "phase25_authors" }));
        EXPECT_FALSE(std::ranges::contains(*tablesAfterDrop, std::string_view{ "phase25_books" }));
    }

#if !defined(CODEFIRST_CONTRACTS_ENFORCED)
    TEST(Phase59ContextRobustnessTest, NullConnectionGuardsReturnConnectionErrorWhenContractsDisabled)
    {
        DAL::DbContextBase<DAL::SQLiteConnection> nullCtx{ std::shared_ptr<DAL::SQLiteConnection>{} };
        EXPECT_FALSE(nullCtx.is_connected());

        auto tablesRes = nullCtx.list_tables();
        ASSERT_FALSE(tablesRes.has_value());
        EXPECT_EQ(tablesRes.error().code, Core::DbErrorCode::ConnectionError);

        auto infoRes = nullCtx.table_info("Person");
        ASSERT_FALSE(infoRes.has_value());
        EXPECT_EQ(infoRes.error().code, Core::DbErrorCode::ConnectionError);

        auto rawRes = nullCtx.execute_raw("SELECT 1;");
        ASSERT_FALSE(rawRes.has_value());
        EXPECT_EQ(rawRes.error().code, Core::DbErrorCode::ConnectionError);

        auto queryRes = nullCtx.query_rows("SELECT 1;");
        ASSERT_FALSE(queryRes.has_value());
        EXPECT_EQ(queryRes.error().code, Core::DbErrorCode::ConnectionError);

        const std::array<DAL::DynamicCell, 1> params{ std::int64_t{ 1 } };
        auto queryParamRes = nullCtx.query_rows("SELECT ?;", std::span<const DAL::DynamicCell>{ params });
        ASSERT_FALSE(queryParamRes.has_value());
        EXPECT_EQ(queryParamRes.error().code, Core::DbErrorCode::ConnectionError);

        auto prepRes = nullCtx.execute_prepared("SELECT 1;");
        ASSERT_FALSE(prepRes.has_value());
        EXPECT_EQ(prepRes.error().code, Core::DbErrorCode::ConnectionError);

        auto prepParamRes = nullCtx.execute_prepared("SELECT ?;", std::span<const DAL::DynamicCell>{ params });
        ASSERT_FALSE(prepParamRes.has_value());
        EXPECT_EQ(prepParamRes.error().code, Core::DbErrorCode::ConnectionError);
    }
#endif

    // =========================================================================
    // Phase 61 (Security S2): SQLite Engine Hardening & Least-Privilege Open Options
    // =========================================================================

    struct SecBadTablenameDto
    {
        static constexpr const char* tablename = "Bad\nTable";
        sqlgen::PrimaryKey<std::int32_t> id{ 0 };
    };

    struct SecBadFkParentDto
    {
        static constexpr const char* tablename = "SecBadFkChild";
        sqlgen::PrimaryKey<std::int32_t> id{ 0 };
        sqlgen::ForeignKey<std::int32_t, SecBadTablenameDto, "id"> parent_id{ 0 };
    };

    TEST(Phase61SqliteHardeningOptionsTest, DefaultEngineHardeningFlagsAreActive)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value()) << connRes.error().to_string();
        auto conn = connRes.value();

        // TRUSTED_SCHEMA is OFF by default.
        auto tsRes = conn->query_rows("PRAGMA trusted_schema;");
        ASSERT_TRUE(tsRes.has_value()) << tsRes.error().to_string();
        ASSERT_EQ(tsRes->rows.size(), 1u);
        ASSERT_EQ(tsRes->rows[0].cells.size(), 1u);
        ASSERT_TRUE(std::holds_alternative<std::int64_t>(tsRes->rows[0].cells[0]));
        EXPECT_EQ(std::get<std::int64_t>(tsRes->rows[0].cells[0]), 0);

        // DEFENSIVE mode blocks direct writes to sqlite_schema even if writable_schema is requested.
        ASSERT_TRUE(conn->execute_prepared("CREATE TABLE t_def (id INTEGER PRIMARY KEY);").has_value());
        (void)conn->execute_prepared("PRAGMA writable_schema = ON;");
        auto corruptRes = conn->execute_prepared("DELETE FROM sqlite_schema WHERE name = 't_def';");
        EXPECT_FALSE(corruptRes.has_value());

        // DQS_DML is OFF by default: double-quoted unknown identifier must NOT silently become a string literal.
        auto dqsRes = conn->query_rows("SELECT \"not_a_real_column\" FROM t_def;");
        EXPECT_FALSE(dqsRes.has_value());

        // ATTACH DATABASE is blocked by default (max_attached = 0).
        auto attachBlocked = conn->execute_prepared("ATTACH DATABASE ':memory:' AS extra_db;");
        EXPECT_FALSE(attachBlocked.has_value());

        // Opting in via max_attached allows ATTACH DATABASE.
        DAL::SQLiteConnectionOptions attachOpts;
        attachOpts.max_attached = 2;
        auto attachConnRes = DAL::SQLiteConnection::connect(":memory:", attachOpts);
        ASSERT_TRUE(attachConnRes.has_value()) << attachConnRes.error().to_string();
        auto attachAllowed = attachConnRes.value()->execute_prepared("ATTACH DATABASE ':memory:' AS extra_db;");
        EXPECT_TRUE(attachAllowed.has_value()) << attachAllowed.error().to_string();
    }

    TEST(Phase61SqliteHardeningOptionsTest, ReadOnlyCreateIfMissingNoFollowAndOwnerOnlyPermissions)
    {
        const auto dbPath = make_unique_temp_db_path("codefirst_phase61_hardening");
        const ScopedTempDbCleanup cleanup{ dbPath };

        // create_if_missing = false must fail when file does not exist and must not create it.
        DAL::SQLiteConnectionOptions noCreateOpts;
        noCreateOpts.create_if_missing = false;
        auto missingRes = DAL::SQLiteConnection::connect(dbPath, noCreateOpts);
        ASSERT_FALSE(missingRes.has_value());
        EXPECT_EQ(missingRes.error().code, Core::DbErrorCode::ConnectionError);
        EXPECT_FALSE(std::filesystem::exists(dbPath));

        // Invalid option combinations are rejected up front.
        DAL::SQLiteConnectionOptions badRoWal;
        badRoWal.read_only = true;
        badRoWal.wal_mode = true;
        auto roWalRes = DAL::SQLiteConnection::connect(dbPath, badRoWal);
        ASSERT_FALSE(roWalRes.has_value());
        EXPECT_EQ(roWalRes.error().code, Core::DbErrorCode::ConstraintViolation);

        DAL::SQLiteConnectionOptions badRoChmod;
        badRoChmod.read_only = true;
        badRoChmod.owner_only_permissions = true;
        auto roChmodRes = DAL::SQLiteConnection::connect(dbPath, badRoChmod);
        ASSERT_FALSE(roChmodRes.has_value());
        EXPECT_EQ(roChmodRes.error().code, Core::DbErrorCode::ConstraintViolation);

        // Create on-disk DB with owner_only_permissions = true and seed one row.
        DAL::SQLiteConnectionOptions ownerOpts;
        ownerOpts.owner_only_permissions = true;
        {
            auto rwConnRes = DAL::SQLiteConnection::connect(dbPath, ownerOpts);
            ASSERT_TRUE(rwConnRes.has_value()) << rwConnRes.error().to_string();
            auto rwConn = rwConnRes.value();
            ASSERT_TRUE(rwConn->ensure_table_created<PocoUser>().has_value());
            DAL::DbSet<PocoUser> users(rwConn);
            ASSERT_TRUE(users.add(PocoUser{ .user_id = 1, .username = "hardened" }).has_value());
        }

#if defined(__unix__) || defined(__APPLE__)
        {
            std::error_code ec;
            const auto perms = std::filesystem::status(dbPath, ec).permissions();
            ASSERT_FALSE(ec);
            const auto rwMask = std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
            const auto groupOtherMask = std::filesystem::perms::group_all | std::filesystem::perms::others_all;
            EXPECT_EQ((perms & rwMask), rwMask);
            EXPECT_EQ((perms & groupOtherMask), std::filesystem::perms::none);
        }
#endif

        // Open read_only = true: reads succeed, writes fail.
        DAL::SQLiteConnectionOptions roOpts;
        roOpts.read_only = true;
        auto roConnRes = DAL::SQLiteConnection::connect(dbPath, roOpts);
        ASSERT_TRUE(roConnRes.has_value()) << roConnRes.error().to_string();
        {
            auto roConn = roConnRes.value();
            DAL::DbSet<PocoUser> roUsers(roConn);
            auto found = roUsers.try_find(1);
            ASSERT_TRUE(found.has_value()) << found.error().to_string();
            ASSERT_TRUE(found->has_value());
            EXPECT_EQ((*found)->username, "hardened");

            auto writeAttempt = roUsers.add(PocoUser{ .user_id = 2, .username = "blocked" });
            EXPECT_FALSE(writeAttempt.has_value());
        }

#if defined(__unix__) || defined(__APPLE__)
        // Symlink open must be rejected by default (no_follow = true) and allowed when no_follow = false.
        const std::string linkPath = dbPath + ".symlink";
        std::error_code symEc;
        std::filesystem::remove(linkPath, symEc);
        std::filesystem::create_symlink(dbPath, linkPath, symEc);
        ASSERT_FALSE(symEc);

        auto symBlocked = DAL::SQLiteConnection::connect(linkPath);
        EXPECT_FALSE(symBlocked.has_value());

        DAL::SQLiteConnectionOptions followOpts;
        followOpts.no_follow = false;
        followOpts.read_only = true;
        auto symAllowed = DAL::SQLiteConnection::connect(linkPath, followOpts);
        EXPECT_TRUE(symAllowed.has_value()) << (symAllowed ? "" : symAllowed.error().to_string());

        std::filesystem::remove(linkPath, symEc);
#endif
    }

    TEST(Phase61SqliteHardeningOptionsTest, DdlIdentifierValidationRejectsControlCharsAndFkTargetColumns)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        auto conn = connRes.value();

        auto badTableRes = conn->ensure_table_created<SecBadTablenameDto>();
        ASSERT_FALSE(badTableRes.has_value());
        EXPECT_EQ(badTableRes.error().code, Core::DbErrorCode::ConstraintViolation);

        auto badFkRes = conn->ensure_table_created<SecBadFkParentDto>();
        ASSERT_FALSE(badFkRes.has_value());
        EXPECT_EQ(badFkRes.error().code, Core::DbErrorCode::ConstraintViolation);

        auto ctrlLf = DAL::detail::validate_ddl_identifier("col\nname");
        ASSERT_FALSE(ctrlLf.has_value());
        EXPECT_EQ(ctrlLf.error().code, Core::DbErrorCode::ConstraintViolation);

        auto ctrlDel = DAL::detail::validate_ddl_identifier("col\x7f");
        ASSERT_FALSE(ctrlDel.has_value());
        EXPECT_EQ(ctrlDel.error().code, Core::DbErrorCode::ConstraintViolation);
    }

    // =========================================================================
    // Phase 62 (Security S3): Null-Connection Safety, Strict BLOB/TEXT Decodes & Diagnostic Redaction
    // =========================================================================

#if !defined(CODEFIRST_CONTRACTS_ENFORCED)
    TEST(Phase62SecurityDecodeAndNullSafetyTest, GenericRepositoryAndDbSetNullConnectionGuards)
    {
        using PersonRepo =
            DAL::Repositories::GenericRepository<Core::Person, DAL::Schema::PersonDTO, DAL::SQLiteConnection, Core::Person::Key>;
        PersonRepo nullRepo{ std::shared_ptr<DAL::SQLiteConnection>{} };
        const Core::Person sample(Core::PersonId{ 1 }, "Ada", "Lovelace");
        const Core::Person::Key sampleKey{ Core::PersonId{ 1 } };

        EXPECT_TRUE(nullRepo.get_all().empty());
        auto rAll = nullRepo.try_get_all();
        ASSERT_FALSE(rAll.has_value());
        EXPECT_EQ(rAll.error().code, Core::DbErrorCode::ConnectionError);

        EXPECT_FALSE(nullRepo.get_by_id(sampleKey).has_value());
        auto rById = nullRepo.try_get_by_id(sampleKey);
        ASSERT_FALSE(rById.has_value());
        EXPECT_EQ(rById.error().code, Core::DbErrorCode::ConnectionError);

        auto rIns = nullRepo.insert_one(sample);
        ASSERT_FALSE(rIns.has_value());
        EXPECT_EQ(rIns.error().code, Core::DbErrorCode::ConnectionError);

        auto rInsMany = nullRepo.insert_many({ sample });
        ASSERT_FALSE(rInsMany.has_value());
        EXPECT_EQ(rInsMany.error().code, Core::DbErrorCode::ConnectionError);

        auto rUpd = nullRepo.update_one(sample);
        ASSERT_FALSE(rUpd.has_value());
        EXPECT_EQ(rUpd.error().code, Core::DbErrorCode::ConnectionError);

        auto rDel = nullRepo.delete_by_id(sampleKey);
        ASSERT_FALSE(rDel.has_value());
        EXPECT_EQ(rDel.error().code, Core::DbErrorCode::ConnectionError);

        EXPECT_FALSE(nullRepo.exists_by_id(sampleKey));
        EXPECT_EQ(nullRepo.count(), 0u);

        DAL::DbSet<Core::Person> nullSet{ std::shared_ptr<DAL::SQLiteConnection>{} };
        EXPECT_TRUE(nullSet.to_vector().empty());
        EXPECT_FALSE(nullSet.find(1).has_value());
        EXPECT_FALSE(nullSet.contains(1));
        EXPECT_EQ(nullSet.count(), 0u);

        auto sAll = nullSet.try_to_vector();
        ASSERT_FALSE(sAll.has_value());
        EXPECT_EQ(sAll.error().code, Core::DbErrorCode::ConnectionError);

        auto sFind = nullSet.try_find(1);
        ASSERT_FALSE(sFind.has_value());
        EXPECT_EQ(sFind.error().code, Core::DbErrorCode::ConnectionError);

        auto sAdd = nullSet.add(sample);
        ASSERT_FALSE(sAdd.has_value());
        EXPECT_EQ(sAdd.error().code, Core::DbErrorCode::ConnectionError);

        auto sUpd = nullSet.update(sample);
        ASSERT_FALSE(sUpd.has_value());
        EXPECT_EQ(sUpd.error().code, Core::DbErrorCode::ConnectionError);

        auto sRem = nullSet.remove(sampleKey);
        ASSERT_FALSE(sRem.has_value());
        EXPECT_EQ(sRem.error().code, Core::DbErrorCode::ConnectionError);
    }
#endif

    struct SecBlobTextRow
    {
        static constexpr const char* tablename = "SecBlobTextRows";
        sqlgen::PrimaryKey<std::int32_t> id{ 0 };
        std::string text_col;
        std::vector<std::byte> blob_col;
    };

    TEST(Phase62SecurityDecodeAndNullSafetyTest, StrictBlobAndTextDecodingRejectsStorageClassMismatches)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        auto conn = connRes.value();
        ASSERT_TRUE(conn->ensure_table_created<SecBlobTextRow>().has_value());

        DAL::DbSet<SecBlobTextRow> rows(conn);
        const std::vector<std::byte> bytes{ std::byte{ 0xDE }, std::byte{ 0xAD }, std::byte{ 0xBE }, std::byte{ 0xEF } };
        ASSERT_TRUE(rows.add(SecBlobTextRow{ .id = 1, .text_col = "valid_text", .blob_col = bytes }).has_value());
        ASSERT_TRUE(rows.add(SecBlobTextRow{ .id = 2, .text_col = "", .blob_col = {} }).has_value());

        auto ok1 = rows.try_find(1);
        ASSERT_TRUE(ok1.has_value()) << ok1.error().to_string();
        ASSERT_TRUE(ok1->has_value());
        EXPECT_EQ((*ok1)->text_col, "valid_text");
        EXPECT_EQ((*ok1)->blob_col, bytes);

        auto ok2 = rows.try_find(2);
        ASSERT_TRUE(ok2.has_value()) << ok2.error().to_string();
        ASSERT_TRUE(ok2->has_value());
        EXPECT_TRUE((*ok2)->text_col.empty());
        EXPECT_TRUE((*ok2)->blob_col.empty());

        // Raw SQLITE_BLOB stored in a std::string column must be rejected.
        ASSERT_TRUE(
            conn->execute_prepared("INSERT INTO \"SecBlobTextRows\" (\"id\", \"text_col\", \"blob_col\") VALUES (3, X'DEADBEEF', X'01');")
                .has_value());
        auto badText = rows.try_find(3);
        ASSERT_FALSE(badText.has_value());
        EXPECT_EQ(badText.error().code, Core::DbErrorCode::ConstraintViolation);

        // SQLITE_TEXT stored in a std::vector<std::byte> column must be rejected.
        ASSERT_TRUE(
            conn->execute_prepared("INSERT INTO \"SecBlobTextRows\" (\"id\", \"text_col\", \"blob_col\") VALUES (4, 'ok', 'plaintext');")
                .has_value());
        auto badBlobText = rows.try_find(4);
        ASSERT_FALSE(badBlobText.has_value());
        EXPECT_EQ(badBlobText.error().code, Core::DbErrorCode::ConstraintViolation);

        // SQLITE_INTEGER stored in a std::vector<std::byte> column must be rejected.
        ASSERT_TRUE(conn->execute_prepared("INSERT INTO \"SecBlobTextRows\" (\"id\", \"text_col\", \"blob_col\") VALUES (5, 'ok', 12345);")
                        .has_value());
        auto badBlobInt = rows.try_find(5);
        ASSERT_FALSE(badBlobInt.has_value());
        EXPECT_EQ(badBlobInt.error().code, Core::DbErrorCode::ConstraintViolation);
    }

    struct SecRedactRow
    {
        static constexpr const char* tablename = "SecRedactRows";
        sqlgen::PrimaryKey<std::int32_t> id{ 0 };
        std::int32_t num_col = 0;
        double flt_col = 0.0;
        bool flag_col = false;
    };

    TEST(Phase62SecurityDecodeAndNullSafetyTest, DecodeAndKeyRangeErrorsRedactSensitiveRawPayloads)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        auto conn = connRes.value();
        ASSERT_TRUE(conn->ensure_table_created<SecRedactRow>().has_value());

        ASSERT_TRUE(conn->execute_prepared(
                            "INSERT INTO \"SecRedactRows\" (\"id\", \"num_col\", \"flt_col\", \"flag_col\") "
                            "VALUES (1, 'SECRET_TOKEN_XYZ_INT', 1.0, 1);")
                        .has_value());
        ASSERT_TRUE(conn->execute_prepared(
                            "INSERT INTO \"SecRedactRows\" (\"id\", \"num_col\", \"flt_col\", \"flag_col\") "
                            "VALUES (2, 1, 'SECRET_TOKEN_XYZ_FLT', 1);")
                        .has_value());
        ASSERT_TRUE(conn->execute_prepared(
                            "INSERT INTO \"SecRedactRows\" (\"id\", \"num_col\", \"flt_col\", \"flag_col\") "
                            "VALUES (3, 1, 1.0, 'SECRET_TOKEN_XYZ_BOOL');")
                        .has_value());
        ASSERT_TRUE(conn->execute_prepared(
                            "INSERT INTO \"SecRedactRows\" (\"id\", \"num_col\", \"flt_col\", \"flag_col\") "
                            "VALUES (4, 999999999999, 1.0, 1);")
                        .has_value());

        DAL::DbSet<SecRedactRow> rows(conn);

        auto rInt = rows.try_find(1);
        ASSERT_FALSE(rInt.has_value());
        EXPECT_EQ(rInt.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(rInt.error().message.find("SECRET_TOKEN_XYZ"), std::string::npos);

        auto rFlt = rows.try_find(2);
        ASSERT_FALSE(rFlt.has_value());
        EXPECT_EQ(rFlt.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(rFlt.error().message.find("SECRET_TOKEN_XYZ"), std::string::npos);

        auto rBool = rows.try_find(3);
        ASSERT_FALSE(rBool.has_value());
        EXPECT_EQ(rBool.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(rBool.error().message.find("SECRET_TOKEN_XYZ"), std::string::npos);

        auto rOverflow = rows.try_find(4);
        ASSERT_FALSE(rOverflow.has_value());
        EXPECT_EQ(rOverflow.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(rOverflow.error().message.find("999999999999"), std::string::npos);

        auto rKeyRange = rows.try_find(std::int64_t{ 9876543210123LL });
        ASSERT_FALSE(rKeyRange.has_value());
        EXPECT_EQ(rKeyRange.error().code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(rKeyRange.error().message.find("9876543210123"), std::string::npos);
    }

    // =========================================================================
    // Phase U5: Schema SQL Generation, Drift Verification, Migrate & Ops
    // =========================================================================

    struct[[= DAL::Schema::table("U5Accounts")]] U5Account
    {
        [[= DAL::Schema::primary_key{ true }]] std::int32_t id = 0;
        [[= DAL::Schema::index{}]] std::string email;
        std::int32_t balance = 0;
    };

    struct U5AppContext : DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<U5Account> accounts{ this };

        explicit U5AppContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    TEST(PhaseU5MigrationsSchemaAndOpsTest, GenerateSchemaSqlVerifySchemaDriftAndDeclarativeMigrate)
    {
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        U5AppContext db(connRes.value());

        // 1. generate_schema_sql() returns CREATE TABLE + CREATE INDEX without mutating DB
        auto ddlRes = db.generate_schema_sql();
        ASSERT_TRUE(ddlRes.has_value()) << ddlRes.error().to_string();
        ASSERT_GE(ddlRes->size(), 2u);
        EXPECT_NE((*ddlRes)[0].find("CREATE TABLE IF NOT EXISTS \"U5Accounts\""), std::string::npos);
        EXPECT_NE((*ddlRes)[1].find("CREATE INDEX IF NOT EXISTS main.\"idx_U5Accounts_email\""), std::string::npos);

        // 2. verify_schema() before ensure_created reports missing table
        auto driftBefore = db.verify_schema();
        ASSERT_TRUE(driftBefore.has_value()) << driftBefore.error().to_string();
        EXPECT_FALSE(driftBefore->is_clean());
        EXPECT_EQ(driftBefore->missing_tables, (std::vector<std::string>{ "U5Accounts" }));

        // 3. After ensure_created(), verify_schema() is clean
        ASSERT_TRUE(db.ensure_created().has_value());
        auto driftClean = db.verify_schema();
        ASSERT_TRUE(driftClean.has_value()) << driftClean.error().to_string();
        EXPECT_TRUE(driftClean->is_clean());

        // 4. Introduce index + column drift and verify detection
        ASSERT_TRUE(db.execute_raw("DROP INDEX \"idx_U5Accounts_email\";").has_value());
        ASSERT_TRUE(db.execute_raw("ALTER TABLE \"U5Accounts\" ADD COLUMN \"legacy_flag\" INTEGER;").has_value());
        auto driftAfter = db.verify_schema();
        ASSERT_TRUE(driftAfter.has_value()) << driftAfter.error().to_string();
        EXPECT_FALSE(driftAfter->is_clean());
        EXPECT_EQ(driftAfter->missing_indexes, (std::vector<std::string>{ "U5Accounts.idx_U5Accounts_email" }));
        EXPECT_EQ(driftAfter->extra_columns, (std::vector<std::string>{ "U5Accounts.legacy_flag" }));

        // 5. Declarative migrate() runner: validation, apply, idempotency, and rollback on failure
        auto conn2Res = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(conn2Res.has_value());
        U5AppContext db2(conn2Res.value());

        std::vector<DAL::MigrationStep> badSteps;
        badSteps.push_back(
            DAL::MigrationStep{ .version = 2,
                                .name = "v2",
                                .up = []() -> std::expected<void, Core::DbError>
                                {
                                    return {};
                                } });
        badSteps.push_back(
            DAL::MigrationStep{ .version = 2,
                                .name = "dup",
                                .up = []() -> std::expected<void, Core::DbError>
                                {
                                    return {};
                                } });
        EXPECT_FALSE(db2.migrate(badSteps).has_value());

        std::vector<DAL::MigrationStep> steps;
        steps.push_back(
            DAL::MigrationStep{
                .version = 1,
                .name = "seed_initial_account",
                .up = [&]() -> std::expected<void, Core::DbError>
                {
                    return db2.accounts.add(U5Account{ 0, "seed@example.com", 100 });
                },
            });
        steps.push_back(
            DAL::MigrationStep{
                .version = 2,
                .name = "bonus_balance",
                .up = [&]() -> std::expected<void, Core::DbError>
                {
                    auto r = db2.accounts.where_equal<"email">("seed@example.com").update_where<"balance">(250);
                    if (!r)
                    {
                        return std::unexpected<Core::DbError>{ r.error() };
                    }
                    return {};
                },
            });

        auto applied1 = db2.migrate(steps);
        ASSERT_TRUE(applied1.has_value()) << applied1.error().to_string();
        EXPECT_EQ(*applied1, 2u);
        EXPECT_EQ(*db2.try_user_version(), 2);
        EXPECT_EQ(db2.accounts.find(1)->balance, 250);

        // Re-running same steps is idempotent (0 applied)
        auto applied2 = db2.migrate(steps);
        ASSERT_TRUE(applied2.has_value());
        EXPECT_EQ(*applied2, 0u);

        // Step 3 fails -> must roll back its insert and leave user_version == 2
        steps.push_back(
            DAL::MigrationStep{
                .version = 3,
                .name = "failing_step",
                .up = [&]() -> std::expected<void, Core::DbError>
                {
                    (void)db2.accounts.add(U5Account{ 0, "rolledback@example.com", 999 });
                    return std::unexpected<Core::DbError>{ Core::DbError::constraint_violation("boom in v3") };
                },
            });
        auto applied3 = db2.migrate(steps);
        ASSERT_FALSE(applied3.has_value());
        EXPECT_EQ(*db2.try_user_version(), 2);
        EXPECT_EQ(db2.accounts.count(), 1u);
    }

    TEST(PhaseU5MigrationsSchemaAndOpsTest, ConnectFsPathBackupWalCheckpointVacuumIntegrityAndQueryTracing)
    {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto srcPath = std::filesystem::temp_directory_path() / ("codefirst_u5_src_" + stamp + ".db");
        const auto bakPath = std::filesystem::temp_directory_path() / ("codefirst_u5_bak_" + stamp + ".db");
        struct TempCleanup
        {
            std::filesystem::path a;
            std::filesystem::path b;
            ~TempCleanup() noexcept
            {
                std::error_code ec;
                for (const auto& p : { a, b })
                {
                    std::filesystem::remove(p, ec);
                    std::filesystem::remove(p.string() + "-wal", ec);
                    std::filesystem::remove(p.string() + "-shm", ec);
                }
            }
        } cleanup{ srcPath, bakPath };

        std::vector<std::string> tracedSql;
        DAL::SQLiteConnectionOptions opts{};
        opts.wal_mode = true;
        opts.on_query = [&](std::string_view sql, std::chrono::nanoseconds)
        {
            tracedSql.emplace_back(sql);
        };

        auto connRes = DAL::SQLiteConnection::connect(srcPath, opts);
        ASSERT_TRUE(connRes.has_value()) << connRes.error().to_string();
        auto conn = *connRes;
        U5AppContext db(conn);
        ASSERT_TRUE(db.ensure_created().has_value());
        ASSERT_TRUE(db.accounts.add(U5Account{ 0, "SECRET_EMAIL_DO_NOT_TRACE@example.com", 500 }).has_value());

        // Verify query tracer fired on parameterized SQL templates without leaking bound PII values
        EXPECT_FALSE(tracedSql.empty());
        bool sawSelectOrInsert = false;
        for (const auto& s : tracedSql)
        {
            EXPECT_EQ(s.find("SECRET_EMAIL_DO_NOT_TRACE"), std::string::npos);
            if (s.find("U5Accounts") != std::string::npos)
            {
                sawSelectOrInsert = true;
            }
        }
        EXPECT_TRUE(sawSelectOrInsert);

        // Operational utilities: integrity_check, checkpoint_wal, vacuum, backup_to
        auto ic = conn->integrity_check();
        ASSERT_TRUE(ic.has_value()) << ic.error().to_string();

        auto cp = conn->checkpoint_wal(DAL::WalCheckpointMode::Truncate);
        ASSERT_TRUE(cp.has_value()) << cp.error().to_string();

        auto vac = conn->vacuum();
        ASSERT_TRUE(vac.has_value()) << vac.error().to_string();

        // Confirm disable_attach hardening is restored immediately after VACUUM
        EXPECT_FALSE(conn->execute_raw("ATTACH DATABASE ':memory:' AS extra;").has_value());

        auto bakRes = conn->backup_to(bakPath);
        ASSERT_TRUE(bakRes.has_value()) << bakRes.error().to_string();

        // Open backup via std::filesystem::path overload and confirm rows are intact
        auto bakConnRes = DAL::SQLiteConnection::connect(bakPath);
        ASSERT_TRUE(bakConnRes.has_value()) << bakConnRes.error().to_string();
        U5AppContext bakDb(*bakConnRes);
        auto bakAcc = bakDb.accounts.find(1);
        ASSERT_TRUE(bakAcc.has_value());
        EXPECT_EQ(bakAcc->email, "SECRET_EMAIL_DO_NOT_TRACE@example.com");
        EXPECT_EQ(bakAcc->balance, 500);
    }

    // =========================================================================
    // O1: Migration ordering for populated tables vs new tables & secondary indexes
    // =========================================================================
    struct[[= DAL::Schema::table("Players")]][[= DAL::Schema::composite_index("ux_players_email_score", "email, score", true)]] O1PlayerV2
    {
        [[= DAL::Schema::primary_key{}]] int id = 0;
        std::string name;
        [[= DAL::Schema::index{}]] std::string email;
        int score = 0;
    };

    struct[[= DAL::Schema::table("PlayerBadges")]] O1PlayerBadge
    {
        [[= DAL::Schema::primary_key{}]] int id = 0;
        [[= DAL::Schema::index{}]] int player_id = 0;
        std::string badge;
    };

    class O1MigrationContext : public DAL::DbContextBase<DAL::SQLiteConnection>
    {
    public:
        using DAL::DbContextBase<DAL::SQLiteConnection>::DbContextBase;
        Set<O1PlayerV2> players{ this };
        Set<O1PlayerBadge> badges{ this };
    };

    TEST(IntrospectionAndSchemaTest, O1MigratePopulatedTableBeforeCreatingSecondaryIndexes)
    {
        // 1. Populated v1 DB with lowercase "players" table missing v2 indexed columns
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            auto conn = *connRes;

            ASSERT_TRUE(conn->execute_raw("CREATE TABLE \"players\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, \"name\" TEXT NOT NULL);")
                            .has_value());
            ASSERT_TRUE(conn->execute_raw("INSERT INTO \"players\" (\"name\") VALUES ('Alice'), ('Bob');").has_value());
            ASSERT_TRUE(conn->set_user_version(1).has_value());

            O1MigrationContext db(conn);
            int callback_calls = 0;
            auto migRes = db.migrate_to(
                2,
                [&](std::int32_t from_v, std::int32_t to_v) -> std::expected<void, Core::DbError>
                {
                    ++callback_calls;
                    EXPECT_EQ(from_v, 1);
                    EXPECT_EQ(to_v, 2);
                    // Absent table PlayerBadges must already exist and be usable inside migration_fn
                    if (auto r = db.execute_raw("ALTER TABLE \"players\" ADD COLUMN \"email\" TEXT NOT NULL DEFAULT '';"); !r)
                    {
                        return r;
                    }
                    if (auto r = db.execute_raw("ALTER TABLE \"players\" ADD COLUMN \"score\" INTEGER NOT NULL DEFAULT 0;"); !r)
                    {
                        return r;
                    }
                    if (auto r =
                            db.execute_raw("UPDATE \"players\" SET \"email\" = lower(\"name\") || '@example.com', \"score\" = id * 10;");
                        !r)
                    {
                        return r;
                    }
                    return db.execute_raw("INSERT INTO \"PlayerBadges\" (\"player_id\", \"badge\") VALUES (1, 'founder');");
                });
            ASSERT_TRUE(migRes.has_value()) << migRes.error().to_string();
            EXPECT_EQ(callback_calls, 1);
            EXPECT_EQ(db.try_user_version().value_or(-1), 2);

            auto rows = db.players.order_by<"id">().to_vector();
            ASSERT_EQ(rows.size(), 2u);
            EXPECT_EQ(rows[0].email, "alice@example.com");
            EXPECT_EQ(rows[1].email, "bob@example.com");
            EXPECT_EQ(db.badges.count(), 1u);

            // Idempotent rerun skips callback
            auto rerunRes = db.migrate_to(
                2,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    ++callback_calls;
                    return {};
                });
            ASSERT_TRUE(rerunRes.has_value());
            EXPECT_EQ(callback_calls, 1);
        }

        // 2. Same scenario via migrate(steps)
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            auto conn = *connRes;
            ASSERT_TRUE(conn->execute_raw("CREATE TABLE \"players\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, \"name\" TEXT NOT NULL);")
                            .has_value());
            ASSERT_TRUE(conn->execute_raw("INSERT INTO \"players\" (\"name\") VALUES ('Carol');").has_value());
            ASSERT_TRUE(conn->set_user_version(1).has_value());

            O1MigrationContext db(conn);
            std::vector<DAL::MigrationStep> steps;
            steps.push_back(DAL::MigrationStep{ .version = 1, .name = "v1_init", .up = {} });
            steps.push_back(
                DAL::MigrationStep{
                    .version = 2,
                    .name = "v2_add_email_score",
                    .up = [&]() -> std::expected<void, Core::DbError>
                    {
                        if (auto r = db.execute_raw("ALTER TABLE \"players\" ADD COLUMN \"email\" TEXT NOT NULL DEFAULT '';"); !r)
                        {
                            return r;
                        }
                        if (auto r = db.execute_raw("ALTER TABLE \"players\" ADD COLUMN \"score\" INTEGER NOT NULL DEFAULT 0;"); !r)
                        {
                            return r;
                        }
                        return db.execute_raw("UPDATE \"players\" SET \"email\" = 'carol@example.com', \"score\" = 99;");
                    } });
            auto applied = db.migrate(steps);
            ASSERT_TRUE(applied.has_value()) << applied.error().to_string();
            EXPECT_EQ(*applied, 1u);
            EXPECT_EQ(db.try_user_version().value_or(-1), 2);
            auto carol = db.players.find(1);
            ASSERT_TRUE(carol.has_value());
            EXPECT_EQ(carol->email, "carol@example.com");
        }

        // 3. Fresh v0 DB: tables & indexes created before callback
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            O1MigrationContext db(*connRes);
            auto migRes = db.migrate_to(
                1,
                [&](std::int32_t from_v, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    EXPECT_EQ(from_v, 0);
                    return db.players.add(O1PlayerV2{ 0, "Fresh", "fresh@example.com", 42 });
                });
            ASSERT_TRUE(migRes.has_value()) << migRes.error().to_string();
            EXPECT_EQ(db.players.count(), 1u);
            EXPECT_EQ(db.try_user_version().value_or(-1), 1);
        }

        // 4. Failure rollback: callback failure after ALTER TABLE & unique-index failure on duplicate legacy rows
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            auto conn = *connRes;
            ASSERT_TRUE(conn->execute_raw("CREATE TABLE \"Players\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, \"name\" TEXT NOT NULL);")
                            .has_value());
            ASSERT_TRUE(conn->execute_raw("INSERT INTO \"Players\" (\"name\") VALUES ('Dup1'), ('Dup2');").has_value());
            ASSERT_TRUE(conn->set_user_version(1).has_value());

            O1MigrationContext db(conn);

            // 4a: Callback fails after ALTER TABLE
            auto failCb = db.migrate_to(
                2,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    if (auto r = db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"email\" TEXT NOT NULL DEFAULT '';"); !r)
                    {
                        return r;
                    }
                    return std::unexpected<Core::DbError>{ Core::DbError::unknown("simulated migration error") };
                });
            ASSERT_FALSE(failCb.has_value());
            EXPECT_EQ(db.try_user_version().value_or(-1), 1);

            // 4b: Unique composite index creation fails on duplicate (email, score) rows
            auto failIdx = db.migrate_to(
                2,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    if (auto r = db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"email\" TEXT NOT NULL DEFAULT 'same@example.com';");
                        !r)
                    {
                        return r;
                    }
                    return db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"score\" INTEGER NOT NULL DEFAULT 7;");
                });
            ASSERT_FALSE(failIdx.has_value());
            EXPECT_EQ(db.try_user_version().value_or(-1), 1);

            // 4c: Corrected migration succeeds cleanly
            auto okMig = db.migrate_to(
                2,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    if (auto r = db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"email\" TEXT NOT NULL DEFAULT '';"); !r)
                    {
                        return r;
                    }
                    if (auto r = db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"score\" INTEGER NOT NULL DEFAULT 0;"); !r)
                    {
                        return r;
                    }
                    return db.execute_raw("UPDATE \"Players\" SET \"email\" = lower(\"name\") || '@example.com', \"score\" = id;");
                });
            ASSERT_TRUE(okMig.has_value()) << okMig.error().to_string();
            EXPECT_EQ(db.try_user_version().value_or(-1), 2);
            EXPECT_EQ(db.players.count(), 2u);
        }

        // 5. Caller-owned transaction: nested migration uses savepoint
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            auto conn = *connRes;
            ASSERT_TRUE(conn->execute_raw("CREATE TABLE \"OuterMarker\" (\"id\" INTEGER PRIMARY KEY);").has_value());
            ASSERT_TRUE(conn->execute_raw("CREATE TABLE \"Players\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, \"name\" TEXT NOT NULL);")
                            .has_value());
            ASSERT_TRUE(conn->set_user_version(1).has_value());

            O1MigrationContext db(conn);
            ASSERT_TRUE(db.begin_transaction().has_value());
            ASSERT_TRUE(db.execute_raw("INSERT INTO \"OuterMarker\" (\"id\") VALUES (1);").has_value());

            // Failing nested migration unwinds only its savepoint, preserving OuterMarker
            auto nestedFail = db.migrate_to(
                2,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    return std::unexpected<Core::DbError>{ Core::DbError::unknown("nested fail") };
                });
            ASSERT_FALSE(nestedFail.has_value());
            EXPECT_EQ(db.try_user_version().value_or(-1), 1);
            auto markerRes = db.query_rows("SELECT id FROM \"OuterMarker\";");
            ASSERT_TRUE(markerRes.has_value());
            EXPECT_EQ(markerRes->rows.size(), 1u);

            // Succeeding nested migration followed by outer rollback undoes everything
            auto nestedOk = db.migrate_to(
                2,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    if (auto r = db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"email\" TEXT NOT NULL DEFAULT '';"); !r)
                    {
                        return r;
                    }
                    return db.execute_raw("ALTER TABLE \"Players\" ADD COLUMN \"score\" INTEGER NOT NULL DEFAULT 0;");
                });
            ASSERT_TRUE(nestedOk.has_value()) << nestedOk.error().to_string();
            EXPECT_EQ(db.try_user_version().value_or(-1), 2);

            ASSERT_TRUE(db.rollback().has_value());
            EXPECT_EQ(db.try_user_version().value_or(-1), 1);
        }
    }

    // =========================================================================
    // O8: verify_schema() reports live index uniqueness drift
    // =========================================================================
    TEST(IntrospectionAndSchemaTest, O8VerifySchemaDetectsIndexUniquenessDrift)
    {
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        O1MigrationContext db(*connRes);
        ASSERT_TRUE(db.ensure_created().has_value());

        auto clean1 = db.verify_schema();
        ASSERT_TRUE(clean1.has_value());
        EXPECT_TRUE(clean1->is_clean());
        EXPECT_TRUE(clean1->changed_indexes.empty());

        // Replace unique composite index with non-unique, and non-unique single-column index with unique
        ASSERT_TRUE(db.execute_raw("DROP INDEX \"ux_players_email_score\";").has_value());
        ASSERT_TRUE(db.execute_raw("CREATE INDEX \"ux_players_email_score\" ON \"Players\" (\"email\", \"score\");").has_value());

        ASSERT_TRUE(db.execute_raw("DROP INDEX \"idx_Players_email\";").has_value());
        ASSERT_TRUE(db.execute_raw("CREATE UNIQUE INDEX \"idx_Players_email\" ON \"Players\" (\"email\");").has_value());

        auto drifted = db.verify_schema();
        ASSERT_TRUE(drifted.has_value());
        EXPECT_FALSE(drifted->is_clean());
        EXPECT_TRUE(drifted->missing_indexes.empty());
        ASSERT_EQ(drifted->changed_indexes.size(), 2u);

        bool sawComposite = false;
        bool sawSingle = false;
        for (const auto& d : drifted->changed_indexes)
        {
            if (d.index == "ux_players_email_score")
            {
                sawComposite = true;
                EXPECT_EQ(d.table, "Players");
                EXPECT_TRUE(d.expected_unique);
                EXPECT_FALSE(d.actual_unique);
            }
            else if (d.index == "idx_Players_email")
            {
                sawSingle = true;
                EXPECT_EQ(d.table, "Players");
                EXPECT_FALSE(d.expected_unique);
                EXPECT_TRUE(d.actual_unique);
            }
        }
        EXPECT_TRUE(sawComposite);
        EXPECT_TRUE(sawSingle);

        // Dropping an index reports it in missing_indexes only (not changed_indexes)
        ASSERT_TRUE(db.execute_raw("DROP INDEX \"ux_players_email_score\";").has_value());
        auto dropped = db.verify_schema();
        ASSERT_TRUE(dropped.has_value());
        EXPECT_FALSE(dropped->is_clean());
        EXPECT_EQ(dropped->missing_indexes.size(), 1u);
        EXPECT_EQ(dropped->changed_indexes.size(), 1u);

        // Restoring expected indexes makes verify_schema() clean again
        ASSERT_TRUE(db.execute_raw("DROP INDEX \"idx_Players_email\";").has_value());
        ASSERT_TRUE(db.ensure_created().has_value());
        auto clean2 = db.verify_schema();
        ASSERT_TRUE(clean2.has_value());
        EXPECT_TRUE(clean2->is_clean());
    }

    TEST(IntrospectionAndSchemaTest, MigrateToRejectsDeferredModePendingQueueReentrancyAndSilentRollback)
    {
        // 1. defer_changes(true) on empty queue is rejected
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            O1MigrationContext db(*connRes);
            db.defer_changes(true);

            int cbCalls = 0;
            auto res = db.migrate_to(
                1,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    ++cbCalls;
                    return {};
                });
            ASSERT_FALSE(res.has_value());
            EXPECT_EQ(res.error().code, Core::DbErrorCode::ConstraintViolation);
            EXPECT_EQ(cbCalls, 0);
            EXPECT_EQ(db.try_user_version().value_or(-1), 0);
        }

        // 2. Pending queued insert is rejected and remains saveable afterwards
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            O1MigrationContext db(*connRes);
            ASSERT_TRUE(db.ensure_created().has_value());
            db.defer_changes(true);
            ASSERT_TRUE(db.players.add(O1PlayerV2{ 0, "Queued", "queued@example.com", 10 }).has_value());
            db.defer_changes(false);
            EXPECT_EQ(db.pending_changes_count(), 1u);

            auto res = db.migrate_to(
                1,
                [](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    return {};
                });
            ASSERT_FALSE(res.has_value());
            EXPECT_EQ(res.error().code, Core::DbErrorCode::ConstraintViolation);
            EXPECT_EQ(db.pending_changes_count(), 1u);
            EXPECT_EQ(db.try_user_version().value_or(-1), 0);

            ASSERT_TRUE(db.save_changes().has_value());
            EXPECT_EQ(db.players.count(), 1u);
        }

        // 3. Re-entrant migrate_to() / migrate() inside callback is rejected
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            O1MigrationContext db(*connRes);

            std::expected<void, Core::DbError> innerRes{};
            auto outerRes = db.migrate_to(
                1,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    innerRes = db.migrate_to(
                        2,
                        [](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                        {
                            return {};
                        });
                    return {};
                });
            ASSERT_TRUE(outerRes.has_value()) << outerRes.error().to_string();
            ASSERT_FALSE(innerRes.has_value());
            EXPECT_EQ(innerRes.error().code, Core::DbErrorCode::ConstraintViolation);
            EXPECT_EQ(db.try_user_version().value_or(-1), 1);
        }

        // 4. Callback triggers INSERT OR ROLLBACK and ignores error -> migrate_to() fails without advancing user_version
        {
            auto connRes = DAL::SQLiteConnection::open_in_memory();
            ASSERT_TRUE(connRes.has_value());
            auto conn = *connRes;
            ASSERT_TRUE(conn->execute_raw("CREATE TABLE \"UniqueRoll\" (\"id\" INTEGER PRIMARY KEY);").has_value());
            ASSERT_TRUE(conn->execute_raw("INSERT INTO \"UniqueRoll\" (\"id\") VALUES (1);").has_value());

            O1MigrationContext db(conn);
            auto res = db.migrate_to(
                1,
                [&](std::int32_t, std::int32_t) -> std::expected<void, Core::DbError>
                {
                    // Trigger an engine-level ROLLBACK and intentionally ignore the error
                    (void)db.execute_raw("INSERT OR ROLLBACK INTO \"UniqueRoll\" (\"id\") VALUES (1);");
                    return {};
                });
            ASSERT_FALSE(res.has_value());
            EXPECT_EQ(res.error().code, Core::DbErrorCode::ConnectionError);
            EXPECT_EQ(db.try_user_version().value_or(-1), 0);
        }
    }

    TEST(IntrospectionAndSchemaTest, IndexDdlAndIntrospectionTargetMainDespiteTempTableShadowing)
    {
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        auto conn = *connRes;

        // Create a TEMP table with the same name as U5Accounts and a different schema/index
        ASSERT_TRUE(conn->execute_raw("CREATE TEMP TABLE \"U5Accounts\" (\"id\" INTEGER PRIMARY KEY, \"temp_col\" TEXT);").has_value());
        ASSERT_TRUE(conn->execute_raw("CREATE INDEX temp.\"idx_temp_only\" ON \"U5Accounts\" (\"temp_col\");").has_value());

        U5AppContext db(conn);
        ASSERT_TRUE(db.ensure_created().has_value());

        // list_indexes() must inspect main.U5Accounts, NOT temp.U5Accounts
        auto idxsRes = conn->list_indexes("U5Accounts");
        ASSERT_TRUE(idxsRes.has_value()) << idxsRes.error().to_string();

        bool sawMainIdx = false;
        bool sawTempIdx = false;
        for (const auto& idx : *idxsRes)
        {
            if (idx.name == "idx_U5Accounts_email")
            {
                sawMainIdx = true;
            }
            if (idx.name == "idx_temp_only")
            {
                sawTempIdx = true;
            }
        }
        EXPECT_TRUE(sawMainIdx);
        EXPECT_FALSE(sawTempIdx);

        auto masterRows = conn->query_rows(
            "SELECT name FROM main.sqlite_master WHERE type = 'index' AND tbl_name = 'U5Accounts' AND name = 'idx_U5Accounts_email';");
        ASSERT_TRUE(masterRows.has_value()) << masterRows.error().to_string();
        EXPECT_EQ(masterRows->rows.size(), 1u);
    }
} // namespace
