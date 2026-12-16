/*
** Tool data storage in an SQLite database. See tool_database.hh.
**
** This program is free software; you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation; either version 2 of the License, or
** (at your option) any later version.
*/
#include "tool_database.hh"

#include <dirent.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <system_error>

namespace {

// Version 1: tools and the loaded tool. meta keeps this shape in every
// version, so that every build can read the version numbers.
const char* const kSchemaV1 = R"SQL(
CREATE TABLE meta (
    key TEXT PRIMARY KEY,
    value TEXT
);
CREATE TABLE tools (
    tool_id INTEGER PRIMARY KEY,
    tool_no INTEGER NOT NULL UNIQUE CHECK (tool_no >= 1),
    pocket_no INTEGER,
    offset_x REAL NOT NULL DEFAULT 0,
    offset_y REAL NOT NULL DEFAULT 0,
    offset_z REAL NOT NULL DEFAULT 0,
    offset_a REAL NOT NULL DEFAULT 0,
    offset_b REAL NOT NULL DEFAULT 0,
    offset_c REAL NOT NULL DEFAULT 0,
    offset_u REAL NOT NULL DEFAULT 0,
    offset_v REAL NOT NULL DEFAULT 0,
    offset_w REAL NOT NULL DEFAULT 0,
    wear_x REAL NOT NULL DEFAULT 0,
    wear_y REAL NOT NULL DEFAULT 0,
    wear_z REAL NOT NULL DEFAULT 0,
    wear_a REAL NOT NULL DEFAULT 0,
    wear_b REAL NOT NULL DEFAULT 0,
    wear_c REAL NOT NULL DEFAULT 0,
    wear_u REAL NOT NULL DEFAULT 0,
    wear_v REAL NOT NULL DEFAULT 0,
    wear_w REAL NOT NULL DEFAULT 0,
    diameter REAL NOT NULL DEFAULT 0 CHECK (diameter >= 0),
    front_angle REAL NOT NULL DEFAULT 0,
    back_angle REAL NOT NULL DEFAULT 0,
    orientation INTEGER NOT NULL DEFAULT 0 CHECK (orientation BETWEEN 0 AND 9),
    comment TEXT NOT NULL DEFAULT '' CHECK (length(CAST(comment AS BLOB)) < 40)
);
CREATE TABLE spindle (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    tool_id INTEGER REFERENCES tools ON DELETE RESTRICT
);
INSERT INTO spindle (id, tool_id) VALUES (1, NULL);
INSERT INTO meta (key, value) VALUES
    ('schema_version', '1'), ('min_reader_version', '1'), ('generation', '0');
)SQL";

// Columns written by version 1, always by name.
const char* const kToolColumns =
    "pocket_no, offset_x, offset_y, offset_z, offset_a, offset_b, offset_c, "
    "offset_u, offset_v, offset_w, wear_x, wear_y, wear_z, wear_a, wear_b, "
    "wear_c, wear_u, wear_v, wear_w, diameter, front_angle, back_angle, "
    "orientation, comment";
constexpr int kToolColumnCount = 24;

class Statement {
 public:
  Statement(sqlite3* db, const std::string& sql) {
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt_, nullptr) != SQLITE_OK) {
      stmt_ = nullptr;
    }
  }
  ~Statement() { sqlite3_finalize(stmt_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;
  sqlite3_stmt* get() const { return stmt_; }
  explicit operator bool() const { return stmt_ != nullptr; }

 private:
  sqlite3_stmt* stmt_ = nullptr;
};

bool fail(sqlite3* db, std::string& error, const std::string& what) {
  error = what + ": " + (db ? sqlite3_errmsg(db) : "out of memory");
  return false;
}

bool exec(sqlite3* db, const std::string& sql, std::string& error) {
  char* message = nullptr;
  if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &message) == SQLITE_OK) {
    return true;
  }
  error = message ? message : sqlite3_errmsg(db);
  sqlite3_free(message);
  return false;
}

bool pragma_text(sqlite3* db, const char* sql, std::string& value,
                 std::string& error) {
  Statement stmt(db, sql);
  if (!stmt) {
    return fail(db, error, sql);
  }
  int rc = sqlite3_step(stmt.get());
  if (rc != SQLITE_ROW) {
    return fail(db, error, sql);
  }
  const unsigned char* text = sqlite3_column_text(stmt.get(), 0);
  value = text ? reinterpret_cast<const char*>(text) : "";
  return true;
}

bool meta_get(sqlite3* db, const char* key, std::optional<std::string>& value,
              std::string& error) {
  Statement stmt(db, "SELECT value FROM meta WHERE key = ?");
  if (!stmt) {
    return fail(db, error, "reading meta");
  }
  sqlite3_bind_text(stmt.get(), 1, key, -1, SQLITE_STATIC);
  int rc = sqlite3_step(stmt.get());
  if (rc == SQLITE_ROW) {
    const unsigned char* text = sqlite3_column_text(stmt.get(), 0);
    value = text ? reinterpret_cast<const char*>(text) : "";
    return true;
  }
  if (rc == SQLITE_DONE) {
    value.reset();
    return true;
  }
  return fail(db, error, "reading meta");
}

bool meta_set(sqlite3* db, const char* key, const std::string& value,
              std::string& error) {
  Statement stmt(db,
                 "INSERT INTO meta (key, value) VALUES (?, ?) "
                 "ON CONFLICT (key) DO UPDATE SET value = excluded.value");
  if (!stmt) {
    return fail(db, error, "writing meta");
  }
  sqlite3_bind_text(stmt.get(), 1, key, -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt.get(), 2, value.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    return fail(db, error, "writing meta");
  }
  return true;
}

bool meta_int(sqlite3* db, const char* key, long long& value,
              std::string& error) {
  std::optional<std::string> text;
  if (!meta_get(db, key, text, error)) {
    return false;
  }
  char* end = nullptr;
  errno = 0;
  value = text ? strtoll(text->c_str(), &end, 10) : 0;
  if (!text || text->empty() || *end != '\0' || errno != 0) {
    error = std::string("meta ") + key + " is missing or not a number";
    return false;
  }
  return true;
}

// The meta of a database or copy, readable by every version.
struct Versions {
  long long schema = 0;
  long long min_reader = 0;
  // A copy: the rollback write that last edited it, 0 if none. The
  // database: the highest rollback write it holds or has restored.
  long long rollback_sequence = 0;
};

bool read_versions(sqlite3* db, Versions& versions, std::string& error) {
  std::optional<std::string> sequence;
  if (!meta_int(db, "schema_version", versions.schema, error) ||
      !meta_int(db, "min_reader_version", versions.min_reader, error) ||
      !meta_get(db, "rollback_sequence", sequence, error)) {
    return false;
  }
  versions.rollback_sequence = 0;
  return !sequence ||
         meta_int(db, "rollback_sequence", versions.rollback_sequence, error);
}

bool sync_path(const std::string& path, bool directory, std::string& error) {
  int fd = ::open(path.c_str(),
                  O_RDONLY | O_CLOEXEC | (directory ? O_DIRECTORY : 0));
  if (fd < 0 || fsync(fd) != 0) {
    error = "syncing " + path + ": " + std::generic_category().message(errno);
    if (fd >= 0) {
      ::close(fd);
    }
    return false;
  }
  ::close(fd);
  return true;
}

std::string directory_of(const std::string& path) {
  size_t slash = path.rfind('/');
  if (slash == std::string::npos) {
    return ".";
  }
  return slash == 0 ? "/" : path.substr(0, slash);
}

// <name> of the naming rules: the path without a trailing ".db".
std::string stem_of(const std::string& path) {
  const std::string suffix = ".db";
  if (path.size() > suffix.size() &&
      path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0) {
    return path.substr(0, path.size() - suffix.size());
  }
  return path;
}

std::string copy_path(const std::string& path, long long version) {
  return stem_of(path) + ".v" + std::to_string(version) + ".db";
}

std::string superseded_path(const std::string& path) {
  return stem_of(path) + ".superseded.db";
}

bool file_exists(const std::string& path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0;
}

// Copies on the pre-upgrade naming pattern, newest version first.
std::vector<std::pair<long long, std::string>> find_copies(
    const std::string& path) {
  std::vector<std::pair<long long, std::string>> copies;
  std::string stem = stem_of(path);
  std::string directory = directory_of(path);
  std::string prefix =
      stem.substr(stem.rfind('/') == std::string::npos ? 0
                                                       : stem.rfind('/') + 1) +
      ".v";
  DIR* dir = opendir(directory.c_str());
  if (!dir) {
    return copies;
  }
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the stream is local to this call
  while (struct dirent* entry = readdir(dir)) {
    std::string name = entry->d_name;
    if (name.size() <= prefix.size() + 3 ||
        name.compare(0, prefix.size(), prefix) != 0 ||
        name.compare(name.size() - 3, 3, ".db") != 0) {
      continue;
    }
    std::string digits =
        name.substr(prefix.size(), name.size() - prefix.size() - 3);
    if (digits.empty() || digits.size() > 9 ||
        !std::all_of(digits.begin(), digits.end(),
                     [](char c) { return c >= '0' && c <= '9'; })) {
      continue;
    }
    copies.emplace_back(std::stoll(digits),
                        copy_path(path, std::stoll(digits)));
  }
  closedir(dir);
  std::sort(copies.begin(), copies.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  return copies;
}

enum class Access {
  READ_ONLY,       // checking; nothing is written, no journal file appears
  WRITE,           // the database: write-ahead logging
  WRITE_ROLLBACK,  // a copy in use after a rollback: keeps a rollback journal,
                   // so it stays readable without -wal or -shm files
};

// Opens an existing database, checks it and sets the durability settings.
// Nothing is written before the check passes.
sqlite3* open_database(const std::string& path, Access access,
                       std::string& error) {
  sqlite3* db = nullptr;
  int flags = access == Access::READ_ONLY ? SQLITE_OPEN_READONLY
                                          : SQLITE_OPEN_READWRITE;
  if (sqlite3_open_v2(path.c_str(), &db, flags, nullptr) != SQLITE_OK) {
    fail(db, error, "opening");
    sqlite3_close(db);
    return nullptr;
  }
  // SQLite opens a file it cannot write read-only without saying so; every
  // write would then fail.
  if (access != Access::READ_ONLY && sqlite3_db_readonly(db, "main") != 0) {
    error = "the file is read-only";
    sqlite3_close(db);
    return nullptr;
  }
  sqlite3_busy_timeout(db, 1000);
  std::string result;
  if (!pragma_text(db, "PRAGMA quick_check", result, error)) {
    sqlite3_close(db);
    return nullptr;
  }
  if (result != "ok") {
    error = "integrity check failed: " + result;
    sqlite3_close(db);
    return nullptr;
  }
  if (access == Access::READ_ONLY) {
    return db;
  }
  const char* wanted = access == Access::WRITE ? "wal" : "delete";
  std::string mode;
  if (!pragma_text(db,
                   access == Access::WRITE ? "PRAGMA journal_mode = WAL"
                                           : "PRAGMA journal_mode = DELETE",
                   mode, error) ||
      mode != wanted ||
      !exec(db, "PRAGMA synchronous = FULL; PRAGMA foreign_keys = ON", error)) {
    if (error.empty()) {
      error = std::string("cannot set journal mode ") + wanted;
    }
    sqlite3_close(db);
    return nullptr;
  }
  return db;
}

// Writes a complete copy of db to target, replacing any file there.
bool copy_database(sqlite3* db, const std::string& target, std::string& error) {
  std::string temporary = target + ".tmp";
  unlink(temporary.c_str());
  Statement stmt(db, "VACUUM INTO ?");
  if (!stmt) {
    return fail(db, error, "copying to " + target);
  }
  sqlite3_bind_text(stmt.get(), 1, temporary.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    fail(db, error, "copying to " + target);
    unlink(temporary.c_str());
    return false;
  }
  // A copy keeps a rollback journal, so that it can be checked read-only.
  sqlite3* copy = nullptr;
  std::string mode;
  bool ok = sqlite3_open_v2(temporary.c_str(), &copy, SQLITE_OPEN_READWRITE,
                            nullptr) == SQLITE_OK &&
            pragma_text(copy, "PRAGMA journal_mode = DELETE", mode, error) &&
            mode == "delete";
  if (!ok && error.empty()) {
    fail(copy, error, "preparing " + temporary);
  }
  sqlite3_close(copy);
  if (!ok || !sync_path(temporary, false, error)) {
    unlink(temporary.c_str());
    return false;
  }
  if (rename(temporary.c_str(), target.c_str()) != 0) {
    error =
        "renaming " + temporary + ": " + std::generic_category().message(errno);
    unlink(temporary.c_str());
    return false;
  }
  return sync_path(directory_of(target), true, error);
}

bool steps_are_additive(const ToolDatabaseSchema& schema, long long from) {
  for (const auto& step : schema.migrations) {
    if (step.to_version > from && step.to_version <= schema.version &&
        step.breaking) {
      return false;
    }
  }
  return true;
}

// Migrates db, at the given schema version, forward to schema.version. A
// breaking step is preceded by a copy to path's <name>.v<N>.db, unless
// copies are not wanted (a database that is itself a copy).
bool migrate(sqlite3* db, const std::string& path, long long from,
             const ToolDatabaseSchema& schema, bool make_copies,
             std::string& error) {
  for (const auto& step : schema.migrations) {
    if (step.to_version <= from || step.to_version > schema.version) {
      continue;
    }
    if (step.breaking && make_copies &&
        !copy_database(db, copy_path(path, step.to_version - 1), error)) {
      return false;
    }
    // The way SQLite documents for changing a schema: foreign keys off
    // outside the transaction, so a step may rebuild a table that others
    // reference, and checked before the commit.
    std::string version = std::to_string(step.to_version);
    bool ok =
        exec(db, "PRAGMA foreign_keys = OFF", error) &&
        exec(db, "BEGIN IMMEDIATE", error) && exec(db, step.sql, error) &&
        meta_set(db, "schema_version", version, error) &&
        (!step.breaking || meta_set(db, "min_reader_version", version, error));
    if (ok) {
      Statement check(db, "PRAGMA foreign_key_check");
      int rc = check ? sqlite3_step(check.get()) : SQLITE_ERROR;
      if (rc == SQLITE_ROW) {
        const unsigned char* table = sqlite3_column_text(check.get(), 0);
        error = std::string("foreign key violation in table ") +
                (table ? reinterpret_cast<const char*>(table) : "?");
        ok = false;
      } else if (rc != SQLITE_DONE) {
        ok = fail(db, error, "checking foreign keys");
      }
    }
    ok = ok && exec(db, "COMMIT", error);
    if (!ok) {
      std::string ignored;
      exec(db, "ROLLBACK", ignored);
    }
    std::string on_error;
    if (!exec(db, "PRAGMA foreign_keys = ON", on_error) && ok) {
      error = on_error;
      ok = false;
    }
    if (!ok) {
      error.insert(0, "migrating to schema version " + version + ": ");
      return false;
    }
  }
  return true;
}

struct Copy {
  long long version;  // the N of <name>.v<N>.db
  std::string path;
  Versions versions;
};

// The copies that open read-only and pass their check, newest version
// first. Copies that cannot be read are skipped.
std::vector<Copy> readable_copies(const std::string& path) {
  std::vector<Copy> copies;
  for (const auto& [version, copy_file] : find_copies(path)) {
    std::string error;
    Copy copy{version, copy_file, {}};
    sqlite3* db = open_database(copy_file, Access::READ_ONLY, error);
    if (db && read_versions(db, copy.versions, error)) {
      copies.push_back(copy);
    }
    sqlite3_close(db);
  }
  return copies;
}

// Replaces the contents of the open database db with those of source,
// inside SQLite's locking, as one transaction.
bool restore_from(sqlite3* db, const std::string& source, std::string& error) {
  sqlite3* src = open_database(source, Access::READ_ONLY, error);
  if (!src) {
    return false;
  }
  sqlite3_backup* backup = sqlite3_backup_init(db, "main", src, "main");
  bool ok = backup && sqlite3_backup_step(backup, -1) == SQLITE_DONE;
  ok = sqlite3_backup_finish(backup) == SQLITE_OK && ok;
  if (!ok) {
    fail(db, error, "restoring from " + source);
  }
  sqlite3_close(src);
  std::string mode;
  return ok && pragma_text(db, "PRAGMA journal_mode = WAL", mode, error) &&
         mode == "wal";
}

void bind_tool(sqlite3_stmt* stmt, const ToolDatabaseTool& tool) {
  const ToolDatabaseAxes* axes_list[] = {&tool.offset, &tool.wear};
  int column = 1;
  if (tool.pocket_no == 0) {
    sqlite3_bind_null(stmt, column++);
  } else {
    sqlite3_bind_int(stmt, column++, tool.pocket_no);
  }
  for (const ToolDatabaseAxes* axes : axes_list) {
    const double values[] = {axes->x, axes->y, axes->z, axes->a, axes->b,
                             axes->c, axes->u, axes->v, axes->w};
    for (double value : values) {
      sqlite3_bind_double(stmt, column++, value);
    }
  }
  sqlite3_bind_double(stmt, column++, tool.diameter);
  sqlite3_bind_double(stmt, column++, tool.front_angle);
  sqlite3_bind_double(stmt, column++, tool.back_angle);
  sqlite3_bind_int(stmt, column++, tool.orientation);
  sqlite3_bind_text(stmt, column++, tool.comment.data(),
                    static_cast<int>(tool.comment.size()), SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, column, tool.tool_no);
}

void read_axes(sqlite3_stmt* stmt, int column, ToolDatabaseAxes& axes) {
  double* values[] = {&axes.x, &axes.y, &axes.z, &axes.a, &axes.b,
                      &axes.c, &axes.u, &axes.v, &axes.w};
  for (double* value : values) {
    *value = sqlite3_column_double(stmt, column++);
  }
}

bool put_tool(sqlite3* db, const ToolDatabaseTool& tool, std::string& error) {
  std::string columns = kToolColumns;
  std::string assignments;
  for (size_t start = 0; start < columns.size();) {
    size_t end = columns.find(", ", start);
    std::string name = columns.substr(
        start, end == std::string::npos ? std::string::npos : end - start);
    assignments += (assignments.empty() ? "" : ", ") + name + " = ?";
    start = end == std::string::npos ? columns.size() : end + 2;
  }
  Statement update(db,
                   "UPDATE tools SET " + assignments + " WHERE tool_no = ?");
  if (!update) {
    return fail(db, error, "updating tool " + std::to_string(tool.tool_no));
  }
  bind_tool(update.get(), tool);
  if (sqlite3_step(update.get()) != SQLITE_DONE) {
    return fail(db, error, "updating tool " + std::to_string(tool.tool_no));
  }
  if (sqlite3_changes(db) > 0) {
    return true;
  }
  std::string placeholders;
  for (int i = 0; i <= kToolColumnCount; i++) {
    placeholders += i ? ", ?" : "?";
  }
  Statement insert(db, "INSERT INTO tools (" + columns + ", tool_no) VALUES (" +
                           placeholders + ")");
  if (!insert) {
    return fail(db, error, "adding tool " + std::to_string(tool.tool_no));
  }
  bind_tool(insert.get(), tool);
  if (sqlite3_step(insert.get()) != SQLITE_DONE) {
    return fail(db, error, "adding tool " + std::to_string(tool.tool_no));
  }
  return true;
}

bool set_loaded_tool(sqlite3* db, int toolno, std::string& error) {
  if (toolno == 0) {
    return exec(db, "UPDATE spindle SET tool_id = NULL WHERE id = 1", error);
  }
  Statement stmt(
      db,
      "UPDATE spindle SET tool_id = "
      "(SELECT tool_id FROM tools WHERE tool_no = ?1) "
      "WHERE id = 1 AND EXISTS (SELECT 1 FROM tools WHERE tool_no = ?1)");
  if (!stmt) {
    return fail(db, error, "setting the loaded tool");
  }
  sqlite3_bind_int(stmt.get(), 1, toolno);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    return fail(db, error, "setting the loaded tool");
  }
  if (sqlite3_changes(db) == 0) {
    error = "tool " + std::to_string(toolno) + " does not exist";
    return false;
  }
  return true;
}

bool remove_tool(sqlite3* db, int toolno, std::string& error) {
  Statement stmt(db, "DELETE FROM tools WHERE tool_no = ?");
  if (!stmt) {
    return fail(db, error, "removing tool " + std::to_string(toolno));
  }
  sqlite3_bind_int(stmt.get(), 1, toolno);
  if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
    return fail(db, error, "removing tool " + std::to_string(toolno));
  }
  if (sqlite3_changes(db) == 0) {
    error = "tool " + std::to_string(toolno) + " does not exist";
    return false;
  }
  return true;
}

}  // namespace

const ToolDatabaseSchema& tool_database_schema() {
  static const ToolDatabaseSchema schema{1, {}};
  return schema;
}

ToolDatabase::~ToolDatabase() { close(); }

void ToolDatabase::close() {
  sqlite3_close(db_);
  db_ = nullptr;
  file_.clear();
  fallback_sequence_ = 0;
}

ToolDatabase::OpenResult ToolDatabase::open(const std::string& path,
                                            std::string& message,
                                            const ToolDatabaseSchema& schema) {
  close();
  message.clear();
  if (!file_exists(path)) {
    return OpenResult::MISSING;
  }

  // Read the version numbers without writing anything: the database may
  // belong to a newer version.
  std::string error;
  Versions versions;
  sqlite3* db = open_database(path, Access::READ_ONLY, error);
  bool readable = db && read_versions(db, versions, error);
  sqlite3_close(db);
  if (!readable) {
    message = "tool database " + path + " cannot be used (" + error +
              "); it is left as it is";
    return OpenResult::REFUSED;
  }
  std::vector<Copy> copies = readable_copies(path);

  if (versions.min_reader > schema.version) {
    for (const Copy& copy : copies) {
      if (copy.versions.min_reader > schema.version ||
          !steps_are_additive(schema, copy.versions.schema)) {
        continue;
      }
      error.clear();
      sqlite3* copy_db =
          open_database(copy.path, Access::WRITE_ROLLBACK, error);
      if (!copy_db || !migrate(copy_db, copy.path, copy.versions.schema, schema,
                               false, error)) {
        sqlite3_close(copy_db);
        continue;
      }
      // This copy's writes come after every rollback write so far,
      // unless it already holds the latest one.
      long long latest = versions.rollback_sequence;
      for (const Copy& other : copies) {
        if (other.path != copy.path) {
          latest = std::max(latest, other.versions.rollback_sequence);
        }
      }
      db_ = copy_db;
      file_ = copy.path;
      fallback_sequence_ =
          std::max(copy.versions.rollback_sequence, latest + 1);
      message = "tool database " + path +
                " was written by a newer version; using " + copy.path +
                " from before that upgrade, without the tool edits made since";
      return OpenResult::FALLBACK;
    }
    message = "tool database " + path +
              " was written by a newer version (schema " +
              std::to_string(versions.schema) +
              ") and no copy this version can read exists";
    return OpenResult::REFUSED;
  }

  db = open_database(path, Access::WRITE, error);
  if (!db) {
    message = "tool database " + path + " cannot be used (" + error + ")";
    return OpenResult::REFUSED;
  }

  // Last written wins: the copy with the latest rollback write replaces the
  // database, if the database has not restored that write already. The
  // copy's meta carries its sequence, so the restore records itself.
  const Copy* latest = nullptr;
  for (const Copy& copy : copies) {
    if (copy.versions.min_reader <= schema.version &&
        copy.versions.schema <= schema.version &&
        (!latest || copy.versions.rollback_sequence >
                        latest->versions.rollback_sequence)) {
      latest = &copy;
    }
  }
  bool restored = false;
  if (latest &&
      latest->versions.rollback_sequence > versions.rollback_sequence) {
    long long main_generation = 0, generation = 0;
    error.clear();
    bool ok =
        meta_int(db, "generation", main_generation, error) &&
        copy_database(db, superseded_path(path), error) &&
        restore_from(db, latest->path, error) &&
        read_versions(db, versions, error) &&
        meta_int(db, "generation", generation, error) &&
        // Never reuse a generation the database has already had.
        meta_set(db, "generation",
                 std::to_string(std::max(generation, main_generation) + 1),
                 error);
    if (!ok) {
      sqlite3_close(db);
      message = "tool database " + path + " could not be restored from " +
                latest->path + " (" + error + ")";
      return OpenResult::REFUSED;
    }
    restored = true;
    message =
        "tool database " + path + " was replaced by " + latest->path +
        ", which was edited after a rollback; the tool edits made before the "
        "rollback were set aside in " +
        superseded_path(path);
  }

  if (versions.schema < schema.version &&
      !migrate(db, path, versions.schema, schema, true, error)) {
    sqlite3_close(db);
    message = "tool database " + path + " cannot be used (" + error + ")";
    return OpenResult::REFUSED;
  }
  db_ = db;
  file_ = path;
  return restored ? OpenResult::RESTORED : OpenResult::OPENED;
}

bool ToolDatabase::create(const std::string& path,
                          const ToolDatabaseContents& initial,
                          const std::string& imported_from, std::string& error,
                          const ToolDatabaseSchema& schema) {
  close();
  if (file_exists(path)) {
    error = path + " already exists";
    return false;
  }
  // Copies left from an earlier database are never restored over this
  // one: it starts at the latest rollback write any of them holds.
  long long latest = 0;
  for (const Copy& copy : readable_copies(path)) {
    latest = std::max(latest, copy.versions.rollback_sequence);
  }
  std::string temporary = path + ".new";
  unlink(temporary.c_str());
  sqlite3* db = nullptr;
  bool ok = sqlite3_open_v2(temporary.c_str(), &db,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                            nullptr) == SQLITE_OK;
  if (!ok) {
    fail(db, error, "creating " + temporary);
  }
  ok = ok && exec(db, "PRAGMA foreign_keys = ON; BEGIN IMMEDIATE", error) &&
       exec(db, kSchemaV1, error) &&
       (imported_from.empty() ||
        meta_set(db, "imported_from", imported_from, error)) &&
       (latest == 0 ||
        meta_set(db, "rollback_sequence", std::to_string(latest), error));
  for (const auto& tool : initial.tools) {
    ok = ok && put_tool(db, tool, error);
  }
  ok = ok && set_loaded_tool(db, initial.loaded_tool, error) &&
       exec(db, "COMMIT", error) &&
       migrate(db, temporary, 1, schema, false, error);
  sqlite3_close(db);
  ok = ok && sync_path(temporary, false, error);
  // link() does not replace a file that appeared meanwhile.
  if (ok && link(temporary.c_str(), path.c_str()) != 0) {
    error = "creating " + path + ": " + std::generic_category().message(errno);
    ok = false;
  }
  unlink(temporary.c_str());
  ok = ok && sync_path(directory_of(path), true, error);
  if (!ok) {
    return false;
  }
  // Only the file just written is opened; no copy is consulted.
  db_ = open_database(path, Access::WRITE, error);
  if (!db_) {
    return false;
  }
  file_ = path;
  return true;
}

bool ToolDatabase::read(ToolDatabaseContents& contents,
                        std::string& error) const {
  if (!db_) {
    error = "the tool database is not open";
    return false;
  }
  if (!exec(db_, "BEGIN", error)) {
    return false;
  }
  contents = ToolDatabaseContents{};
  bool ok = meta_int(db_, "generation", contents.generation, error);
  Statement tools(db_, std::string("SELECT tool_no, ") + kToolColumns +
                           " FROM tools ORDER BY tool_no");
  if (ok && !tools) {
    ok = fail(db_, error, "reading tools");
  }
  int rc = SQLITE_DONE;
  while (ok && (rc = sqlite3_step(tools.get())) == SQLITE_ROW) {
    ToolDatabaseTool tool;
    sqlite3_stmt* row = tools.get();
    tool.tool_no = sqlite3_column_int(row, 0);
    tool.pocket_no = sqlite3_column_type(row, 1) == SQLITE_NULL
                         ? 0
                         : sqlite3_column_int(row, 1);
    read_axes(row, 2, tool.offset);
    read_axes(row, 11, tool.wear);
    tool.diameter = sqlite3_column_double(row, 20);
    tool.front_angle = sqlite3_column_double(row, 21);
    tool.back_angle = sqlite3_column_double(row, 22);
    tool.orientation = sqlite3_column_int(row, 23);
    const unsigned char* comment = sqlite3_column_text(row, 24);
    tool.comment = comment ? reinterpret_cast<const char*>(comment) : "";
    contents.tools.push_back(tool);
  }
  if (ok && rc != SQLITE_DONE) {
    ok = fail(db_, error, "reading tools");
  }
  Statement spindle(
      db_,
      "SELECT tools.tool_no FROM spindle "
      "JOIN tools ON tools.tool_id = spindle.tool_id WHERE spindle.id = 1");
  if (ok && !spindle) {
    ok = fail(db_, error, "reading the loaded tool");
  }
  if (ok) {
    rc = sqlite3_step(spindle.get());
    if (rc == SQLITE_ROW) {
      contents.loaded_tool = sqlite3_column_int(spindle.get(), 0);
    } else if (rc != SQLITE_DONE) {
      ok = fail(db_, error, "reading the loaded tool");
    }
  }
  std::string ignored;
  exec(db_, "COMMIT", ignored);
  return ok;
}

bool ToolDatabase::write(const ToolDatabaseWrite& changes, std::string& error) {
  if (!db_) {
    error = "the tool database is not open";
    return false;
  }
  if (!exec(db_, "BEGIN IMMEDIATE", error)) {
    return false;
  }
  bool ok = true;
  for (const auto& tool : changes.put) {
    ok = ok && put_tool(db_, tool, error);
  }
  ok = ok && (!changes.loaded_tool ||
              set_loaded_tool(db_, *changes.loaded_tool, error));
  for (int toolno : changes.remove) {
    ok = ok && remove_tool(db_, toolno, error);
  }
  long long generation = 0;
  ok = ok && meta_int(db_, "generation", generation, error) &&
       meta_set(db_, "generation", std::to_string(generation + 1), error) &&
       (fallback_sequence_ == 0 ||
        meta_set(db_, "rollback_sequence", std::to_string(fallback_sequence_),
                 error)) &&
       exec(db_, "COMMIT", error);
  if (!ok) {
    std::string ignored;
    exec(db_, "ROLLBACK", ignored);
  }
  return ok;
}
