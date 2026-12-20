#include "core/SqliteDb.h"

#include <sqlite3.h>

#include <limits>
#include <utility>

namespace CyberSnapper {

SqliteStmt::~SqliteStmt() { sqlite3_finalize(m_stmt); }

SqliteStmt::SqliteStmt(SqliteStmt &&other) noexcept
    : m_db(std::exchange(other.m_db, nullptr)), m_stmt(std::exchange(other.m_stmt, nullptr)) {}

SqliteStmt &SqliteStmt::operator=(SqliteStmt &&other) noexcept {
  if (this != &other) {
    sqlite3_finalize(m_stmt);
    m_db = std::exchange(other.m_db, nullptr);
    m_stmt = std::exchange(other.m_stmt, nullptr);
  }
  return *this;
}

bool SqliteStmt::bindText(int index, std::string_view value) {
  // SQLite interprets a null pointer as SQL NULL even with a byte count of zero.
  return m_stmt && sqlite3_bind_text64(m_stmt, index, value.empty() ? "" : value.data(),
                                       value.size(), SQLITE_TRANSIENT, SQLITE_UTF8) == SQLITE_OK;
}

bool SqliteStmt::bindOptionalText(int index, const std::optional<std::string> &value) {
  return value ? bindText(index, *value) : bindNull(index);
}

bool SqliteStmt::bindNull(int index) {
  return m_stmt && sqlite3_bind_null(m_stmt, index) == SQLITE_OK;
}

bool SqliteStmt::bindInt(int index, int value) {
  return m_stmt && sqlite3_bind_int(m_stmt, index, value) == SQLITE_OK;
}

bool SqliteStmt::bindInt64(int index, std::int64_t value) {
  return m_stmt && sqlite3_bind_int64(m_stmt, index, value) == SQLITE_OK;
}

bool SqliteStmt::bindDouble(int index, double value) {
  return m_stmt && sqlite3_bind_double(m_stmt, index, value) == SQLITE_OK;
}

SqliteStmt::StepResult SqliteStmt::step(std::string *error) {
  if (m_stmt) {
    switch (sqlite3_step(m_stmt)) {
    case SQLITE_ROW: return StepResult::Row;
    case SQLITE_DONE: return StepResult::Done;
    }
  }
  if (error) *error = lastError();
  return StepResult::Error;
}

bool SqliteStmt::exec(std::string *error) {
  auto result = step(error);
  while (result == StepResult::Row) result = step(error);
  return result == StepResult::Done;
}

void SqliteStmt::reset() noexcept {
  if (m_stmt) {
    sqlite3_reset(m_stmt);
    sqlite3_clear_bindings(m_stmt);
  }
}

bool SqliteStmt::isNull(int col) const noexcept {
  return !m_stmt || sqlite3_column_type(m_stmt, col) == SQLITE_NULL;
}

std::string SqliteStmt::columnText(int col) const {
  if (!m_stmt) return {};
  const auto *data = reinterpret_cast<const char *>(sqlite3_column_text(m_stmt, col));
  return data ? std::string(data, sqlite3_column_bytes(m_stmt, col)) : std::string{};
}

std::optional<std::string> SqliteStmt::columnOptionalText(int col) const {
  if (isNull(col)) return std::nullopt;
  return columnText(col);
}

int SqliteStmt::columnInt(int col) const noexcept {
  return m_stmt ? sqlite3_column_int(m_stmt, col) : 0;
}

std::int64_t SqliteStmt::columnInt64(int col) const noexcept {
  return m_stmt ? sqlite3_column_int64(m_stmt, col) : 0;
}

double SqliteStmt::columnDouble(int col) const noexcept {
  return m_stmt ? sqlite3_column_double(m_stmt, col) : 0.0;
}

std::string SqliteStmt::lastError() const {
  return m_db ? sqlite3_errmsg(m_db) : "Invalid SQLite statement";
}

SqliteDb::~SqliteDb() { close(); }

SqliteDb::SqliteDb(SqliteDb &&other) noexcept : m_db(std::exchange(other.m_db, nullptr)) {}

SqliteDb &SqliteDb::operator=(SqliteDb &&other) noexcept {
  if (this != &other) {
    close();
    m_db = std::exchange(other.m_db, nullptr);
  }
  return *this;
}

bool SqliteDb::open(const std::filesystem::path &path, std::string *error) {
  close();
  const auto filename = path.u8string();
  constexpr int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
  const int result = sqlite3_open_v2(reinterpret_cast<const char *>(filename.c_str()),
                                     &m_db, flags, nullptr);
  if (result != SQLITE_OK) {
    if (error) *error = m_db ? sqlite3_errmsg(m_db) : sqlite3_errstr(result);
    close();
    return false;
  }
  if (!exec("PRAGMA busy_timeout = 5000; PRAGMA foreign_keys = ON; "
            "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;", error)) {
    close();
    return false;
  }
  return true;
}

void SqliteDb::close() noexcept {
  if (m_db) sqlite3_close_v2(std::exchange(m_db, nullptr));
}

bool SqliteDb::exec(std::string_view sql, std::string *error) const {
  if (m_db && sqlite3_exec(m_db, std::string(sql).c_str(), nullptr, nullptr, nullptr) == SQLITE_OK)
    return true;
  if (error) *error = lastError();
  return false;
}

SqliteStmt SqliteDb::prepare(std::string_view sql, std::string *error) const {
  if (sql.empty() || sql.size() > std::numeric_limits<int>::max()) {
    if (error) *error = "Invalid SQLite statement length";
    return {};
  }
  sqlite3_stmt *stmt = nullptr;
  if (!m_db || sqlite3_prepare_v2(m_db, sql.data(), static_cast<int>(sql.size()), &stmt,
                                  nullptr) != SQLITE_OK) {
    if (error) *error = lastError();
    return {};
  }
  if (!stmt) {
    if (error) *error = "Empty SQLite statement";
    return {};
  }
  return SqliteStmt(m_db, stmt);
}

int SqliteDb::changes() const noexcept { return m_db ? sqlite3_changes(m_db) : 0; }

std::string SqliteDb::lastError() const {
  return m_db ? sqlite3_errmsg(m_db) : "SQLite database is closed";
}

SqliteTx::SqliteTx(const SqliteDb &db, std::string *error)
    : m_db(&db), m_active(db.exec("BEGIN IMMEDIATE", error)) {}

SqliteTx::~SqliteTx() { rollback(); }

bool SqliteTx::commit(std::string *error) {
  if (!m_active) {
    if (error) *error = "SQLite transaction is inactive";
    return false;
  }
  if (!m_db->exec("COMMIT", error)) return false;
  m_active = false;
  return true;
}

void SqliteTx::rollback() noexcept {
  if (!m_active) return;
  if (m_db->isOpen()) sqlite3_exec(m_db->raw(), "ROLLBACK", nullptr, nullptr, nullptr);
  m_active = false;
}

} // namespace CyberSnapper
