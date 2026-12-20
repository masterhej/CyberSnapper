#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace CyberSnapper {

class SqliteStmt final {
public:
  SqliteStmt() = default;
  SqliteStmt(sqlite3 *db, sqlite3_stmt *stmt) noexcept : m_db(db), m_stmt(stmt) {}
  ~SqliteStmt();

  SqliteStmt(const SqliteStmt &) = delete;
  SqliteStmt &operator=(const SqliteStmt &) = delete;
  SqliteStmt(SqliteStmt &&other) noexcept;
  SqliteStmt &operator=(SqliteStmt &&other) noexcept;

  bool valid() const noexcept { return m_stmt != nullptr; }
  explicit operator bool() const noexcept { return valid(); }

  // 1-based parameter indices matching SQLite C API.
  bool bindText(int index, std::string_view value);
  bool bindOptionalText(int index, const std::optional<std::string> &value);
  bool bindNull(int index);
  bool bindInt(int index, int value);
  bool bindInt64(int index, std::int64_t value);
  bool bindDouble(int index, double value);

  enum class StepResult { Row, Done, Error };
  StepResult step(std::string *error = nullptr);
  bool exec(std::string *error = nullptr);
  void reset() noexcept;

  // 0-based column indices matching SQLite C API.
  bool isNull(int col) const noexcept;
  std::string columnText(int col) const;
  std::optional<std::string> columnOptionalText(int col) const;
  int columnInt(int col) const noexcept;
  std::int64_t columnInt64(int col) const noexcept;
  double columnDouble(int col) const noexcept;

  std::string lastError() const;

private:
  sqlite3 *m_db = nullptr;
  sqlite3_stmt *m_stmt = nullptr;
};

class SqliteDb final {
public:
  SqliteDb() = default;
  ~SqliteDb();

  SqliteDb(const SqliteDb &) = delete;
  SqliteDb &operator=(const SqliteDb &) = delete;
  SqliteDb(SqliteDb &&other) noexcept;
  SqliteDb &operator=(SqliteDb &&other) noexcept;

  bool open(const std::filesystem::path &path, std::string *error = nullptr);
  void close() noexcept;
  bool isOpen() const noexcept { return m_db != nullptr; }

  bool exec(std::string_view sql, std::string *error = nullptr) const;
  SqliteStmt prepare(std::string_view sql, std::string *error = nullptr) const;
  int changes() const noexcept;
  std::string lastError() const;
  sqlite3 *raw() const noexcept { return m_db; }

private:
  sqlite3 *m_db = nullptr;
};

class SqliteTx final {
public:
  explicit SqliteTx(const SqliteDb &db, std::string *error = nullptr);
  ~SqliteTx();

  SqliteTx(const SqliteTx &) = delete;
  SqliteTx &operator=(const SqliteTx &) = delete;

  bool active() const noexcept { return m_active; }
  bool commit(std::string *error = nullptr);
  void rollback() noexcept;

private:
  const SqliteDb *m_db = nullptr;
  bool m_active = false;
};

} // namespace CyberSnapper
