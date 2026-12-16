// Exercises the tool database storage module against real files in a new
// temporary directory, or in the directory given as the only argument.
// Prints failures and exits non-zero.
#include "tool_database.hh"

#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

int failures = 0;

#define CHECK(condition)                                                   \
  do {                                                                     \
    if (!(condition)) {                                                    \
      fprintf(stderr, "%s:%d: %s: check failed: %s\n", __FILE__, __LINE__, \
              test_name, #condition);                                      \
      failures++;                                                          \
    }                                                                      \
  } while (0)

const char* test_name = "";
std::string root;
std::string dir;
using Result = ToolDatabase::OpenResult;

// A build whose version 2 adds a column.
const ToolDatabaseSchema additive2{
    2,
    {{2, false,
      "ALTER TABLE tools ADD COLUMN extra TEXT NOT NULL DEFAULT ''"}}};
// A build whose version 2 changes what pocket numbers mean.
const ToolDatabaseSchema breaking2{
    2, {{2, true, "UPDATE tools SET pocket_no = NULL"}}};
// A build with two breaking steps.
const ToolDatabaseSchema breaking3{
    3,
    {{2, true, "UPDATE tools SET pocket_no = NULL"},
     {3, true, "UPDATE tools SET comment = 'v3'"}}};

// A build whose version 2 rebuilds the tools table, which the spindle
// references, the way SQLite documents for schema changes.
const ToolDatabaseSchema rebuild2{2, {{2, true, R"SQL(
CREATE TABLE tools_new (
    tool_id INTEGER PRIMARY KEY,
    tool_no INTEGER NOT NULL UNIQUE CHECK (tool_no >= 1),
    pocket_no INTEGER,
    offset_x REAL NOT NULL DEFAULT 0, offset_y REAL NOT NULL DEFAULT 0,
    offset_z REAL NOT NULL DEFAULT 0, offset_a REAL NOT NULL DEFAULT 0,
    offset_b REAL NOT NULL DEFAULT 0, offset_c REAL NOT NULL DEFAULT 0,
    offset_u REAL NOT NULL DEFAULT 0, offset_v REAL NOT NULL DEFAULT 0,
    offset_w REAL NOT NULL DEFAULT 0,
    wear_x REAL NOT NULL DEFAULT 0, wear_y REAL NOT NULL DEFAULT 0,
    wear_z REAL NOT NULL DEFAULT 0, wear_a REAL NOT NULL DEFAULT 0,
    wear_b REAL NOT NULL DEFAULT 0, wear_c REAL NOT NULL DEFAULT 0,
    wear_u REAL NOT NULL DEFAULT 0, wear_v REAL NOT NULL DEFAULT 0,
    wear_w REAL NOT NULL DEFAULT 0,
    diameter REAL NOT NULL DEFAULT 0, front_angle REAL NOT NULL DEFAULT 0,
    back_angle REAL NOT NULL DEFAULT 0, orientation INTEGER NOT NULL DEFAULT 0,
    comment TEXT NOT NULL DEFAULT '',
    extra INTEGER NOT NULL DEFAULT 0
);
INSERT INTO tools_new SELECT *, 0 FROM tools;
DROP TABLE tools;
ALTER TABLE tools_new RENAME TO tools;
)SQL"}}};
// A build whose version 2 leaves the spindle pointing at a missing tool.
const ToolDatabaseSchema dangling2{2, {{2, true, "DELETE FROM tools"}}};

void start(const char* name) {
  test_name = name;
  dir = root + "/" + name;
  mkdir(dir.c_str(), 0755);
}

std::string db_path() { return dir + "/tools.db"; }

bool exists(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0;
}

std::string file_bytes(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

ToolDatabaseTool tool(int tool_no, int pocket_no, double z,
                      const char* comment) {
  ToolDatabaseTool t;
  t.tool_no = tool_no;
  t.pocket_no = pocket_no;
  t.offset.z = z;
  t.offset.x = z / 2;
  t.offset.w = -z;
  t.wear.z = -0.01 * tool_no;
  t.wear.u = 0.5;
  t.diameter = 3.0 * tool_no;
  t.front_angle = 30;
  t.back_angle = 60;
  t.orientation = 2;
  t.comment = comment;
  return t;
}

bool same_tool(const ToolDatabaseTool& a, const ToolDatabaseTool& b) {
  return a.tool_no == b.tool_no && a.pocket_no == b.pocket_no &&
         a.offset.x == b.offset.x && a.offset.z == b.offset.z &&
         a.offset.w == b.offset.w && a.wear.z == b.wear.z &&
         a.wear.u == b.wear.u && a.diameter == b.diameter &&
         a.front_angle == b.front_angle && a.back_angle == b.back_angle &&
         a.orientation == b.orientation && a.comment == b.comment;
}

ToolDatabaseContents read_all(const ToolDatabase& db) {
  ToolDatabaseContents contents;
  std::string error;
  if (!db.read(contents, error)) {
    fprintf(stderr, "%s: read failed: %s\n", test_name, error.c_str());
    failures++;
  }
  return contents;
}

const ToolDatabaseTool* find(const ToolDatabaseContents& contents,
                             int tool_no) {
  for (const auto& t : contents.tools) {
    if (t.tool_no == tool_no) {
      return &t;
    }
  }
  return nullptr;
}

// A version 1 database with tools 1 (pocket 3) and 2, tool 1 loaded.
void create_v1(ToolDatabase& db) {
  ToolDatabaseContents initial;
  initial.tools = {tool(1, 3, 10, "drill"), tool(2, 0, 20, "")};
  initial.loaded_tool = 1;
  std::string error;
  if (!db.create(db_path(), initial, "tool.tbl", error)) {
    fprintf(stderr, "%s: create failed: %s\n", test_name, error.c_str());
    failures++;
  }
}

bool put(ToolDatabase& db, const ToolDatabaseTool& t) {
  ToolDatabaseWrite change;
  change.put = {t};
  std::string error;
  return db.write(change, error);
}

// Runs a query that returns one text value, outside the module.
std::string query(const std::string& path, const char* sql) {
  sqlite3* raw = nullptr;
  std::string value = "<none>";
  if (sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr) ==
      SQLITE_OK) {
    sqlite3_stmt* stmt = nullptr;
    int rc = sqlite3_prepare_v2(raw, sql, -1, &stmt, nullptr) == SQLITE_OK
                 ? sqlite3_step(stmt)
                 : SQLITE_ERROR;
    if (rc == SQLITE_ROW && sqlite3_column_text(stmt, 0)) {
      value = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    } else if (rc != SQLITE_DONE) {
      value = std::string("<error: ") + sqlite3_errmsg(raw) + ">";
    }
    sqlite3_finalize(stmt);
  }
  sqlite3_close(raw);
  return value;
}

void test_create_read_write() {
  start("create-read-write");
  ToolDatabase db;
  std::string message, error;
  CHECK(db.open(db_path(), message) == Result::MISSING);
  CHECK(!exists(db_path()));

  create_v1(db);
  ToolDatabaseContents contents = read_all(db);
  CHECK(contents.tools.size() == 2);
  CHECK(find(contents, 1) &&
        same_tool(*find(contents, 1), tool(1, 3, 10, "drill")));
  CHECK(find(contents, 2) && same_tool(*find(contents, 2), tool(2, 0, 20, "")));
  CHECK(contents.loaded_tool == 1);
  CHECK(contents.generation == 0);

  ToolDatabaseWrite change;
  change.put = {tool(2, 4, 21, "reamer"), tool(5, 0, 50, "new")};
  change.loaded_tool = 5;
  change.remove = {1};
  CHECK(db.write(change, error));
  db.close();

  CHECK(db.open(db_path(), message) == Result::OPENED);
  contents = read_all(db);
  CHECK(contents.tools.size() == 2);
  CHECK(find(contents, 2) &&
        same_tool(*find(contents, 2), tool(2, 4, 21, "reamer")));
  CHECK(find(contents, 5) &&
        same_tool(*find(contents, 5), tool(5, 0, 50, "new")));
  CHECK(contents.loaded_tool == 5);
  CHECK(contents.generation == 1);

  // A refused change applies nothing.
  ToolDatabaseWrite refused;
  refused.put = {tool(7, 0, 70, "")};
  refused.remove = {9};
  CHECK(!db.write(refused, error));
  ToolDatabaseWrite loaded_removed;
  loaded_removed.remove = {5};
  CHECK(!db.write(loaded_removed, error));
  ToolDatabaseWrite unknown_loaded;
  unknown_loaded.loaded_tool = 8;
  CHECK(!db.write(unknown_loaded, error));
  // The comment limit is in bytes: 20 two-byte characters are 40 bytes.
  std::string multibyte;
  for (int i = 0; i < 20; i++) {
    multibyte += "\xc5\xbc";
  }
  CHECK(!put(db, tool(2, 4, 21, multibyte.c_str())));
  contents = read_all(db);
  CHECK(contents.tools.size() == 2 && !find(contents, 7));
  CHECK(contents.loaded_tool == 5);
  CHECK(contents.generation == 1);

  ToolDatabase other;
  CHECK(!other.create(db_path(), ToolDatabaseContents{}, "", error));
  CHECK(read_all(db).tools.size() == 2);
}

void test_refuses_damaged_database() {
  start("damaged");
  {
    std::ofstream(db_path(), std::ios::binary) << std::string(8192, 'x');
    std::string before = file_bytes(db_path());
    ToolDatabase db;
    std::string message;
    CHECK(db.open(db_path(), message) == Result::REFUSED);
    CHECK(message.find(db_path()) != std::string::npos);
    CHECK(!db.is_open());
    CHECK(!put(db, tool(1, 0, 1, "")));
    CHECK(file_bytes(db_path()) == before);
  }
  {
    unlink(db_path().c_str());
    ToolDatabase db;
    create_v1(db);
    for (int i = 10; i < 400; i++) {
      put(db, tool(i, 0, i, "filler comment to make pages"));
    }
    db.close();
    // Damage the root page of the tools table only, so the file still
    // opens and its version numbers still read.
    long page_size = std::stol(query(db_path(), "PRAGMA page_size"));
    long root = std::stol(query(
        db_path(), "SELECT rootpage FROM sqlite_master WHERE name = 'tools'"));
    std::string bytes = file_bytes(db_path());
    for (long i = (root - 1) * page_size; i < root * page_size; i++) {
      bytes[i] = static_cast<char>(0xff);
    }
    std::ofstream(db_path(), std::ios::binary | std::ios::trunc) << bytes;
    CHECK(query(db_path(),
                "SELECT value FROM meta WHERE key = 'schema_version'") == "1");
    std::string message;
    CHECK(db.open(db_path(), message) == Result::REFUSED);
    CHECK(file_bytes(db_path()) == bytes);
  }
}

void test_refuses_read_only_database() {
  start("read-only");
  ToolDatabase db;
  create_v1(db);
  db.close();
  chmod(db_path().c_str(), 0444);
  if (::access(db_path().c_str(), W_OK) == 0) {
    fprintf(stderr, "%s: skipped: the file stays writable for this user\n",
            test_name);
    return;
  }
  std::string message;
  CHECK(db.open(db_path(), message) == Result::REFUSED);
  CHECK(message.find("read-only") != std::string::npos);
  CHECK(!db.is_open());
}

void test_additive_migration_stays_readable() {
  start("additive");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();

  CHECK(db.open(db_path(), message, additive2) == Result::OPENED);
  CHECK(find(read_all(db), 1) &&
        same_tool(*find(read_all(db), 1), tool(1, 3, 10, "drill")));
  db.close();
  CHECK(!exists(dir + "/tools.v1.db"));
  CHECK(query(db_path(), "UPDATE tools SET extra = 'kept' WHERE tool_no = 1") ==
        "<none>");

  // The version 1 build still uses it, and keeps what it does not know.
  CHECK(db.open(db_path(), message) == Result::OPENED);
  CHECK(put(db, tool(1, 3, 11, "drill")));
  db.close();
  CHECK(db.open(db_path(), message, additive2) == Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 11);
  db.close();
  CHECK(query(db_path(), "SELECT extra FROM tools WHERE tool_no = 1") ==
        "kept");
  CHECK(query(db_path(),
              "SELECT value FROM meta WHERE key = 'schema_version'") == "2");
}

void test_breaking_migration_and_fallback() {
  start("breaking");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();

  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->pocket_no == 0);
  db.close();
  const std::string copy = dir + "/tools.v1.db";
  CHECK(exists(copy));
  // Checking a copy leaves it as it is.
  CHECK(!exists(copy + "-wal") && !exists(copy + "-shm"));

  // The version 1 build cannot read the database and uses the copy.
  std::string before = file_bytes(db_path());
  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  CHECK(db.file() == copy);
  CHECK(message.find(copy) != std::string::npos);
  CHECK(find(read_all(db), 1) &&
        same_tool(*find(read_all(db), 1), tool(1, 3, 10, "drill")));
  db.close();
  CHECK(file_bytes(db_path()) == before);

  unlink(copy.c_str());
  CHECK(db.open(db_path(), message) == Result::REFUSED);
  CHECK(!db.is_open());
}

void test_newest_readable_copy() {
  start("newest-copy");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, breaking3) == Result::OPENED);
  db.close();

  CHECK(db.open(db_path(), message, breaking2) == Result::FALLBACK);
  CHECK(db.file() == dir + "/tools.v2.db");
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->pocket_no == 0);
  db.close();
  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  CHECK(db.file() == dir + "/tools.v1.db");
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->pocket_no == 3);
}

void test_copy_edited_after_rollback_wins() {
  start("rollback-edited");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(put(db, tool(2, 0, 20, "before rollback")));
  db.close();

  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  CHECK(put(db, tool(1, 3, 99, "during rollback")));
  db.close();

  CHECK(db.open(db_path(), message, breaking2) == Result::RESTORED);
  const std::string superseded = dir + "/tools.superseded.db";
  CHECK(message.find(superseded) != std::string::npos);
  ToolDatabaseContents contents = read_all(db);
  CHECK(find(contents, 1) && find(contents, 1)->offset.z == 99);
  CHECK(find(contents, 1) && find(contents, 1)->pocket_no == 0);
  CHECK(find(contents, 2) && find(contents, 2)->comment == "");
  db.close();
  CHECK(db.open(superseded, message, breaking2) == Result::OPENED);
  CHECK(find(read_all(db), 2) &&
        find(read_all(db), 2)->comment == "before rollback");
  db.close();

  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 99);
}

void test_unedited_copy_does_not_win() {
  start("rollback-unedited");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(put(db, tool(2, 0, 20, "after upgrade")));
  db.close();

  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  db.close();

  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(find(read_all(db), 2) &&
        find(read_all(db), 2)->comment == "after upgrade");
  CHECK(!exists(dir + "/tools.superseded.db"));
}

void test_two_rollbacks_newest_write_wins() {
  start("rollback-twice");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, breaking3) == Result::OPENED);
  db.close();

  CHECK(db.open(db_path(), message, breaking2) == Result::FALLBACK);
  CHECK(put(db, tool(1, 0, 20, "")));
  db.close();
  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  CHECK(put(db, tool(1, 3, 30, "")));
  db.close();

  CHECK(db.open(db_path(), message, breaking3) == Result::RESTORED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 30);
  CHECK(put(db, tool(1, 0, 40, "")));
  db.close();
  CHECK(db.open(db_path(), message, breaking3) == Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 40);
  db.close();
  CHECK(db.open(dir + "/tools.superseded.db", message, breaking3) ==
        Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 10);
}

void test_failure_after_restore_does_not_restore_again() {
  start("restore-interrupted");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(put(db, tool(2, 0, 20, "before rollback")));
  db.close();
  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  CHECK(put(db, tool(1, 3, 99, "")));
  db.close();

  // The restore succeeds, then the migration after it fails: its copy
  // cannot be written.
  const std::string blocker = dir + "/tools.v1.db.tmp";
  mkdir(blocker.c_str(), 0755);
  CHECK(db.open(db_path(), message, breaking2) == Result::REFUSED);
  rmdir(blocker.c_str());

  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 99);
  db.close();
  CHECK(db.open(dir + "/tools.superseded.db", message, breaking2) ==
        Result::OPENED);
  CHECK(find(read_all(db), 2) &&
        find(read_all(db), 2)->comment == "before rollback");
}

void test_create_ignores_marked_copy() {
  start("create-beside-copy");
  ToolDatabase db;
  std::string message, error;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  db.close();
  CHECK(db.open(db_path(), message) == Result::FALLBACK);
  CHECK(put(db, tool(1, 3, 77, "")));
  db.close();
  unlink(db_path().c_str());

  ToolDatabaseContents initial;
  initial.tools = {tool(1, 0, 5, "")};
  CHECK(db.create(db_path(), initial, "", error, breaking2));
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 5);
  db.close();
  CHECK(db.open(db_path(), message, breaking2) == Result::OPENED);
  CHECK(find(read_all(db), 1) && find(read_all(db), 1)->offset.z == 5);
}

void test_migration_rebuilds_referenced_table() {
  start("rebuild");
  ToolDatabase db;
  std::string message;
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, rebuild2) == Result::OPENED);
  ToolDatabaseContents contents = read_all(db);
  CHECK(contents.loaded_tool == 1);
  CHECK(find(contents, 1) &&
        same_tool(*find(contents, 1), tool(1, 3, 10, "drill")));
  // The rebuilt table still protects the loaded tool.
  ToolDatabaseWrite remove_loaded;
  remove_loaded.remove = {1};
  std::string error;
  CHECK(!db.write(remove_loaded, error));
  db.close();

  // A step that leaves a dangling reference is refused and rolled back.
  start("dangling");
  create_v1(db);
  db.close();
  CHECK(db.open(db_path(), message, dangling2) == Result::REFUSED);
  CHECK(db.open(db_path(), message) == Result::OPENED);
  CHECK(read_all(db).loaded_tool == 1 && read_all(db).tools.size() == 2);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 2) {
    fprintf(stderr, "usage: %s [DIRECTORY]\n", argv[0]);
    return 2;
  }
  std::string temporary;
  if (argc == 2) {
    root = argv[1];
  } else {
    temporary =
        (std::filesystem::temp_directory_path() / "tool-database-test.XXXXXX")
            .string();
    if (!mkdtemp(temporary.data())) {
      perror("mkdtemp");
      return 2;
    }
    root = temporary;
  }
  test_create_read_write();
  test_refuses_damaged_database();
  test_refuses_read_only_database();
  test_additive_migration_stays_readable();
  test_breaking_migration_and_fallback();
  test_newest_readable_copy();
  test_copy_edited_after_rollback_wins();
  test_unedited_copy_does_not_win();
  test_two_rollbacks_newest_write_wins();
  test_failure_after_restore_does_not_restore_again();
  test_create_ignores_marked_copy();
  test_migration_rebuilds_referenced_table();
  if (!temporary.empty()) {
    std::error_code ignored;
    std::filesystem::remove_all(temporary, ignored);
  }
  return failures == 0 ? 0 : 1;
}
