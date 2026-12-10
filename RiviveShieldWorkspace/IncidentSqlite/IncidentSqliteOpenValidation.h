#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <sqlite3.h>

namespace rivive::rs24::incident_sqlite_testing {

// This profile is explicitly test-only; the current Incident SQLite schema is not approved for production.
struct SchemaObject final {
	std::string type;
	std::string name;
	std::string tableName;
	std::string sql;

	bool operator==(const SchemaObject& other) const noexcept;
};

class TestOnlySchemaIdentity final {
public:
	int userVersion() const noexcept;
	const std::string& schemaSql() const noexcept;
	const std::vector<SchemaObject>& schemaObjects() const noexcept;

private:
	friend TestOnlySchemaIdentity CreateTestOnlySchemaIdentity(std::string_view, int);

	TestOnlySchemaIdentity(int userVersion, std::string schemaSql, std::vector<SchemaObject> objects);

	int userVersion_;
	std::string schemaSql_;
	std::vector<SchemaObject> objects_;
};

enum class InitializationFailurePoint {
	None,
	AfterFirstPersistentSchemaChange,
	DuringFinalValidation
};

class Connection final {
public:
	Connection() noexcept = default;
	~Connection();
	Connection(const Connection&) = delete;
	Connection& operator=(const Connection&) = delete;
	Connection(Connection&& other) noexcept;
	Connection& operator=(Connection&& other) noexcept;

	sqlite3* nativeHandle() const noexcept;
	explicit operator bool() const noexcept;

private:
	friend TestOnlySchemaIdentity CreateTestOnlySchemaIdentity(std::string_view, int);
	friend void InitializeNewForTesting(const std::filesystem::path&, const TestOnlySchemaIdentity&, std::string_view, InitializationFailurePoint, std::function<void()>, bool);
	friend Connection OpenExisting(const std::filesystem::path&, const TestOnlySchemaIdentity&);
	explicit Connection(sqlite3* database) noexcept;

	sqlite3* database_ = nullptr;
};

TestOnlySchemaIdentity CreateTestOnlySchemaIdentity(std::string_view schemaSql, int expectedUserVersion);
void InitializeNewForTesting(
	const std::filesystem::path& path,
	const TestOnlySchemaIdentity& identity,
	std::string_view schemaSql,
	InitializationFailurePoint failurePoint = InitializationFailurePoint::None,
	std::function<void()> beforeCommitTestHook = {},
	bool flushUncommittedPagesForTesting = false);
Connection OpenExisting(const std::filesystem::path& path, const TestOnlySchemaIdentity& identity);

}
