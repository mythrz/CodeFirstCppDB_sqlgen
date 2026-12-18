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
    class SqlgenExampleTest : public ::testing::Test
    {
    protected:
        std::shared_ptr<TestDatabaseConnection> conn;

        void SetUp() override
        {
            conn = std::make_shared<TestDatabaseConnection>();
            conn->insert(DAL::Schema::PersonDTO{ .id = 1, .first_name = "test1", .last_name = "test11" });
            conn->insert(DAL::Schema::PersonDTO{ .id = 2, .first_name = "test2", .last_name = "test22" });

            conn->insert(DAL::Schema::SomethingDTO{ .id = 1, .name = "Item1", .category = "Cat1", .description = "Desc1" });
            conn->insert(DAL::Schema::SomethingDTO{ .id = 2, .name = "Item2", .category = "Cat2", .description = "Desc2" });

            conn->insert(DAL::Schema::Person_SomethingDTO{ .person_id = 1, .something_id = 1, .association_type = "Owner" });
            conn->insert(DAL::Schema::Person_SomethingDTO{ .person_id = 2, .something_id = 2, .association_type = "User" });
        }
    };

    TEST_F(SqlgenExampleTest, GenericRepositoryGetAll)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        const auto people = repo.get_all();

        ASSERT_EQ(people.size(), 2);
        ASSERT_EQ(people[0].getId().get(), 1);
        ASSERT_EQ(people[0].getFirstName(), "test1");
        ASSERT_EQ(people[0].getLastName(), "test11");
        ASSERT_EQ(people[1].getId().get(), 2);
        ASSERT_EQ(people[1].getFirstName(), "test2");
        ASSERT_EQ(people[1].getLastName(), "test22");
    }

    TEST_F(SqlgenExampleTest, CustomRepositoryFindById)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        const auto person = repo.get_by_id(1);

        ASSERT_TRUE(person.has_value());
        ASSERT_EQ(person->getId().get(), 1);
        ASSERT_EQ(person->getFirstName(), "test1");
        ASSERT_EQ(person->getLastName(), "test11");
    }

    TEST_F(SqlgenExampleTest, CustomRepositoryFindByLastName)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        const auto people = repo.find_by_last_name("test22");

        ASSERT_EQ(people.size(), 1);
        ASSERT_EQ(people[0].getId().get(), 2);
        ASSERT_EQ(people[0].getFirstName(), "test2");
        ASSERT_EQ(people[0].getLastName(), "test22");
    }

    TEST_F(SqlgenExampleTest, InsertOne_ShouldPersistPerson)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        Core::Person p(Core::PersonId{ 3 }, "test3", "test33");

        auto result = repo.insert_one(p);
        ASSERT_TRUE(result.has_value()) << result.error().to_string();

        const auto found = repo.get_by_id(3);
        ASSERT_TRUE(found.has_value()) << "Inserted row was not found";

        ASSERT_EQ(found->getId().get(), 3);
        ASSERT_EQ(found->getFirstName(), "test3");
        ASSERT_EQ(found->getLastName(), "test33");
    }

    TEST_F(SqlgenExampleTest, InsertMany_ShouldPersistMultiplePersons)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        std::vector<Core::Person> newPeople{ Core::Person(Core::PersonId{ 10 }, "batch1", "last1"),
                                             Core::Person(Core::PersonId{ 11 }, "batch2", "last2") };

        auto result = repo.insert_many(newPeople);
        ASSERT_TRUE(result.has_value()) << result.error().to_string();

        ASSERT_EQ(repo.count(), 4);
        ASSERT_TRUE(repo.exists_by_id(10));
        ASSERT_TRUE(repo.exists_by_id(11));
    }

    TEST_F(SqlgenExampleTest, UpdateOne_ShouldUpdateExistingPerson)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        Core::Person updatedPerson(Core::PersonId{ 1 }, "test1_updated", "test11_updated");
        auto result = repo.update_one(updatedPerson);
        ASSERT_TRUE(result.has_value()) << result.error().to_string();

        const auto found = repo.get_by_id(1);
        ASSERT_TRUE(found.has_value());
        ASSERT_EQ(found->getFirstName(), "test1_updated");
        ASSERT_EQ(found->getLastName(), "test11_updated");
    }

    TEST_F(SqlgenExampleTest, InsertThenDelete_PersistPersonToThenDelete)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        Core::Person p(Core::PersonId{ 4 }, "test4", "test44");

        auto result = repo.insert_one(p);
        ASSERT_TRUE(result.has_value()) << result.error().to_string();

        auto before = repo.get_by_id(4);
        ASSERT_TRUE(before.has_value());
        ASSERT_EQ(before->getId().get(), 4);
        ASSERT_EQ(before->getFirstName(), "test4");

        auto delete_result = repo.delete_by_id(4);
        ASSERT_TRUE(delete_result.has_value()) << delete_result.error().to_string();

        auto after = repo.get_by_id(4);
        ASSERT_FALSE(after.has_value());
        ASSERT_FALSE(repo.exists_by_id(4));
    }

    TEST_F(SqlgenExampleTest, UpdateOne_ShouldReturnError_WhenItemNotFound)
    {
        DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection> repo(conn);

        // Attempt to update an item that doesn't exist
        Core::Person nonExistentPerson(Core::PersonId{ 999 }, "Ghost", "Protocol");
        auto result = repo.update_one(nonExistentPerson);

        ASSERT_FALSE(result.has_value()) << "Expected update_one to fail";

        // Ensure the error type is correctly classified via DbError::map_from_message
        Core::DbError err = result.error();
        EXPECT_EQ(err.code, Core::DbErrorCode::NotFound);
        EXPECT_EQ(err.message, "Update failed: item not found");
    }

    TEST_F(SqlgenExampleTest, DependencyInjection_InterfacePolymorphism)
    {
        // Test Dependency Injection via Core::IPersonRepository interface pointer
        std::unique_ptr<Core::IPersonRepository> repo = std::make_unique<DAL::Repositories::SQLitePersonRepo<TestDatabaseConnection>>(conn);

        // Verify polymorphic access through Core interface
        const auto people = repo->get_all();
        ASSERT_EQ(people.size(), 2);

        const auto byLastName = repo->find_by_last_name("test11");
        ASSERT_EQ(byLastName.size(), 1);
        ASSERT_EQ(byLastName[0].getFirstName(), "test1");

        Core::Person p(Core::PersonId{ 5 }, "DI_User", "DI_LastName");
        auto result = repo->insert_one(p);
        ASSERT_TRUE(result.has_value()) << result.error().to_string();
        ASSERT_TRUE(repo->exists_by_id(5));
    }

    TEST_F(SqlgenExampleTest, SomethingRepository_GenericRepoOperations)
    {
        DAL::Repositories::SQLiteSomethingRepo<TestDatabaseConnection> somethingRepo(conn);

        const auto items = somethingRepo.get_all();
        ASSERT_EQ(items.size(), 2);
        ASSERT_EQ(items[0].getName(), "Item1");
        ASSERT_EQ(items[0].getCategory(), "Cat1");
        ASSERT_EQ(items[0].getDescription().value_or(""), "Desc1");

        Core::Something newItem(Core::SomethingId{ 3 }, "Item3", "Cat3", "Desc3");
        auto result = somethingRepo.insert_one(newItem);
        ASSERT_TRUE(result.has_value()) << result.error().to_string();
        ASSERT_EQ(somethingRepo.count(), 3);
    }

    // MapperTraits direct tests. These exercise to_domain and to_dto independently of the repository layer, verifying every field for each
    // entity/DTO pair. Person PersonDTO
    TEST(MapperTraitsTest, PersonDTO_to_domain_MapsAllFields)
    {
        DAL::Schema::PersonDTO dto{ .id = 42, .first_name = "Alice", .last_name = "Smith" };

        const Core::Person person = DAL::Mappers::MapperTraits<Core::Person, DAL::Schema::PersonDTO>::to_domain(dto);

        EXPECT_EQ(person.getId().get(), 42);
        EXPECT_EQ(person.getFirstName(), "Alice");
        EXPECT_EQ(person.getLastName(), "Smith");
    }

    TEST(MapperTraitsTest, Person_to_dto_MapsAllFields)
    {
        Core::Person person(Core::PersonId{ 7 }, "Bob", "Jones");

        const DAL::Schema::PersonDTO dto = DAL::Mappers::MapperTraits<Core::Person, DAL::Schema::PersonDTO>::to_dto(person);

        EXPECT_EQ(dto.id.value(), 7);
        EXPECT_EQ(dto.first_name, "Bob");
        EXPECT_EQ(dto.last_name, "Jones");
    }

    TEST(MapperTraitsTest, Person_RoundTrip_DomainToDtoToDomain)
    {
        Core::Person original(Core::PersonId{ 99 }, "Charlie", "Brown");

        const auto dto = DAL::Mappers::MapperTraits<Core::Person, DAL::Schema::PersonDTO>::to_dto(original);
        const auto back = DAL::Mappers::MapperTraits<Core::Person, DAL::Schema::PersonDTO>::to_domain(dto);

        EXPECT_EQ(back.getId().get(), original.getId().get());
        EXPECT_EQ(back.getFirstName(), original.getFirstName());
        EXPECT_EQ(back.getLastName(), original.getLastName());
    }

    TEST(MapperTraitsTest, Person_RoundTrip_DtoToDomainToDto)
    {
        DAL::Schema::PersonDTO original{ .id = 5, .first_name = "Diana", .last_name = "Prince" };

        const auto domain = DAL::Mappers::MapperTraits<Core::Person, DAL::Schema::PersonDTO>::to_domain(original);
        const auto back = DAL::Mappers::MapperTraits<Core::Person, DAL::Schema::PersonDTO>::to_dto(domain);

        EXPECT_EQ(back.id.value(), original.id.value());
        EXPECT_EQ(back.first_name, original.first_name);
        EXPECT_EQ(back.last_name, original.last_name);
    }

    // Something SomethingDTO
    TEST(MapperTraitsTest, SomethingDTO_to_domain_MapsAllFields_WithDescription)
    {
        DAL::Schema::SomethingDTO dto{ .id = 10, .name = "Widget", .category = "Tools", .description = "A useful widget" };

        const Core::Something item = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_domain(dto);

        EXPECT_EQ(item.getId().get(), 10);
        EXPECT_EQ(item.getName(), "Widget");
        EXPECT_EQ(item.getCategory(), "Tools");
        ASSERT_TRUE(item.getDescription().has_value());
        EXPECT_EQ(item.getDescription().value(), "A useful widget");
    }

    TEST(MapperTraitsTest, SomethingDTO_to_domain_MapsAllFields_NulloptDescription)
    {
        DAL::Schema::SomethingDTO dto{ .id = 11, .name = "Gadget", .category = "Electronics", .description = std::nullopt };

        const Core::Something item = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_domain(dto);

        EXPECT_EQ(item.getId().get(), 11);
        EXPECT_EQ(item.getName(), "Gadget");
        EXPECT_EQ(item.getCategory(), "Electronics");
        EXPECT_FALSE(item.getDescription().has_value());
    }

    TEST(MapperTraitsTest, Something_to_dto_MapsAllFields)
    {
        Core::Something item(Core::SomethingId{ 20 }, "Thingamajig", "Misc", "Some description");

        const DAL::Schema::SomethingDTO dto = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_dto(item);

        EXPECT_EQ(dto.id.value(), 20);
        EXPECT_EQ(dto.name, "Thingamajig");
        EXPECT_EQ(dto.category, "Misc");
        ASSERT_TRUE(dto.description.has_value());
        EXPECT_EQ(dto.description.value(), "Some description");
    }

    TEST(MapperTraitsTest, Something_RoundTrip_DomainToDtoToDomain)
    {
        Core::Something original(Core::SomethingId{ 55 }, "Doohickey", "Widgets", "Round-trip desc");

        const auto dto = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_dto(original);
        const auto back = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_domain(dto);

        EXPECT_EQ(back.getId().get(), original.getId().get());
        EXPECT_EQ(back.getName(), original.getName());
        EXPECT_EQ(back.getCategory(), original.getCategory());
        EXPECT_EQ(back.getDescription().value_or(""), original.getDescription().value_or(""));
    }

    TEST(MapperTraitsTest, Something_RoundTrip_NulloptDescription_PreservedThroughDto)
    {
        Core::Something original(Core::SomethingId{ 56 }, "Whatchamacallit", "Unknown", std::nullopt);

        const auto dto = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_dto(original);
        const auto back = DAL::Mappers::MapperTraits<Core::Something, DAL::Schema::SomethingDTO>::to_domain(dto);

        EXPECT_FALSE(back.getDescription().has_value());
    }

    // Person_SomethingPerson_SomethingDTO
    TEST(MapperTraitsTest, Person_SomethingDTO_to_domain_MapsAllFields)
    {
        DAL::Schema::Person_SomethingDTO dto{ .person_id = 1, .something_id = 2, .association_type = "Owner" };

        const Core::Person_Something ps =
            DAL::Mappers::MapperTraits<Core::Person_Something, DAL::Schema::Person_SomethingDTO>::to_domain(dto);

        EXPECT_EQ(ps.getPersonId().get(), 1);
        EXPECT_EQ(ps.getSomethingId().get(), 2);
        EXPECT_EQ(ps.getAssociationType(), "Owner");
    }

    TEST(MapperTraitsTest, Person_Something_to_dto_MapsAllFields)
    {
        Core::Person_Something ps(Core::PersonId{ 3 }, Core::SomethingId{ 4 }, "Viewer");

        const DAL::Schema::Person_SomethingDTO dto =
            DAL::Mappers::MapperTraits<Core::Person_Something, DAL::Schema::Person_SomethingDTO>::to_dto(ps);

        EXPECT_EQ(dto.person_id.value(), 3);
        EXPECT_EQ(dto.something_id.value(), 4);
        EXPECT_EQ(dto.association_type, "Viewer");
    }

    TEST(MapperTraitsTest, Person_Something_RoundTrip_DomainToDtoToDomain)
    {
        Core::Person_Something original(Core::PersonId{ 7 }, Core::SomethingId{ 8 }, "Editor");

        const auto dto = DAL::Mappers::MapperTraits<Core::Person_Something, DAL::Schema::Person_SomethingDTO>::to_dto(original);
        const auto back = DAL::Mappers::MapperTraits<Core::Person_Something, DAL::Schema::Person_SomethingDTO>::to_domain(dto);

        EXPECT_EQ(back.getPersonId().get(), original.getPersonId().get());
        EXPECT_EQ(back.getSomethingId().get(), original.getSomethingId().get());
        EXPECT_EQ(back.getAssociationType(), original.getAssociationType());
    }

    // Composite key and junction table operations
    TEST_F(SqlgenExampleTest, Person_SomethingRepository_CompositeKeyOperations)
    {
        DAL::Repositories::SQLitePerson_SomethingRepo<TestDatabaseConnection> psRepo(conn);

        // Fetch all junction rows
        const auto allLinks = psRepo.get_all();
        ASSERT_EQ(allLinks.size(), 2);

        // Composite key lookup
        const auto link = psRepo.get_by_composite_id(Core::PersonId{ 1 }, Core::SomethingId{ 1 });
        ASSERT_TRUE(link.has_value());
        EXPECT_EQ(link->getPersonId().get(), 1);
        EXPECT_EQ(link->getSomethingId().get(), 1);
        EXPECT_EQ(link->getAssociationType(), "Owner");

        // Filter by person
        const auto byPerson = psRepo.find_by_person_id(Core::PersonId{ 1 });
        ASSERT_EQ(byPerson.size(), 1);
        EXPECT_EQ(byPerson[0].getAssociationType(), "Owner");

        // Filter by something
        const auto bySomething = psRepo.find_by_something_id(Core::SomethingId{ 2 });
        ASSERT_EQ(bySomething.size(), 1);
        EXPECT_EQ(bySomething[0].getAssociationType(), "User");

        // Existence check
        EXPECT_TRUE(psRepo.exists_by_composite_id(Core::PersonId{ 2 }, Core::SomethingId{ 2 }));
        EXPECT_FALSE(psRepo.exists_by_composite_id(Core::PersonId{ 99 }, Core::SomethingId{ 99 }));

        // Delete by composite ID
        auto delRes = psRepo.delete_by_composite_id(Core::PersonId{ 1 }, Core::SomethingId{ 1 });
        EXPECT_TRUE(delRes.has_value());
        EXPECT_FALSE(psRepo.exists_by_composite_id(Core::PersonId{ 1 }, Core::SomethingId{ 1 }));
        EXPECT_EQ(psRepo.count(), 1);
    }

    // DbSet and DbContext plug-and-play tests
    class MockDbContext : public DAL::DbContextBase<TestDatabaseConnection>
    {
    public:
        DAL::DbSet<Core::Person, DAL::Schema::PersonDTO, TestDatabaseConnection> people;
        DAL::DbSet<Core::Something, DAL::Schema::SomethingDTO, TestDatabaseConnection> somethings;

        explicit MockDbContext(std::shared_ptr<TestDatabaseConnection> conn)
            : DAL::DbContextBase<TestDatabaseConnection>(conn)
            , people(conn)
            , somethings(conn)
        {
        }
    };

    TEST_F(SqlgenExampleTest, DbSet_And_DbContext_PlugAndPlayOperations)
    {
        MockDbContext db(conn);
        EXPECT_TRUE(db.is_connected());

        // Find by ID via DbSet
        const auto person = db.people.find(1);
        ASSERT_TRUE(person.has_value());
        EXPECT_EQ(person->getFirstName(), "test1");

        // Insert new entity via DbSet::add
        Core::Person newPerson(Core::PersonId{ 50 }, "Plug", "Play");
        auto addRes = db.people.add(newPerson);
        ASSERT_TRUE(addRes.has_value()) << addRes.error().to_string();
        EXPECT_TRUE(db.people.contains(50));
        EXPECT_EQ(db.people.count(), 3);

        // LINQ-style in-memory filtering via DbSet::where
        auto playPeople = db.people.where(
            [](const Core::Person& p)
            {
                return p.getLastName() == "Play";
            });
        ASSERT_EQ(playPeople.size(), 1);
        EXPECT_EQ(playPeople[0].getFirstName(), "Plug");

        // First or default
        auto foundFirst = db.people.first_or_default(
            [](const Core::Person& p)
            {
                return p.getId().get() == 50;
            });
        ASSERT_TRUE(foundFirst.has_value());
        EXPECT_EQ(foundFirst->getLastName(), "Play");

        // Remove via DbSet::remove
        auto removeRes = db.people.remove(50);
        EXPECT_TRUE(removeRes.has_value());
        EXPECT_FALSE(db.people.contains(50));
        EXPECT_EQ(db.people.count(), 2);

        // Save changes
        auto saveRes = db.save_changes();
        EXPECT_TRUE(saveRes.has_value());
    }

    // DbError structured error classification tests
    TEST(DbErrorDiagnosticsTest, FactoryAndMappingTests)
    {
        auto notFound = Core::DbError::not_found("Custom not found");
        EXPECT_EQ(notFound.code, Core::DbErrorCode::NotFound);
        EXPECT_EQ(notFound.code_name(), "NotFound");

        auto dup = Core::DbError::duplicate_key("Primary key collision");
        EXPECT_EQ(dup.code, Core::DbErrorCode::DuplicateKey);
        EXPECT_EQ(dup.code_name(), "DuplicateKey");

        auto fk = Core::DbError::constraint_violation("FK missing");
        EXPECT_EQ(fk.code, Core::DbErrorCode::ConstraintViolation);
        EXPECT_EQ(fk.code_name(), "ConstraintViolation");

        // Automated message parsing
        auto parsedUnique = Core::DbError::map_from_message("UNIQUE constraint failed: Person.id");
        EXPECT_EQ(parsedUnique.code, Core::DbErrorCode::DuplicateKey);

        auto parsedFk = Core::DbError::map_from_message("FOREIGN KEY constraint failed on Person_Something");
        EXPECT_EQ(parsedFk.code, Core::DbErrorCode::ConstraintViolation);

        auto parsedNotFound = Core::DbError::map_from_message("Entity not found in collection");
        EXPECT_EQ(parsedNotFound.code, Core::DbErrorCode::NotFound);

        auto parsedBusy = Core::DbError::map_from_message("database connection is busy");
        EXPECT_EQ(parsedBusy.code, Core::DbErrorCode::ConnectionError);

        auto parsedUnknown = Core::DbError::map_from_message("Syntax error near SELECT");
        EXPECT_EQ(parsedUnknown.code, Core::DbErrorCode::Unknown);
    }

    // Task 2.1: Compile-time SingleKey and CompositeKey tests
    TEST(CompileTimeKeysTest, SingleKey_PropertiesAndOperations)
    {
        // 1. Compile-time concepts and traits
        static_assert(Core::SingleKeyType<Core::SingleKey<Core::PersonId>>);
        static_assert(Core::Key<Core::SingleKey<Core::PersonId>>);
        static_assert(!Core::CompositeKeyType<Core::SingleKey<Core::PersonId>>);
        static_assert(Core::SingleKey<Core::PersonId>::arity == 1);
        static_assert(!Core::SingleKey<Core::PersonId>::is_composite);

        // 2. Construction and value access
        Core::SingleKey<Core::PersonId> key(Core::PersonId{ 42 });
        EXPECT_EQ(key.value.get(), 42);
        EXPECT_EQ(key.get().get(), 42);

        // Implicit conversion to underlying key type
        Core::PersonId rawId = key;
        EXPECT_EQ(rawId.get(), 42);

        // 3. Helper factory deduction
        auto deducedKey = Core::make_single_key(Core::SomethingId{ 100 });
        static_assert(std::is_same_v<decltype(deducedKey), Core::SingleKey<Core::SomethingId>>);
        EXPECT_EQ(deducedKey.get().get(), 100);

        // 4. Comparison
        Core::SingleKey<int> k1(5);
        Core::SingleKey<int> k2(5);
        Core::SingleKey<int> k3(10);
        EXPECT_EQ(k1, k2);
        EXPECT_LT(k1, k3);

        // 5. Entity integration
        Core::Person person(Core::PersonId{ 7 }, "Ada", "Lovelace");
        auto personKey = person.getKey();
        static_assert(std::is_same_v<decltype(personKey), Core::Person::Key>);
        EXPECT_EQ(personKey.get().get(), 7);

        // 6. std::formatter support
        std::string formatted = std::format("{}", k1);
        EXPECT_EQ(formatted, "SingleKey(5)");
    }

    TEST(CompileTimeKeysTest, CompositeKey_PropertiesAndOperations)
    {
        // 1. Compile-time concepts and traits
        using TwoPartKey = Core::CompositeKey<Core::PersonId, Core::SomethingId>;
        static_assert(Core::CompositeKeyType<TwoPartKey>);
        static_assert(Core::Key<TwoPartKey>);
        static_assert(!Core::SingleKeyType<TwoPartKey>);
        static_assert(TwoPartKey::arity == 2);
        static_assert(TwoPartKey::is_composite);

        // 2. Construction
        TwoPartKey key(Core::PersonId{ 1 }, Core::SomethingId{ 99 });
        EXPECT_EQ(key.get<0>().get(), 1);
        EXPECT_EQ(key.get<1>().get(), 99);

        // Type-based element access
        EXPECT_EQ(key.get<Core::PersonId>().get(), 1);
        EXPECT_EQ(key.get<Core::SomethingId>().get(), 99);

        // 3. Structured binding support
        auto [pid, sid] = key;
        EXPECT_EQ(pid.get(), 1);
        EXPECT_EQ(sid.get(), 99);

        // 4. Factory helper and 3-column composite key
        auto tripleKey = Core::make_composite_key(std::string("tenant_A"), 42, true);
        static_assert(decltype(tripleKey)::arity == 3);
        static_assert(decltype(tripleKey)::is_composite);
        auto [tenant, idVal, flag] = tripleKey;
        EXPECT_EQ(tenant, "tenant_A");
        EXPECT_EQ(idVal, 42);
        EXPECT_TRUE(flag);

        // 5. Comparison
        TwoPartKey otherKey(Core::PersonId{ 1 }, Core::SomethingId{ 99 });
        TwoPartKey diffKey(Core::PersonId{ 1 }, Core::SomethingId{ 100 });
        EXPECT_EQ(key, otherKey);
        EXPECT_LT(key, diffKey);

        // 6. Entity integration (Person_Something junction entity)
        Core::Person_Something link(Core::PersonId{ 3 }, Core::SomethingId{ 4 }, "Admin");
        auto linkKey = link.getKey();
        static_assert(std::is_same_v<decltype(linkKey), Core::Person_Something::Key>);
        EXPECT_EQ(linkKey.get<0>().get(), 3);
        EXPECT_EQ(linkKey.get<1>().get(), 4);

        // 7. std::formatter support
        std::string formatted = std::format("{}", key);
        EXPECT_EQ(formatted, "CompositeKey(1, 99)");
    }

    // =========================================================================
    // Phase 3 & 4 Tests: Reflection Schema Concepts, EntityMetadata,
    // Unified Composite-Key DbSet, and Monadic Read Semantics
    // =========================================================================

    struct CustomOrderDTO
    {
        static constexpr auto tablename = "Orders";
        sqlgen::PrimaryKey<std::int32_t, true> order_id{ 0 };
        std::string code;
    };

    struct CustomProductDTO
    {
        static constexpr auto tablename = "Products";
        sqlgen::PrimaryKey<std::int32_t, true> product_id{ 0 };
        std::string sku;
    };

    struct Order_ProductDTO
    {
        static constexpr auto tablename = "Order_Product";
        static constexpr bool composite_primary_key = true;
        sqlgen::ForeignKey<std::int32_t, CustomOrderDTO, "order_id"> order_fk{ 0 };
        sqlgen::ForeignKey<std::int32_t, CustomProductDTO, "product_id"> product_fk{ 0 };
        std::int32_t quantity{ 1 };
    };

    struct MultiPrimaryKeyDTO
    {
        static constexpr auto tablename = "Tenant_Users";
        sqlgen::PrimaryKey<std::int32_t, false> tenant_id{ 0 };
        sqlgen::PrimaryKey<std::int32_t, false> user_id{ 0 };
        std::string role;
    };

    struct PlainNonEntityDTO
    {
        static constexpr auto tablename = "Logs";
        std::string message;
    };

    TEST(ReflectionSchemaTest, SingleAndCompositePrimaryKeyDetection)
    {
        static_assert(DAL::Schema::SinglePrimaryKey<CustomOrderDTO>);
        static_assert(!DAL::Schema::CompositePrimaryKey<CustomOrderDTO>);
        static_assert(DAL::Schema::RelationalEntity<CustomOrderDTO>);

        static_assert(DAL::Schema::CompositePrimaryKey<Order_ProductDTO>);
        static_assert(!DAL::Schema::SinglePrimaryKey<Order_ProductDTO>);
        static_assert(DAL::Schema::RelationalEntity<Order_ProductDTO>);

        static_assert(DAL::Schema::CompositePrimaryKey<MultiPrimaryKeyDTO>);
        static_assert(!DAL::Schema::SinglePrimaryKey<MultiPrimaryKeyDTO>);
        static_assert(DAL::Schema::RelationalEntity<MultiPrimaryKeyDTO>);

        static_assert(!DAL::Schema::SinglePrimaryKey<PlainNonEntityDTO>);
        static_assert(!DAL::Schema::CompositePrimaryKey<PlainNonEntityDTO>);
        static_assert(!DAL::Schema::RelationalEntity<PlainNonEntityDTO>);

        static_assert(std::same_as<DAL::Schema::SchemaOf_t<Core::Person>, DAL::Schema::PersonDTO>);
        static_assert(std::same_as<DAL::Schema::SchemaOf_t<Core::Something>, DAL::Schema::SomethingDTO>);
        static_assert(std::same_as<DAL::Schema::SchemaOf_t<Core::Person_Something>, DAL::Schema::Person_SomethingDTO>);
        static_assert(DAL::Schema::HasSchema<Core::Person>);
        static_assert(DAL::Schema::HasSchema<Core::Something>);
        static_assert(DAL::Schema::HasSchema<Core::Person_Something>);
        SUCCEED();
    }

    TEST(ReflectionSchemaTest, EntityMetadataQueriesAndKeyMatching)
    {
        using PersonMeta = DAL::Schema::EntityMetadata<Core::Person>;
        static_assert(PersonMeta::table_name == "Person");
        static_assert(!PersonMeta::is_composite_key);
        static_assert(PersonMeta::key_arity == 1);
        constexpr auto personCols = PersonMeta::column_names();
        static_assert(personCols.size() == 3);
        static_assert(personCols[0] == "id");
        static_assert(personCols[1] == "first_name");
        static_assert(personCols[2] == "last_name");
        constexpr auto personKeyCols = PersonMeta::key_column_names();
        static_assert(personKeyCols.size() == 1);
        static_assert(personKeyCols[0] == "id");

        using LinkMeta = DAL::Schema::EntityMetadata<Core::Person_Something>;
        static_assert(LinkMeta::table_name == "Person_Something");
        static_assert(LinkMeta::is_composite_key);
        static_assert(LinkMeta::key_arity == 2);
        constexpr auto linkCols = LinkMeta::column_names();
        static_assert(linkCols.size() == 3);
        static_assert(linkCols[0] == "person_id");
        static_assert(linkCols[1] == "something_id");
        static_assert(linkCols[2] == "association_type");
        constexpr auto linkKeyCols = LinkMeta::key_column_names();
        static_assert(linkKeyCols.size() == 2);
        static_assert(linkKeyCols[0] == "person_id");
        static_assert(linkKeyCols[1] == "something_id");

        Core::Person_Something link(Core::PersonId{ 7 }, Core::SomethingId{ 11 }, "Maintainer");
        auto extracted = LinkMeta::extract_key(link);
        EXPECT_EQ(extracted, (Core::CompositeKey<Core::PersonId, Core::SomethingId>{ Core::PersonId{ 7 }, Core::SomethingId{ 11 } }));

        DAL::Schema::Person_SomethingDTO dto{ .person_id = 7, .something_id = 11, .association_type = "Maintainer" };
        EXPECT_TRUE(LinkMeta::matches_key(dto, extracted));
        EXPECT_FALSE(LinkMeta::matches_key(dto, Core::CompositeKey{ Core::PersonId{ 7 }, Core::SomethingId{ 12 } }));
    }

    TEST_F(SqlgenExampleTest, UnifiedDbContextSetWithSingleAndCompositeKeys)
    {
        struct TestAppDbContext : public DAL::DbContextBase<TestDatabaseConnection>
        {
            Set<Core::Person> people{ this };
            Set<Core::Something> somethings{ this };
            Set<Core::Person_Something> personSomethings{ this };

            explicit TestAppDbContext(std::shared_ptr<TestDatabaseConnection> c)
                : DAL::DbContextBase<TestDatabaseConnection>(std::move(c))
            {
            }
        };

        TestAppDbContext db(conn);

        // Single-key ergonomic find/contains/remove (scalar, strong ID, and SingleKey)
        auto pByInt = db.people.find(1);
        ASSERT_TRUE(pByInt.has_value());
        EXPECT_EQ(pByInt->getFirstName(), "test1");

        auto pById = db.people.find(Core::PersonId{ 2 });
        ASSERT_TRUE(pById.has_value());
        EXPECT_EQ(pById->getFirstName(), "test2");

        EXPECT_TRUE(db.people.contains(Core::SingleKey{ Core::PersonId{ 1 } }));

        // Composite-key CRUD via Set<Core::Person_Something>
        const std::size_t initialCount = db.personSomethings.count();
        Core::Person_Something link1(Core::PersonId{ 10 }, Core::SomethingId{ 10 }, "Owner");
        Core::Person_Something link2(Core::PersonId{ 20 }, Core::SomethingId{ 20 }, "Viewer");
        ASSERT_TRUE(db.personSomethings.add(link1).has_value());
        ASSERT_TRUE(db.personSomethings.add(link2).has_value());
        EXPECT_EQ(db.personSomethings.count(), initialCount + 2);

        // Find via variadic composite key components
        auto foundVariadic = db.personSomethings.find(Core::PersonId{ 10 }, Core::SomethingId{ 10 });
        ASSERT_TRUE(foundVariadic.has_value());
        EXPECT_EQ(foundVariadic->getAssociationType(), "Owner");

        // Find via explicit CompositeKey
        Core::Person_Something::Key key2(Core::PersonId{ 20 }, Core::SomethingId{ 20 });
        auto foundKey = db.personSomethings.find(key2);
        ASSERT_TRUE(foundKey.has_value());
        EXPECT_EQ(foundKey->getAssociationType(), "Viewer");

        EXPECT_TRUE(db.personSomethings.contains(Core::PersonId{ 10 }, Core::SomethingId{ 10 }));
        EXPECT_FALSE(db.personSomethings.contains(Core::PersonId{ 10 }, Core::SomethingId{ 99 }));

        // Remove via variadic composite key components
        ASSERT_TRUE(db.personSomethings.remove(Core::PersonId{ 10 }, Core::SomethingId{ 10 }).has_value());
        EXPECT_FALSE(db.personSomethings.contains(Core::PersonId{ 10 }, Core::SomethingId{ 10 }));
        EXPECT_EQ(db.personSomethings.count(), initialCount + 1);
    }

    TEST_F(SqlgenExampleTest, MonadicReadErrorPropagationWhenConnectionClosed)
    {
        DAL::DbSet<Core::Person, DAL::Schema::PersonDTO, TestDatabaseConnection> people(conn);
        DAL::DbSet<Core::Person_Something, DAL::Schema::Person_SomethingDTO, TestDatabaseConnection> links(conn);

        ASSERT_TRUE(links.add(Core::Person_Something(Core::PersonId{ 10 }, Core::SomethingId{ 10 }, "Owner")).has_value());

        // Succeeds while open
        auto allPeople = people.try_to_vector();
        ASSERT_TRUE(allPeople.has_value());
        EXPECT_EQ(allPeople->size(), 2u);

        auto foundPerson = people.try_find(1);
        ASSERT_TRUE(foundPerson.has_value());
        EXPECT_TRUE(foundPerson->has_value());

        auto foundLink = links.try_find(Core::PersonId{ 10 }, Core::SomethingId{ 10 });
        ASSERT_TRUE(foundLink.has_value());
        EXPECT_TRUE(foundLink->has_value());

        // Fails with ConnectionError when connection is closed
        conn->set_open(false);

        auto closedAll = people.try_to_vector();
        ASSERT_FALSE(closedAll.has_value());
        EXPECT_EQ(closedAll.error().code, Core::DbErrorCode::ConnectionError);

        auto closedFind = people.try_find(1);
        ASSERT_FALSE(closedFind.has_value());
        EXPECT_EQ(closedFind.error().code, Core::DbErrorCode::ConnectionError);

        auto closedLinkFind = links.try_find(Core::PersonId{ 10 }, Core::SomethingId{ 10 });
        ASSERT_FALSE(closedLinkFind.has_value());
        EXPECT_EQ(closedLinkFind.error().code, Core::DbErrorCode::ConnectionError);
    }

    struct PocoDocument
    {
        static constexpr auto tablename = "PocoDocuments";
        sqlgen::PrimaryKey<std::string> doc_slug;
        std::string title;
    };

    struct PocoEvent
    {
        static constexpr auto tablename = "PocoEvents";
        sqlgen::PrimaryKey<std::int64_t, false> event_id{ 0 };
        std::string name;
    };

    struct PocoTenantMetric
    {
        static constexpr auto tablename = "PocoTenantMetrics";
        static constexpr bool composite_primary_key = true;
        sqlgen::ForeignKey<std::string, PocoDocument, "doc_slug"> tenant;
        sqlgen::ForeignKey<std::int64_t, PocoEvent, "event_id"> metric_id{ 0 };
        std::string label;
    };

    struct UniversalKeyDbContext : public DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<PocoDocument> documents{ this };
        Set<PocoEvent> events{ this };
        Set<PocoTenantMetric> metrics{ this };

        explicit UniversalKeyDbContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    TEST(Phase15UniversalPrimaryKeysTest, String_Int64_StrongId_And_HeterogeneousCompositeKeys)
    {
        using DocId = Core::Id<struct DocTag, std::string>;
        DocId strongDocId("doc-alpha");
        EXPECT_EQ(strongDocId.get(), "doc-alpha");
        EXPECT_EQ(std::format("{}", strongDocId), "doc-alpha");

        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());

        UniversalKeyDbContext db(connRes.value());
        auto ensureRes = db.ensure_created();
        ASSERT_TRUE(ensureRes.has_value()) << ensureRes.error().to_string();
        db.enable_change_tracking(true);

        // 1. std::string PrimaryKey
        ASSERT_TRUE(db.documents.add(PocoDocument{ .doc_slug = "readme", .title = "Intro" }).has_value());
        EXPECT_TRUE(db.documents.contains(std::string("readme")));
        auto docFind = db.documents.try_find(std::string("readme"));
        ASSERT_TRUE(docFind.has_value());
        ASSERT_TRUE(docFind->has_value());
        EXPECT_EQ((*docFind)->title, "Intro");

        auto trackedDoc = db.documents.find_tracked(std::string("readme"));
        ASSERT_NE(trackedDoc, nullptr);
        trackedDoc->title = "Intro V2";
        ASSERT_TRUE(db.save_changes().has_value());
        EXPECT_EQ(db.documents.find(std::string("readme"))->title, "Intro V2");

        ASSERT_TRUE(db.documents.upsert(PocoDocument{ .doc_slug = "readme", .title = "Intro V3" }).has_value());
        EXPECT_EQ(db.documents.find(std::string("readme"))->title, "Intro V3");

        ASSERT_TRUE(db.documents.remove(std::string("readme")).has_value());
        EXPECT_FALSE(db.documents.contains(std::string("readme")));

        // 2. std::int64_t PrimaryKey (large 64-bit value beyond int32_t range)
        const std::int64_t bigId = 5'000'000'123LL;
        ASSERT_TRUE(db.events.add(PocoEvent{ .event_id = bigId, .name = "Launch" }).has_value());
        EXPECT_TRUE(db.events.contains(bigId));
        auto ev = db.events.find(bigId);
        ASSERT_TRUE(ev.has_value());
        EXPECT_EQ(ev->name, "Launch");

        // 3. Heterogeneous CompositeKey<std::string, std::int64_t>
        ASSERT_TRUE(db.documents.add(PocoDocument{ .doc_slug = "acme", .title = "Acme" }).has_value());
        ASSERT_TRUE(db.metrics.add(PocoTenantMetric{ .tenant = "acme", .metric_id = bigId, .label = "requests" }).has_value());
        EXPECT_TRUE(db.metrics.contains(std::string("acme"), bigId));
        auto metric = db.metrics.find(std::string("acme"), bigId);
        ASSERT_TRUE(metric.has_value());
        EXPECT_EQ(metric->label, "requests");
        ASSERT_TRUE(db.metrics.remove(std::string("acme"), bigId).has_value());
        EXPECT_FALSE(db.metrics.contains(std::string("acme"), bigId));
    }

    // =========================================================================
    // Phase 16: Compile-Time Domain-to-DTO Column Resolution & Validation
    // =========================================================================

    TEST(Phase16DomainColumnResolutionTest, ValidQueryColumnConceptAndDomainFieldQueryPushdown)
    {
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "first_name">);
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "firstName">);
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "firstName_">);
        static_assert(!DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "nonExistentCol">);

        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());

        struct PersonColDbContext : public DAL::DbContextBase<DAL::SQLiteConnection>
        {
            Set<Core::Person> people{ this };
            explicit PersonColDbContext(std::shared_ptr<DAL::SQLiteConnection> c)
                : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
            {
            }
        };

        PersonColDbContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());
        ASSERT_TRUE(db.people.add(Core::Person(Core::PersonId{ 1 }, "Charlie", "Smith")).has_value());
        ASSERT_TRUE(db.people.add(Core::Person(Core::PersonId{ 2 }, "Alice", "Smith")).has_value());
        ASSERT_TRUE(db.people.add(Core::Person(Core::PersonId{ 3 }, "Diana", "Jones")).has_value());

        auto smiths = db.people.where_equal<"lastName">("Smith").order_by<"firstName">(false).to_vector();
        ASSERT_EQ(smiths.size(), 2u);
        EXPECT_EQ(smiths[0].getFirstName(), "Alice");
        EXPECT_EQ(smiths[1].getFirstName(), "Charlie");
    }

    // =========================================================================
    // Phase 17: Batched WHERE pk IN (vector) & remove_where Tracker Sync
    // =========================================================================

    TEST(Phase18RepositoryModernizationTest, SQLitePersonRepo_FindByLastName_WithLiveSQLite)
    {
        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        ASSERT_TRUE(connRes.value()->ensure_table_created<DAL::Schema::PersonDTO>().has_value());

        DAL::Repositories::SQLitePersonRepo<DAL::SQLiteConnection> repo(connRes.value());
        ASSERT_TRUE(repo.insert_one(Core::Person(Core::PersonId{ 1 }, "Alice", "Smith")).has_value());
        ASSERT_TRUE(repo.insert_one(Core::Person(Core::PersonId{ 2 }, "Bob", "Jones")).has_value());
        ASSERT_TRUE(repo.insert_one(Core::Person(Core::PersonId{ 3 }, "Charlie", "Smith")).has_value());

        auto smiths = repo.find_by_last_name("Smith");
        ASSERT_EQ(smiths.size(), 2u);
        EXPECT_EQ(smiths[0].getFirstName(), "Alice");
        EXPECT_EQ(smiths[1].getFirstName(), "Charlie");
    }

    // =========================================================================
    // Phase 20: Case-Insensitive Column Resolution
    // =========================================================================

    TEST(Phase20CaseInsensitiveColumnResolutionTest, ResolvesSnakeCamelPascalAndTrailingUnderscore)
    {
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "first_name">);
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "firstName">);
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "FirstName">);
        static_assert(DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "firstName_">);
        static_assert(!DAL::Mappers::ValidQueryColumn<Core::Person, DAL::Schema::PersonDTO, "non_existent_col">);

        auto connRes = DAL::SQLiteConnection::connect(":memory:");
        ASSERT_TRUE(connRes.has_value());
        ASSERT_TRUE(connRes.value()->ensure_table_created<DAL::Schema::PersonDTO>().has_value());
        DAL::DbSet<Core::Person, DAL::Schema::PersonDTO, DAL::SQLiteConnection> people(connRes.value());
        ASSERT_TRUE(people.add(Core::Person(Core::PersonId{ 1 }, "Alice", "Smith")).has_value());

        EXPECT_EQ(people.where_equal<"FirstName">("Alice").count(), 1u);
        EXPECT_EQ(people.where_equal<"firstName">("Alice").count(), 1u);
        EXPECT_EQ(people.where_equal<"firstName_">("Alice").count(), 1u);
        EXPECT_EQ(people.where_equal<"first_name">("Alice").count(), 1u);
    }

    // =========================================================================
    // Phase 21: Nullable/Pattern Predicates & SQL Aggregations
    // =========================================================================

    // =========================================================================
    // Phase 37: Standardized m_ Member Prefix Reflection & SQLite Hardening
    // =========================================================================

    struct PrefixedWidget
    {
        int m_id = 0;
        std::string m_widgetName;
        int M_count = 0;
    };

    struct PrefixedWidgetDTO
    {
        static constexpr auto tablename = "PrefixedWidget";
        sqlgen::PrimaryKey<std::int32_t, true> id{ 0 };
        std::string widget_name;
        std::int32_t count = 0;
    };

    TEST(Phase37MemberPrefixReflectionTest, MapsPrefixedDomainMembersAndQueries)
    {
        static_assert(DAL::Mappers::ValidQueryColumn<PrefixedWidget, PrefixedWidgetDTO, "m_id">);
        static_assert(DAL::Mappers::ValidQueryColumn<PrefixedWidget, PrefixedWidgetDTO, "m_widgetName">);
        static_assert(DAL::Mappers::ValidQueryColumn<PrefixedWidget, PrefixedWidgetDTO, "M_count">);

        PrefixedWidget domain{ 7, "Gearbox", 42 };
        auto dto = DAL::Mappers::MapperTraits<PrefixedWidget, PrefixedWidgetDTO>::to_dto(domain);
        EXPECT_EQ(dto.id.value(), 7);
        EXPECT_EQ(dto.widget_name, "Gearbox");
        EXPECT_EQ(dto.count, 42);

        auto roundtrip = DAL::Mappers::MapperTraits<PrefixedWidget, PrefixedWidgetDTO>::to_domain(dto);
        EXPECT_EQ(roundtrip.m_id, 7);
        EXPECT_EQ(roundtrip.m_widgetName, "Gearbox");
        EXPECT_EQ(roundtrip.M_count, 42);
    }

    struct SharedPtrDomain
    {
        std::int32_t id = 0;
        std::shared_ptr<int> payload{};
    };

    struct SharedPtrDTO
    {
        static constexpr auto tablename = "SharedPtrItems";
        sqlgen::PrimaryKey<std::int32_t, false> id{ 0 };
        std::shared_ptr<int> payload{};
    };

    TEST(MapperTraitsTest, SharedPtrFieldsPreserveRefCountAndNullCStringKeyEncodingIsSafe)
    {
        auto sharedVal = std::make_shared<int>(12345);
        SharedPtrDomain domain{ .id = 7, .payload = sharedVal };
        EXPECT_EQ(sharedVal.use_count(), 2);

        {
            auto dto = DAL::Mappers::MapperTraits<SharedPtrDomain, SharedPtrDTO>::to_dto(domain);
            EXPECT_EQ(dto.id.value(), 7);
            ASSERT_NE(dto.payload, nullptr);
            EXPECT_EQ(*dto.payload, 12345);
            // Must share ownership (refcount 3) rather than constructing a second owning shared_ptr from .get().
            EXPECT_EQ(sharedVal.use_count(), 3);
        }
        EXPECT_EQ(sharedVal.use_count(), 2);

        // Null const char* in CompositeKey must not UB/segfault in format() or encode_key().
        const char* nullStr = nullptr;
        const char* emptyStr = "";
        const Core::CompositeKey<const char*, int> nullKey{ nullStr, 1 };
        const Core::CompositeKey<const char*, int> emptyKey{ emptyStr, 1 };
        EXPECT_EQ(std::format("{}", nullKey), "CompositeKey(null, 1)");
        EXPECT_NE(Core::encode_key(nullKey), Core::encode_key(emptyKey));
    }

    TEST(DbErrorDiagnosticsTest, DebugBuildCapturesStacktrace)
    {
        auto err = Core::DbError::connection_error("Diagnostic trace check");
        EXPECT_EQ(err.code, Core::DbErrorCode::ConnectionError);
        if (Core::DbError::is_stacktrace_enabled())
        {
            EXPECT_FALSE(err.trace.empty());
            EXPECT_NE(err.to_string().find("Stacktrace:"), std::string::npos);
        }
        else
        {
            EXPECT_TRUE(err.trace.empty());
            EXPECT_EQ(err.to_string().find("Stacktrace:"), std::string::npos);
        }
    }

    // =========================================================================
    // Phase U2: First-Class Modern C++ STL Types, Hashing, Formatting & Ranges
    // =========================================================================

    enum class U2Priority : std::int32_t
    {
        Low = 1,
        Medium = 2,
        High = 3
    };

    struct[[= DAL::Schema::table("U2Events")]] U2Event
    {
        [[= DAL::Schema::primary_key{ true }]] std::int32_t id = 0;
        std::string title;
        std::chrono::sys_seconds created_at{};
        std::chrono::sys_time<std::chrono::milliseconds> updated_at{};
        std::chrono::year_month_day due_date{};
        std::filesystem::path attachment_path;
        std::array<std::byte, 16> uuid{};
        U2Priority priority = U2Priority::Low;
        std::optional<std::chrono::year_month_day> completed_date;
    };

    struct U2EventsContext : DAL::DbContextBase<DAL::SQLiteConnection>
    {
        Set<U2Event> events{ this };

        explicit U2EventsContext(std::shared_ptr<DAL::SQLiteConnection> c)
            : DAL::DbContextBase<DAL::SQLiteConnection>(std::move(c))
        {
        }
    };

    TEST(PhaseU2StlTypesTest, ChronoPathFixedBytesAndEnumRoundTripAndQueryPushdown)
    {
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        U2EventsContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        const auto day1 = std::chrono::sys_days{ std::chrono::year{ 2026 } / std::chrono::March / std::chrono::day{ 15 } };
        const auto day2 = std::chrono::sys_days{ std::chrono::year{ 2026 } / std::chrono::April / std::chrono::day{ 20 } };
        const auto ts1 =
            std::chrono::sys_seconds{ day1 + std::chrono::hours{ 9 } + std::chrono::minutes{ 30 } + std::chrono::seconds{ 5 } };
        const auto ts2 =
            std::chrono::sys_seconds{ day2 + std::chrono::hours{ 18 } + std::chrono::minutes{ 45 } + std::chrono::seconds{ 59 } };
        const auto ms1 = std::chrono::sys_time<std::chrono::milliseconds>{ ts1 } + std::chrono::milliseconds{ 123 };
        const auto ms2 = std::chrono::sys_time<std::chrono::milliseconds>{ ts2 } + std::chrono::milliseconds{ 789 };

        std::array<std::byte, 16> uuid1{};
        std::array<std::byte, 16> uuid2{};
        for (std::size_t i = 0; i < 16; ++i)
        {
            uuid1[i] = static_cast<std::byte>(i + 1);
            uuid2[i] = static_cast<std::byte>(0xF0 - i);
        }

        const U2Event e1{
            .id = 0,
            .title = "Launch",
            .created_at = ts1,
            .updated_at = ms1,
            .due_date = std::chrono::year{ 2026 } / std::chrono::March / std::chrono::day{ 15 },
            .attachment_path = std::filesystem::path{ "reports/q1/summary.pdf" },
            .uuid = uuid1,
            .priority = U2Priority::High,
            .completed_date = std::chrono::year{ 2026 } / std::chrono::March / std::chrono::day{ 16 },
        };
        const U2Event e2{
            .id = 0,
            .title = "Retro",
            .created_at = ts2,
            .updated_at = ms2,
            .due_date = std::chrono::year{ 2026 } / std::chrono::April / std::chrono::day{ 20 },
            .attachment_path = std::filesystem::path{ "notes/retro.md" },
            .uuid = uuid2,
            .priority = U2Priority::Low,
            .completed_date = std::nullopt,
        };

        auto added = db.events.add_range_returning(std::array<U2Event, 2>{ e1, e2 });
        ASSERT_TRUE(added.has_value()) << added.error().to_string();
        ASSERT_EQ(added->size(), 2u);

        auto loaded1 = db.events.find((*added)[0].id);
        ASSERT_TRUE(loaded1.has_value());
        EXPECT_EQ(loaded1->created_at, ts1);
        EXPECT_EQ(loaded1->updated_at, ms1);
        EXPECT_EQ(loaded1->due_date, e1.due_date);
        EXPECT_EQ(loaded1->attachment_path, e1.attachment_path);
        EXPECT_EQ(loaded1->uuid, uuid1);
        EXPECT_EQ(loaded1->priority, U2Priority::High);
        ASSERT_TRUE(loaded1->completed_date.has_value());
        EXPECT_EQ(*loaded1->completed_date, *e1.completed_date);

        auto loaded2 = db.events.find((*added)[1].id);
        ASSERT_TRUE(loaded2.has_value());
        EXPECT_EQ(loaded2->priority, U2Priority::Low);
        EXPECT_FALSE(loaded2->completed_date.has_value());

        // Verify ISO-8601 UTC TEXT representation in SQLite directly
        auto rawRows = db.query_rows("SELECT created_at, updated_at, due_date FROM U2Events WHERE id = 1;");
        ASSERT_TRUE(rawRows.has_value()) << rawRows.error().to_string();
        ASSERT_EQ(rawRows->rows.size(), 1u);
        EXPECT_EQ(std::get<std::string>(rawRows->rows[0].cells[0]), "2026-03-15T09:30:05Z");
        EXPECT_EQ(std::get<std::string>(rawRows->rows[0].cells[1]), "2026-03-15T09:30:05.123Z");
        EXPECT_EQ(std::get<std::string>(rawRows->rows[0].cells[2]), "2026-03-15");

        // Verify WHERE filtering on sys_seconds, year_month_day, filesystem::path, and enum class
        const auto cutoff =
            std::chrono::sys_seconds{ std::chrono::sys_days{ std::chrono::year{ 2026 } / std::chrono::April / std::chrono::day{ 1 } } };
        auto afterCutoff = db.events.where_gt<"created_at">(cutoff).try_to_vector();
        ASSERT_TRUE(afterCutoff.has_value()) << afterCutoff.error().to_string();
        ASSERT_EQ(afterCutoff->size(), 1u);
        EXPECT_EQ((*afterCutoff)[0].title, "Retro");

        auto highPriority = db.events.where_equal<"priority">(U2Priority::High).try_to_vector();
        ASSERT_TRUE(highPriority.has_value()) << highPriority.error().to_string();
        ASSERT_EQ(highPriority->size(), 1u);
        EXPECT_EQ((*highPriority)[0].title, "Launch");

        auto byPath = db.events.where_equal<"attachment_path">(std::filesystem::path{ "notes/retro.md" }).try_to_vector();
        ASSERT_TRUE(byPath.has_value()) << byPath.error().to_string();
        ASSERT_EQ(byPath->size(), 1u);
        EXPECT_EQ((*byPath)[0].title, "Retro");
    }

    TEST(PhaseU2StlTypesTest, HashSupportFormattersAndRangesOverloads)
    {
        // 1. std::hash for Core::Id, SingleKey, CompositeKey
        std::unordered_map<Core::PersonId, std::string> idMap;
        idMap.emplace(Core::PersonId{ 10 }, "Alice");
        idMap.emplace(Core::PersonId{ 20 }, "Bob");
        EXPECT_EQ(idMap.at(Core::PersonId{ 10 }), "Alice");
        EXPECT_EQ(idMap.at(Core::PersonId{ 20 }), "Bob");

        std::unordered_set<Core::SingleKey<int>> singleKeySet;
        singleKeySet.insert(Core::SingleKey<int>{ 1 });
        singleKeySet.insert(Core::SingleKey<int>{ 2 });
        EXPECT_TRUE(singleKeySet.contains(Core::SingleKey<int>{ 1 }));
        EXPECT_FALSE(singleKeySet.contains(Core::SingleKey<int>{ 3 }));

        std::unordered_map<Core::CompositeKey<int, std::string>, int> compMap;
        compMap.emplace(Core::CompositeKey<int, std::string>{ 1, "alpha" }, 100);
        compMap.emplace(Core::CompositeKey<int, std::string>{ 1, "beta" }, 200);
        EXPECT_EQ(compMap.at(Core::CompositeKey<int, std::string>{ 1, "alpha" }), 100);
        EXPECT_EQ(compMap.at(Core::CompositeKey<int, std::string>{ 1, "beta" }), 200);

        // 2. std::formatter for DbErrorCode & DbError
        const auto err = Core::DbError::concurrency_conflict("version mismatch");
        EXPECT_EQ(std::format("{}", err.code), "ConcurrencyConflict");
        const std::string formatted = std::format("{}", err);
        EXPECT_NE(formatted.find("ConcurrencyConflict"), std::string::npos);
        EXPECT_NE(formatted.find("version mismatch"), std::string::npos);

        // 3. std::ranges::input_range overloads (std::array & std::views::filter)
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        DAL::DbSet<Core::Person, DAL::Schema::PersonDTO> people(connRes.value());
        ASSERT_TRUE(connRes.value()->ensure_table_created<DAL::Schema::PersonDTO>().has_value());

        std::array<Core::Person, 3> seed = {
            Core::Person(Core::PersonId{ 1 }, "Ada", "Lovelace"),
            Core::Person(Core::PersonId{ 2 }, "Alan", "Turing"),
            Core::Person(Core::PersonId{ 3 }, "Grace", "Hopper"),
        };
        auto filteredView = seed |
            std::views::filter(
                                [](const Core::Person& p)
                                {
                                    return p.getId().get() != 2;
                                });
        ASSERT_TRUE(people.add_range(filteredView).has_value());
        EXPECT_EQ(people.count(), 2u);

        ASSERT_TRUE(people.upsert_range(seed).has_value());
        EXPECT_EQ(people.count(), 3u);

        std::array<int, 2> targetIds = { 1, 3 };
        auto inRangeRes = people.where_in_range<"id">(targetIds).order_by<"id">().try_to_vector();
        ASSERT_TRUE(inRangeRes.has_value()) << inRangeRes.error().to_string();
        ASSERT_EQ(inRangeRes->size(), 2u);
        EXPECT_EQ((*inRangeRes)[0].getFirstName(), "Ada");
        EXPECT_EQ((*inRangeRes)[1].getFirstName(), "Grace");
    }

    TEST(PhaseO7aUtcTimestampBoundsTest, FarFutureYear2500RoundTripAndNanosecondOverflowRejection)
    {
        // 1. Year 2500 in sys_seconds and sys_time<milliseconds> must NOT overflow through 64-bit nanoseconds
        const auto day2500 = std::chrono::sys_days{ std::chrono::year{ 2500 } / std::chrono::June / std::chrono::day{ 15 } };
        const auto sec2500 =
            std::chrono::sys_seconds{ day2500 + std::chrono::hours{ 12 } + std::chrono::minutes{ 34 } + std::chrono::seconds{ 56 } };
        const auto ms2500 = std::chrono::sys_time<std::chrono::milliseconds>{ sec2500 } + std::chrono::milliseconds{ 789 };

        auto fmtSec = DAL::Schema::detail::try_format_sys_time_iso8601(sec2500);
        ASSERT_TRUE(fmtSec.has_value()) << fmtSec.error().to_string();
        EXPECT_EQ(*fmtSec, "2500-06-15T12:34:56Z");

        auto parsedSec = DAL::Schema::detail::parse_sys_time_iso8601<std::chrono::sys_seconds>(*fmtSec);
        ASSERT_TRUE(parsedSec.has_value()) << parsedSec.error().to_string();
        EXPECT_EQ(*parsedSec, sec2500);

        auto fmtMs = DAL::Schema::detail::try_format_sys_time_iso8601(ms2500);
        ASSERT_TRUE(fmtMs.has_value()) << fmtMs.error().to_string();
        EXPECT_EQ(*fmtMs, "2500-06-15T12:34:56.789Z");

        auto parsedMs = DAL::Schema::detail::parse_sys_time_iso8601<std::chrono::sys_time<std::chrono::milliseconds>>(*fmtMs);
        ASSERT_TRUE(parsedMs.has_value()) << parsedMs.error().to_string();
        EXPECT_EQ(*parsedMs, ms2500);

        // 2. Parsing year 2500 into 64-bit nanoseconds (max year 2262) MUST return typed ConstraintViolation
        auto overflowNs = DAL::Schema::detail::parse_sys_time_iso8601<std::chrono::sys_time<std::chrono::nanoseconds>>(*fmtSec);
        ASSERT_FALSE(overflowNs.has_value());
        EXPECT_EQ(overflowNs.error().code, Core::DbErrorCode::ConstraintViolation);

        // 3. Year outside fixed-width ISO-8601 [0000, 9999] MUST be rejected before writing
        const auto year10000 =
            std::chrono::sys_seconds{ std::chrono::sys_days{ std::chrono::year{ 10000 } / std::chrono::January / std::chrono::day{ 1 } } };
        auto outOfRange = DAL::Schema::detail::try_format_sys_time_iso8601(year10000);
        ASSERT_FALSE(outOfRange.has_value());
        EXPECT_EQ(outOfRange.error().code, Core::DbErrorCode::ConstraintViolation);

        // 4. End-to-end DB round-trip of year-2500 timestamp
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        U2EventsContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        auto added = db.events.add_returning(
            U2Event{
                .id = 0,
                .title = "FarFuture",
                .created_at = sec2500,
                .updated_at = ms2500,
                .due_date = std::chrono::year{ 2500 } / std::chrono::June / std::chrono::day{ 15 },
                .attachment_path = std::filesystem::path{ "future.bin" },
                .uuid = {},
                .priority = U2Priority::Medium,
                .completed_date = std::nullopt,
            });
        ASSERT_TRUE(added.has_value()) << added.error().to_string();
        EXPECT_EQ(added->created_at, sec2500);
        EXPECT_EQ(added->updated_at, ms2500);
    }

    TEST(PhaseO7aUtcTimestampBoundsTest, YearMonthDayBoundsAndInvalidDateRejection)
    {
        using namespace std::chrono;

        // 1. Valid boundaries: 0000-01-01, 9999-12-31, 2024-02-29
        const year_month_day ymdMin = year{ 0 } / January / day{ 1 };
        const year_month_day ymdMax = year{ 9999 } / December / day{ 31 };
        const year_month_day ymdLeap = year{ 2024 } / February / day{ 29 };

        auto fmtMin = DAL::Schema::detail::try_format_ymd_iso8601(ymdMin);
        ASSERT_TRUE(fmtMin.has_value()) << fmtMin.error().to_string();
        EXPECT_EQ(*fmtMin, "0000-01-01");

        auto fmtMax = DAL::Schema::detail::try_format_ymd_iso8601(ymdMax);
        ASSERT_TRUE(fmtMax.has_value()) << fmtMax.error().to_string();
        EXPECT_EQ(*fmtMax, "9999-12-31");

        auto fmtLeap = DAL::Schema::detail::try_format_ymd_iso8601(ymdLeap);
        ASSERT_TRUE(fmtLeap.has_value()) << fmtLeap.error().to_string();
        EXPECT_EQ(*fmtLeap, "2024-02-29");

        // 2. Invalid dates: negative year, year >= 10000, non-existent calendar date
        const year_month_day ymdNeg = year{ -1 } / January / day{ 1 };
        const year_month_day ymdOver = year{ 10000 } / January / day{ 1 };
        const year_month_day ymdBadDay = year{ 2026 } / February / day{ 31 };

        for (const auto& bad : { ymdNeg, ymdOver, ymdBadDay })
        {
            auto res = DAL::Schema::detail::try_format_ymd_iso8601(bad);
            ASSERT_FALSE(res.has_value());
            EXPECT_EQ(res.error().code, Core::DbErrorCode::ConstraintViolation);
        }

        // 3. End-to-end DB insert & query rejection leaves 0 rows inserted
        auto connRes = DAL::SQLiteConnection::open_in_memory();
        ASSERT_TRUE(connRes.has_value());
        U2EventsContext db(connRes.value());
        ASSERT_TRUE(db.ensure_created().has_value());

        const auto validSec = sys_seconds{ sys_days{ year{ 2024 } / February / day{ 29 } } };
        const auto validMs = sys_time<milliseconds>{ validSec };

        for (const auto& bad : { ymdNeg, ymdOver, ymdBadDay })
        {
            auto insRes = db.events.add(
                U2Event{
                    .id = 0,
                    .title = "BadDate",
                    .created_at = validSec,
                    .updated_at = validMs,
                    .due_date = bad,
                    .attachment_path = std::filesystem::path{ "bad.bin" },
                    .uuid = {},
                    .priority = U2Priority::Low,
                    .completed_date = std::nullopt,
                });
            ASSERT_FALSE(insRes.has_value());
            EXPECT_EQ(insRes.error().code, Core::DbErrorCode::ConstraintViolation);

            auto qRes = db.events.where_equal<"due_date">(bad).try_to_vector();
            ASSERT_FALSE(qRes.has_value());
            EXPECT_EQ(qRes.error().code, Core::DbErrorCode::ConstraintViolation);
        }
        EXPECT_EQ(db.events.count(), 0u);

        // 4. Valid boundary dates round-trip cleanly through DB
        for (const auto& good : { ymdMin, ymdMax, ymdLeap })
        {
            auto insRes = db.events.add_returning(
                U2Event{
                    .id = 0,
                    .title = "GoodDate",
                    .created_at = validSec,
                    .updated_at = validMs,
                    .due_date = good,
                    .attachment_path = std::filesystem::path{ "ok.bin" },
                    .uuid = {},
                    .priority = U2Priority::High,
                    .completed_date = good,
                });
            ASSERT_TRUE(insRes.has_value()) << insRes.error().to_string();
            EXPECT_EQ(insRes->due_date, good);
        }
        EXPECT_EQ(db.events.count(), 3u);
    }

} // namespace
