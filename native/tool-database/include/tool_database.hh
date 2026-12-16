/*
** Tool data storage in an SQLite database.
**
** One writer opens the database, checks it, migrates it to the schema version
** it was built with, and commits every change in one transaction. The rules
** that keep a database usable across a system rollback to an older build are
** in docs/tool-database-design.md of linuxcnc-ctrl; in short:
**
** - meta holds schema_version (what wrote it) and min_reader_version (the
**   oldest schema whose build can still use it).
** - An additive migration raises schema_version only. A breaking one first
**   copies the database to <name>.v<N>.db, N being the version it leaves,
**   and raises min_reader_version.
** - A build that cannot read the database uses the newest copy it can read.
**   Its writes record in that copy a rollback sequence one above the highest
**   in the database and every copy. A build that can read the database
**   restores the copy with the highest sequence if it is above the
**   database's own: the database is first copied to <name>.superseded.db,
**   then takes the copy's contents, sequence included, in one transaction,
**   and is migrated. A restore therefore happens once, even across a crash.
**
** <name> is the database path without a trailing ".db".
**
** Other processes may open the database only read-only through SQLite.
** Every change to the file, a restore included, goes through the writer's
** SQLite connection; the file is never replaced or renamed while in use.
** Copies keep a rollback journal and are checked read-only.
**
** This program is free software; you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation; either version 2 of the License, or
** (at your option) any later version.
*/
#ifndef TOOL_DATABASE_HH
#define TOOL_DATABASE_HH

#include <optional>
#include <string>
#include <vector>

struct sqlite3;

// One step of the schema history, from to_version - 1 to to_version.
struct ToolDatabaseMigration {
  int to_version;
  // Changes what existing data means. Older builds can no longer read the
  // result, so the database is copied first.
  bool breaking;
  const char* sql;
};

struct ToolDatabaseSchema {
  int version;  // the version this build reads and writes
  // Steps to versions 2 .. version, in order.
  std::vector<ToolDatabaseMigration> migrations;
};

// The schema this build uses.
const ToolDatabaseSchema& tool_database_schema();

// The nine axes of an offset.
struct ToolDatabaseAxes {
  double x = 0, y = 0, z = 0, a = 0, b = 0, c = 0, u = 0, v = 0, w = 0;
};

// One row of the tools table.
struct ToolDatabaseTool {
  int tool_no = 0;
  int pocket_no = 0;  // 0 means the tool has no pocket
  ToolDatabaseAxes offset;
  ToolDatabaseAxes wear;
  double diameter = 0;
  double front_angle = 0;
  double back_angle = 0;
  int orientation = 0;
  std::string comment;  // under 40 bytes
};

struct ToolDatabaseContents {
  // Ordered by tool number.
  std::vector<ToolDatabaseTool> tools;
  int loaded_tool = 0;       // tool number in the spindle, 0 for none
  long long generation = 0;  // incremented by every commit
};

// Changes committed together. Puts insert or update by tool number; then
// the loaded tool is set (0 unloads); then removals run.
struct ToolDatabaseWrite {
  std::vector<ToolDatabaseTool> put;
  std::optional<int> loaded_tool;
  std::vector<int> remove;
};

class ToolDatabase {
 public:
  enum class OpenResult {
    OPENED,    // the database at the path
    FALLBACK,  // a copy from before an upgrade; the message says which
    RESTORED,  // a copy edited after a rollback replaced the database;
               // the message says where the replaced one was set aside
    MISSING,   // there is no file at the path
    REFUSED,   // the database cannot be used; the message says why
  };

  ToolDatabase() = default;
  ~ToolDatabase();
  ToolDatabase(const ToolDatabase&) = delete;
  ToolDatabase& operator=(const ToolDatabase&) = delete;

  // A database that fails to open or to pass its check is left as it is,
  // never repaired or recreated. FALLBACK and RESTORED messages are meant
  // for the operator and apply at every start.
  OpenResult open(const std::string& path, std::string& message,
                  const ToolDatabaseSchema& schema = tool_database_schema());

  // Creates a database at a path where no file exists, with the given
  // tools and loaded tool, and opens it. The file appears complete or not
  // at all. Copies left beside it are never restored over it.
  // imported_from names the source of the tools, if any.
  bool create(const std::string& path, const ToolDatabaseContents& initial,
              const std::string& imported_from, std::string& error,
              const ToolDatabaseSchema& schema = tool_database_schema());

  bool is_open() const { return db_ != nullptr; }
  // The file in use, which is a copy after FALLBACK.
  const std::string& file() const { return file_; }

  // A consistent read of the whole contents.
  bool read(ToolDatabaseContents& contents, std::string& error) const;
  // All or nothing: on failure nothing is changed.
  bool write(const ToolDatabaseWrite& changes, std::string& error);

  void close();

 private:
  sqlite3* db_ = nullptr;
  std::string file_;
  // While a copy is in use after a rollback: the sequence its writes record.
  long long fallback_sequence_ = 0;
};

#endif
