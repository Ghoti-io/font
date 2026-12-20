/**
 * @file
 *
 * GFNT_FontSet: one record per face, and the names that point at one.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "test_helpers.h"
#include "failing_allocator.h"
#include "font_tree.h"

#include <fstream>
#include <ghoti.io/cutil/dir.h>
#include <ghoti.io/cutil/env.h>
#include <ghoti.io/font/discover.h>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <errno.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/wait.h>
#endif

namespace {

class TempTree {
public:
  TempTree() {
    char * created = nullptr;
    if (gcu_dir_temp_create(nullptr, "gfnt-discover", nullptr, &created)
        != GCU_FILE_OK) {
      return;
    }
    path_ = created;
    gcu_dir_free_path(nullptr, created);
  }

  ~TempTree() {
    if (!path_.empty()) {
      remove_tree(path_);
    }
  }

  bool ok() const { return !path_.empty(); }
  const std::string & path() const { return path_; }

  std::string child(const std::string & relative) const {
    char joined[4096];
    if (gcu_path_join(GCU_PATH_NATIVE, path_.c_str(), relative.c_str(), joined,
            sizeof joined, nullptr)
        != GCU_PATH_OK) {
      return std::string();
    }
    return std::string(joined);
  }

  bool mkdir_p(const std::string & relative) const {
    std::string full = relative.empty() ? path_ : child(relative);
    return gcu_dir_create_all(full.c_str(), nullptr) == GCU_FILE_OK;
  }

private:
  static void remove_tree(const std::string & path) {
    GCU_Dir dir;
    if (gcu_dir_open(&dir, path.c_str(), nullptr) != GCU_FILE_OK) {
      gcu_dir_close(&dir);
      unlink(path.c_str());
      return;
    }
    for (;;) {
      const char * name = nullptr;
      GCU_File_Type type = GCU_FILE_TYPE_REGULAR;
      bool done = false;
      if (gcu_dir_read(&dir, &name, &type, &done) != GCU_FILE_OK || done) {
        break;
      }
      char joined[4096];
      if (gcu_path_join(GCU_PATH_NATIVE, path.c_str(), name, joined,
              sizeof joined, nullptr)
          != GCU_PATH_OK) {
        continue;
      }
      if (type == GCU_FILE_TYPE_DIRECTORY) {
        remove_tree(joined);
      } else {
        unlink(joined);
      }
    }
    gcu_dir_close(&dir);
    rmdir(path.c_str());
  }

  std::string path_;
};

class Set {
public:
  GFNT_FontSet * set = nullptr;
  ~Set() { gfnt_fontset_free(set); }
};

bool copy_file(const std::string & from, const std::string & to) {
  FILE * in = fopen(from.c_str(), "rb");
  FILE * out = fopen(to.c_str(), "wb");
  char buffer[8192];
  bool ok = in && out;
  if (ok) {
    size_t got = 0;
    while ((got = fread(buffer, 1, sizeof buffer, in)) > 0) {
      if (fwrite(buffer, 1, got, out) != got) {
        ok = false;
        break;
      }
    }
    if (ferror(in)) {
      ok = false;
    }
  }
  if (in) {
    fclose(in);
  }
  if (out) {
    fclose(out);
  }
  return ok;
}

bool write_bytes(const std::string & path, const void * data, size_t size) {
  FILE * out = fopen(path.c_str(), "wb");
  if (!out) {
    return false;
  }
  bool ok = fwrite(data, 1, size, out) == size;
  fclose(out);
  return ok;
}

bool write_text(const std::string & path, const std::string & text) {
  return write_bytes(path, text.data(), text.size());
}

bool patch_fs_selection(const std::string & path, unsigned bits) {
  FILE * file = fopen(path.c_str(), "r+b");
  unsigned char header[12];
  unsigned tables;
  unsigned i;
  bool found = false;
  if (!file || fread(header, 1, sizeof header, file) != sizeof header) {
    if (file) {
      fclose(file);
    }
    return false;
  }
  tables = ((unsigned)header[4] << 8) | header[5];
  for (i = 0; i < tables; i++) {
    unsigned char rec[16];
    if (fread(rec, 1, sizeof rec, file) != sizeof rec) {
      break;
    }
    if (rec[0] != 'O' || rec[1] != 'S' || rec[2] != '/' || rec[3] != '2') {
      continue;
    }
    unsigned offset = ((unsigned)rec[8] << 24) | ((unsigned)rec[9] << 16)
        | ((unsigned)rec[10] << 8) | rec[11];
    unsigned char value[2] = {
      (unsigned char)((bits >> 8) & 0xff),
      (unsigned char)(bits & 0xff),
    };
    if (fseek(file, (long)offset + 62, SEEK_SET) == 0) {
      found = fwrite(value, 1, 2, file) == 2;
    }
    break;
  }
  fclose(file);
  return found;
}

// A path as these tests spell one. The library reports native separators,
// which on Windows are backslashes.
std::string slashed(const char * path) {
  std::string out(path);
#ifdef _WIN32
  for (char & c : out) {
    if (c == '\\') {
      c = '/';
    }
  }
#endif
  return out;
}

const GFNT_FontRecord * find_ending(const GFNT_FontSet * set,
    const char * suffix) {
  size_t suffix_len = std::strlen(suffix);
  for (size_t i = 0; i < gfnt_fontset_count(set); i++) {
    const GFNT_FontRecord * rec = gfnt_fontset_at(set, i);
    std::string path = slashed(rec->path);
    if (path.size() >= suffix_len
        && path.compare(path.size() - suffix_len, suffix_len, suffix) == 0) {
      return rec;
    }
  }
  return nullptr;
}

const GFNT_FontSkip * find_skip_ending(const GFNT_FontSet * set,
    const char * suffix) {
  size_t suffix_len = std::strlen(suffix);
  for (size_t i = 0; i < gfnt_fontset_skip_count(set); i++) {
    const GFNT_FontSkip * skip = gfnt_fontset_skip_at(set, i);
    std::string path = slashed(skip->path);
    if (path.size() >= suffix_len
        && path.compare(path.size() - suffix_len, suffix_len, suffix) == 0) {
      return skip;
    }
  }
  return nullptr;
}

size_t count_containing(const GFNT_FontSet * set, const char * fragment) {
  size_t found = 0;
  for (size_t i = 0; i < gfnt_fontset_count(set); i++) {
    if (std::strstr(slashed(gfnt_fontset_at(set, i)->path).c_str(), fragment)) {
      found++;
    }
  }
  return found;
}

GFNT_Result scan_one(const std::string & dir, const GFNT_FontAlias * aliases,
    size_t alias_count, GFNT_FontSet ** out, GFNT_Error * error) {
  const char * dirs[] = { dir.c_str() };
  return gfnt_fontset_scan(dirs, 1, aliases, alias_count, nullptr, out, error);
}

#if defined(__linux__)

struct IsolateReport {
  int ok;
  char message[512];
};

void report_fail(IsolateReport * report, const char * message) {
  report->ok = 0;
  std::snprintf(report->message, sizeof report->message, "%s", message);
}

bool enter_namespace(IsolateReport * report) {
  uid_t uid = getuid();
  gid_t gid = getgid();
  if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
    report_fail(report, "unshare failed");
    return false;
  }
  char map[64];
  int fd = open("/proc/self/uid_map", O_WRONLY);
  if (fd < 0) {
    report_fail(report, "uid_map failed");
    return false;
  }
  std::snprintf(map, sizeof map, "0 %u 1\n", uid);
  if (write(fd, map, std::strlen(map)) < 0) {
    close(fd);
    report_fail(report, "writing uid_map failed");
    return false;
  }
  close(fd);
  fd = open("/proc/self/setgroups", O_WRONLY);
  if (fd >= 0) {
    if (write(fd, "deny", 4) < 0) {
      close(fd);
      report_fail(report, "setgroups failed");
      return false;
    }
    close(fd);
  }
  fd = open("/proc/self/gid_map", O_WRONLY);
  if (fd < 0) {
    report_fail(report, "gid_map failed");
    return false;
  }
  std::snprintf(map, sizeof map, "0 %u 1\n", gid);
  if (write(fd, map, std::strlen(map)) < 0) {
    close(fd);
    report_fail(report, "writing gid_map failed");
    return false;
  }
  close(fd);
  if (mount("none", "/usr/share/fonts", "tmpfs", 0, "") != 0) {
    report_fail(report, "mount of /usr/share/fonts failed");
    return false;
  }
  if (access("/usr/local/share/fonts", F_OK) == 0
      && mount("none", "/usr/local/share/fonts", "tmpfs", 0, "") != 0) {
    report_fail(report, "mount of /usr/local/share/fonts failed");
    return false;
  }
  return true;
}

struct EnvSlot {
  const char * name;
  bool had;
  char old[4096];
};

void env_set(EnvSlot * slot, const char * name, const char * value) {
  const char * current = std::getenv(name);
  slot->name = name;
  slot->had = current != nullptr;
  slot->old[0] = '\0';
  if (slot->had) {
    std::snprintf(slot->old, sizeof slot->old, "%s", current);
  }
  if (value) {
    gcu_env_set(name, value);
  } else {
    gcu_env_unset(name);
  }
}

void env_restore(EnvSlot * slot) {
  if (!slot->name) {
    return;
  }
  if (slot->had) {
    gcu_env_set(slot->name, slot->old);
  } else {
    gcu_env_unset(slot->name);
  }
}

bool run_isolated(void (*fn)(IsolateReport *)) {
  int fds[2];
  if (pipe(fds) != 0) {
    ADD_FAILURE() << "pipe failed";
    return false;
  }
  std::fflush(nullptr);  // or the child writes what is buffered a second time
  pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    ADD_FAILURE() << "fork failed";
    return false;
  }
  if (pid == 0) {
    IsolateReport report;
    std::memset(&report, 0, sizeof report);
    report.ok = 1;
    close(fds[0]);
    if (enter_namespace(&report)) {
      fn(&report);
    }
    if (write(fds[1], &report, sizeof report) != (ssize_t)sizeof report) {
      _exit(1);
    }
    // _exit() runs no atexit handler, so a coverage build would lose what
    // this child reached: the system scan runs nowhere else.
#ifdef GFNT_TEST_COVERAGE
    // __gcov_dump() would write this program's counters and not the library's, whose are
    // written as its own exit handlers run.
    std::exit(0);
#endif
    _exit(0);
  }
  close(fds[1]);
  IsolateReport report;
  std::memset(&report, 0, sizeof report);
  size_t got = 0;
  while (got < sizeof report) {
    ssize_t n = read(fds[0], reinterpret_cast<char *>(&report) + got,
        sizeof report - got);
    if (n <= 0) {
      break;
    }
    got += (size_t)n;
  }
  close(fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  if (got != sizeof report || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    ADD_FAILURE() << "isolated scan did not report";
    return false;
  }
  if (!report.ok) {
    ADD_FAILURE() << report.message;
    return false;
  }
  return true;
}

// Whether this process may enter the user and mount namespaces the isolated tests use to hide
// the host's fonts. A container whose seccomp profile or user-namespace limit refuses unshare(2)
// cannot run them, and a refusal there says nothing about the library, so such a test is
// skipped with the reason. GHOTI_REQUIRE_NAMESPACES (set on the development host and on any gate
// meant to run them) turns the skip into the failure it would otherwise hide.
bool namespaces_usable(std::string * why) {
  static int usable = -1;
  if (std::getenv("GHOTI_REQUIRE_NAMESPACES")) {
    return true;
  }
  if (usable < 0) {
    pid_t pid = fork();
    if (pid == 0) {
      if (unshare(CLONE_NEWUSER | CLONE_NEWNS) == 0) {
        _exit(0);
      }
      _exit(errno == EPERM || errno == EACCES || errno == ENOSYS || errno == EINVAL ? 42 : 43);
    }
    int status = 0;
    usable = pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status)
        && WEXITSTATUS(status) == 42 ? 0 : 1;
  }
  if (!usable && why) {
    *why = "unshare(2) is refused here (a container's seccomp profile or user-namespace "
           "limit); set GHOTI_REQUIRE_NAMESPACES=1 to make this a failure";
  }
  return usable != 0;
}

#define SKIP_WITHOUT_NAMESPACES()                \
  do {                                           \
    std::string namespaces_why_;                 \
    if (!namespaces_usable(&namespaces_why_)) {  \
      GTEST_SKIP() << namespaces_why_;           \
    }                                            \
  } while (0)

struct IsolateCtx {
  std::string fixture;
  std::string basic;
  bool home_fallback;
};

IsolateCtx * g_ctx = nullptr;

void child_scan_only(IsolateReport * report) {
  if (!copy_file(g_ctx->basic, "/usr/share/fonts/canary.ttf")) {
    report_fail(report, "copying the canary failed");
    return;
  }
  Set held;
  GFNT_Error error;
  if (scan_one(g_ctx->fixture, nullptr, 0, &held.set, &error) != GFNT_OK) {
    report_fail(report, "scan of the fixture failed");
    return;
  }
  if (!find_ending(held.set, "/fixture.ttf")) {
    report_fail(report, "the fixture font was not listed");
    return;
  }
  if (count_containing(held.set, "/usr/share/fonts") != 0) {
    report_fail(report, "scan opened /usr/share/fonts");
  }
}

void child_system(IsolateReport * report) {
  if (!copy_file(g_ctx->basic, "/usr/share/fonts/canary.ttf")) {
    report_fail(report, "copying the canary failed");
    return;
  }
  EnvSlot home;
  EnvSlot xdg_home;
  EnvSlot xdg_dirs;
  std::memset(&home, 0, sizeof home);
  std::memset(&xdg_home, 0, sizeof xdg_home);
  std::memset(&xdg_dirs, 0, sizeof xdg_dirs);
  std::string home_dir = g_ctx->fixture + "/home";
  std::string xdg_dir = g_ctx->fixture + "/xdg-home";
  std::string data_dir = g_ctx->fixture + "/xdg-data";
  env_set(&home, "HOME", home_dir.c_str());
  if (g_ctx->home_fallback) {
    env_set(&xdg_home, "XDG_DATA_HOME", nullptr);
  } else {
    env_set(&xdg_home, "XDG_DATA_HOME", xdg_dir.c_str());
  }
  env_set(&xdg_dirs, "XDG_DATA_DIRS", data_dir.c_str());

  Set held;
  GFNT_Error error;
  GFNT_Result result = gfnt_fontset_scan_system(nullptr, 0, nullptr, &held.set,
      &error);
  env_restore(&home);
  env_restore(&xdg_home);
  env_restore(&xdg_dirs);
  if (result != GFNT_OK) {
    report_fail(report, "scan_system failed");
    return;
  }
  if (g_ctx->home_fallback) {
    if (!find_ending(held.set, "/.local/share/fonts/local.ttf")) {
      report_fail(report, "HOME/.local/share/fonts was not scanned");
      return;
    }
  } else if (count_containing(held.set, "/.local/share/fonts") != 0) {
    report_fail(report, "XDG_DATA_HOME was set and HOME/.local was scanned");
    return;
  }
  if (!g_ctx->home_fallback && !find_ending(held.set, "/xdg-home/fonts/xdg.ttf")) {
    report_fail(report, "XDG_DATA_HOME/fonts was not scanned");
    return;
  }
  if (!find_ending(held.set, "/xdg-data/fonts/data.ttf")) {
    report_fail(report, "XDG_DATA_DIRS entry was not scanned");
    return;
  }
  if (count_containing(held.set, "/.fonts") != 0) {
    report_fail(report, "absent ~/.fonts was treated as a font directory");
    return;
  }
  if (count_containing(held.set, "/usr/share/fonts") != 1
      || !find_ending(held.set, "/usr/share/fonts/canary.ttf")) {
    report_fail(report, "the host font directory was scanned");
    return;
  }
  for (size_t i = 0; i < gfnt_fontset_skip_count(held.set); i++) {
    if (std::strstr(gfnt_fontset_skip_at(held.set, i)->path, "/.fonts")) {
      report_fail(report, "absent ~/.fonts was reported as a skip");
      return;
    }
  }
}

void child_dot_fonts(IsolateReport * report) {
  EnvSlot home;
  EnvSlot xdg_home;
  EnvSlot xdg_dirs;
  std::memset(&home, 0, sizeof home);
  std::memset(&xdg_home, 0, sizeof xdg_home);
  std::memset(&xdg_dirs, 0, sizeof xdg_dirs);
  env_set(&home, "HOME", (g_ctx->fixture + "/home").c_str());
  env_set(&xdg_home, "XDG_DATA_HOME", nullptr);
  env_set(&xdg_dirs, "XDG_DATA_DIRS", (g_ctx->fixture + "/missing").c_str());
  Set held;
  GFNT_Error error;
  GFNT_Result result = gfnt_fontset_scan_system(nullptr, 0, nullptr, &held.set,
      &error);
  env_restore(&home);
  env_restore(&xdg_home);
  env_restore(&xdg_dirs);
  if (result != GFNT_OK || !find_ending(held.set, "/.fonts/dot.ttf")) {
    report_fail(report, "a face only under ~/.fonts was not listed");
  }
}

void child_default_data_dirs(IsolateReport * report) {
  if (!copy_file(g_ctx->basic, "/usr/local/share/fonts/share.ttf")) {
    report_fail(report, "copying into /usr/local/share/fonts failed");
    return;
  }
  EnvSlot home;
  EnvSlot xdg_home;
  EnvSlot xdg_dirs;
  std::memset(&home, 0, sizeof home);
  std::memset(&xdg_home, 0, sizeof xdg_home);
  std::memset(&xdg_dirs, 0, sizeof xdg_dirs);
  env_set(&home, "HOME", (g_ctx->fixture + "/home").c_str());
  env_set(&xdg_home, "XDG_DATA_HOME", nullptr);
  env_set(&xdg_dirs, "XDG_DATA_DIRS", nullptr);
  Set held;
  GFNT_Error error;
  GFNT_Result result = gfnt_fontset_scan_system(nullptr, 0, nullptr, &held.set,
      &error);
  env_restore(&home);
  env_restore(&xdg_home);
  env_restore(&xdg_dirs);
  if (result != GFNT_OK
      || !find_ending(held.set, "/usr/local/share/fonts/share.ttf")) {
    report_fail(report, "the default XDG_DATA_DIRS entry was not scanned");
  }
}

void child_two_data_dirs(IsolateReport * report) {
  EnvSlot home;
  EnvSlot xdg_home;
  EnvSlot xdg_dirs;
  std::memset(&home, 0, sizeof home);
  std::memset(&xdg_home, 0, sizeof xdg_home);
  std::memset(&xdg_dirs, 0, sizeof xdg_dirs);
  std::string spec = g_ctx->fixture + "/xdg-a:" + g_ctx->fixture + "/xdg-b";
  env_set(&home, "HOME", (g_ctx->fixture + "/home").c_str());
  env_set(&xdg_home, "XDG_DATA_HOME", nullptr);
  env_set(&xdg_dirs, "XDG_DATA_DIRS", spec.c_str());
  Set held;
  GFNT_Error error;
  GFNT_Result result = gfnt_fontset_scan_system(nullptr, 0, nullptr, &held.set,
      &error);
  env_restore(&home);
  env_restore(&xdg_home);
  env_restore(&xdg_dirs);
  if (result != GFNT_OK || !find_ending(held.set, "/xdg-a/fonts/a.ttf")
      || !find_ending(held.set, "/xdg-b/fonts/b.ttf")) {
    report_fail(report, "a colon-separated XDG_DATA_DIRS missed a face");
  }
}

void child_data_dirs_replace(IsolateReport * report) {
  if (!copy_file(g_ctx->basic, "/usr/local/share/fonts/share.ttf")) {
    report_fail(report, "copying into /usr/local/share/fonts failed");
    return;
  }
  EnvSlot home;
  EnvSlot xdg_home;
  EnvSlot xdg_dirs;
  std::memset(&home, 0, sizeof home);
  std::memset(&xdg_home, 0, sizeof xdg_home);
  std::memset(&xdg_dirs, 0, sizeof xdg_dirs);
  env_set(&home, "HOME", (g_ctx->fixture + "/home").c_str());
  env_set(&xdg_home, "XDG_DATA_HOME", nullptr);
  env_set(&xdg_dirs, "XDG_DATA_DIRS", (g_ctx->fixture + "/xdg-data").c_str());
  Set held;
  GFNT_Error error;
  GFNT_Result result = gfnt_fontset_scan_system(nullptr, 0, nullptr, &held.set,
      &error);
  env_restore(&home);
  env_restore(&xdg_home);
  env_restore(&xdg_dirs);
  if (result != GFNT_OK || !find_ending(held.set, "/xdg-data/fonts/data.ttf")
      || find_ending(held.set, "/usr/local/share/fonts/share.ttf")) {
    report_fail(report, "XDG_DATA_DIRS did not replace the default");
  }
}

void child_empty_system(IsolateReport * report) {
  EnvSlot home;
  EnvSlot xdg_home;
  EnvSlot xdg_dirs;
  std::memset(&home, 0, sizeof home);
  std::memset(&xdg_home, 0, sizeof xdg_home);
  std::memset(&xdg_dirs, 0, sizeof xdg_dirs);
  env_set(&home, "HOME", (g_ctx->fixture + "/home").c_str());
  env_set(&xdg_home, "XDG_DATA_HOME", nullptr);
  env_set(&xdg_dirs, "XDG_DATA_DIRS", (g_ctx->fixture + "/missing").c_str());
  Set held;
  GFNT_Error error;
  GFNT_Result result = gfnt_fontset_scan_system(nullptr, 0, nullptr, &held.set,
      &error);
  env_restore(&home);
  env_restore(&xdg_home);
  env_restore(&xdg_dirs);
  if (result != GFNT_OK || !held.set || gfnt_fontset_count(held.set) != 0) {
    report_fail(report, "an empty system list did not scan as empty");
  }
}

#endif

} // namespace

TEST(Discover, OneFont) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), tree.child("basic.ttf")));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_count(held.set), 1u);
  ASSERT_EQ(gfnt_fontset_skip_count(held.set), 0u);
  const GFNT_FontRecord * rec = gfnt_fontset_at(held.set, 0);
  ASSERT_NE(rec, nullptr);
  EXPECT_STREQ(rec->family, "Ghoti Fixture Basic");
  EXPECT_STREQ(rec->style, "Regular");
  EXPECT_EQ(rec->weight, 400u);
  EXPECT_EQ(rec->width, 5u);
  EXPECT_EQ(rec->slant, GFNT_SLANT_ROMAN);
  EXPECT_EQ(rec->unicode_range[0], 0x00000001u);
  EXPECT_EQ(rec->unicode_range[1], 0u);
  EXPECT_EQ(rec->unicode_range[2], 0u);
  EXPECT_EQ(rec->unicode_range[3], 0u);
  EXPECT_EQ(rec->flavour, GFNT_FLAVOUR_TRUETYPE);
  EXPECT_EQ(rec->index, 0u);
  EXPECT_EQ(std::strstr(rec->path, "/usr/share/fonts"), nullptr) << rec->path;
  EXPECT_NE(find_ending(held.set, "/basic.ttf"), nullptr);
}

TEST(Discover, Collection) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/collection.ttc"),
      tree.child("collection.ttc")));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_count(held.set), 2u);
  const GFNT_FontRecord * first = find_ending(held.set, "/collection.ttc");
  ASSERT_NE(first, nullptr);
  const GFNT_FontRecord * second = nullptr;
  for (size_t i = 0; i < 2; i++) {
    const GFNT_FontRecord * rec = gfnt_fontset_at(held.set, i);
    if (rec->index == 0) {
      EXPECT_STREQ(rec->family, "Ghoti Fixture Collection 0");
    } else if (rec->index == 1) {
      EXPECT_STREQ(rec->family, "Ghoti Fixture Collection 1");
      second = rec;
    } else {
      ADD_FAILURE() << "unexpected index " << rec->index;
    }
  }
  EXPECT_NE(second, nullptr);
  EXPECT_EQ(gfnt_fontset_skip_count(held.set), 0u);
}

TEST(Discover, Nested) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("sub"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("sub/basic.ttf")));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_NE(find_ending(held.set, "/sub/basic.ttf"), nullptr);
  EXPECT_EQ(gfnt_fontset_count(held.set), 1u);
}

TEST(Discover, GzipBitmap) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap-gz.pcf.gz"),
      tree.child("bitmap.pcf.gz")));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_count(held.set), 1u);
  const GFNT_FontRecord * rec = gfnt_fontset_at(held.set, 0);
  EXPECT_STREQ(rec->family, "Ghoti Fixture Bitmap");
  EXPECT_STREQ(rec->style, "Medium");
  EXPECT_EQ(rec->weight, 500u);
  EXPECT_EQ(rec->width, 5u);
  EXPECT_EQ(rec->slant, GFNT_SLANT_ROMAN);
  EXPECT_EQ(rec->flavour, GFNT_FLAVOUR_PCF);
  EXPECT_EQ(rec->index, 0u);
  EXPECT_EQ(rec->unicode_range[0], 0u);
  EXPECT_EQ(rec->unicode_range[1], 0u);
  EXPECT_EQ(rec->unicode_range[2], 0u);
  EXPECT_EQ(rec->unicode_range[3], 0u);
}

TEST(Discover, NotAFont) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), tree.child("basic.ttf")));
  ASSERT_TRUE(write_text(tree.child("notes.txt"), "this is not a font\n"));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_EQ(gfnt_fontset_count(held.set), 1u);
  EXPECT_EQ(gfnt_fontset_skip_count(held.set), 0u);
  EXPECT_EQ(find_skip_ending(held.set, "/notes.txt"), nullptr);
  EXPECT_NE(find_ending(held.set, "/basic.ttf"), nullptr);
}

TEST(Discover, Unreadable) {
#ifdef _WIN32
  GTEST_SKIP() << "Windows has no mode that takes a file's read permission away from its owner";
#else
  if (geteuid() == 0) {
    GTEST_SKIP() << "a mode 0 file is still readable as root";
  }
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), tree.child("basic.ttf")));
  std::string hidden = tree.child("hidden.ttf");
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), hidden));
  ASSERT_EQ(chmod(hidden.c_str(), 0), 0);
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_NE(find_ending(held.set, "/basic.ttf"), nullptr);
  const GFNT_FontSkip * skip = find_skip_ending(held.set, "/hidden.ttf");
  ASSERT_NE(skip, nullptr);
  EXPECT_EQ(skip->result, GFNT_ERR_IO);
  EXPECT_EQ(count_containing(held.set, "/hidden.ttf"), 0u);
  chmod(hidden.c_str(), 0600);
#endif
}

TEST(Discover, CorruptAndLimitKeepTheFacesAlreadyListed) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), tree.child("basic.ttf")));
  // A collection header that claims more faces than the file can hold.
  const unsigned char corrupt[] = {
    't', 't', 'c', 'f', 0x00, 0x01, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
  };
  ASSERT_TRUE(write_bytes(tree.child("corrupt.ttc"), corrupt, sizeof corrupt));
  // An sfnt whose numTables exceeds GFNT_Limits::max_tables (512).
  unsigned char limited[12] = {
    0x00, 0x01, 0x00, 0x00, 0x02, 0x58, 0, 0, 0, 0, 0, 0,
  };
  ASSERT_TRUE(write_bytes(tree.child("limited.ttf"), limited, sizeof limited));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_NE(find_ending(held.set, "/basic.ttf"), nullptr);
  EXPECT_EQ(count_containing(held.set, "/corrupt.ttc"), 0u);
  EXPECT_EQ(count_containing(held.set, "/limited.ttf"), 0u);
  const GFNT_FontSkip * corrupt_skip = find_skip_ending(held.set, "/corrupt.ttc");
  const GFNT_FontSkip * limit_skip = find_skip_ending(held.set, "/limited.ttf");
  ASSERT_NE(corrupt_skip, nullptr);
  ASSERT_NE(limit_skip, nullptr);
  EXPECT_EQ(corrupt_skip->result, GFNT_ERR_CORRUPT);
  EXPECT_EQ(limit_skip->result, GFNT_ERR_LIMIT);
}

TEST(Discover, MissingRoot) {
  GFNT_FontSet * set = nullptr;
  GFNT_Error error;
  const char * missing[] = { "/nonexistent/ghoti.io/font-discover" };
  EXPECT_EQ(gfnt_fontset_scan(missing, 1, nullptr, 0, nullptr, &set, &error),
      GFNT_ERR_IO);
  EXPECT_EQ(set, nullptr);
  EXPECT_EQ(error.result, GFNT_ERR_IO);
}

TEST(Discover, Empty) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_EQ(gfnt_fontset_count(held.set), 0u);
  EXPECT_EQ(gfnt_fontset_skip_count(held.set), 0u);
}

TEST(Discover, Cycle) {
#ifdef _WIN32
  GTEST_SKIP() << "making a symbolic link on Windows takes a privilege";
#else
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("scan"));
  ASSERT_TRUE(tree.mkdir_p("outside"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("outside/basic.ttf")));
  ASSERT_EQ(symlink("../outside/basic.ttf", tree.child("scan/link.ttf").c_str()),
      0);
  ASSERT_EQ(symlink(".", tree.child("scan/loop").c_str()), 0);
  std::string scan = tree.child("scan");
  std::string link = scan + "/also";
  ASSERT_EQ(symlink(scan.c_str(), link.c_str()), 0);
  Set held;
  GFNT_Error error;
  const char * dirs[] = { scan.c_str(), link.c_str() };
  ASSERT_EQ(gfnt_fontset_scan(dirs, 2, nullptr, 0, nullptr, &held.set, &error),
      GFNT_OK);
  EXPECT_EQ(gfnt_fontset_count(held.set), 1u);
  EXPECT_NE(find_ending(held.set, "/link.ttf"), nullptr);
#endif
}

TEST(Discover, DeeperThan64IsASkip) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  std::string at = tree.path();
  for (int i = 0; i < 64; i++) {
    at += "/d";
    ASSERT_EQ(gcu_dir_create(at.c_str()), GCU_FILE_OK) << at;
  }
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), at + "/kept.ttf"));
  std::string too_deep = at + "/d";
  ASSERT_EQ(gcu_dir_create(too_deep.c_str()), GCU_FILE_OK);
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), too_deep + "/dropped.ttf"));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_NE(find_ending(held.set, "/kept.ttf"), nullptr);
  EXPECT_EQ(find_ending(held.set, "/dropped.ttf"), nullptr);
  const GFNT_FontSkip * skip = find_skip_ending(held.set, "/d/d");
  ASSERT_NE(skip, nullptr);
  EXPECT_EQ(skip->result, GFNT_ERR_LIMIT);
}

TEST(Discover, FontsDirFillsOnlyWhatTheFaceDidNotState) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.bdf"), tree.child("bitmap.bdf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.psf"), tree.child("console.psf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.psf"), tree.child("italic.psf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), tree.child("basic.ttf")));
  ASSERT_TRUE(write_text(tree.child("fonts.dir"),
      "4\n"
      "bitmap.bdf -misc-Override-Black-I-Expanded--0-0-0-0-p-0-iso8859-1\n"
      "console.psf -misc-Fixed-Bold-O-Condensed--16-160-75-75-c-80-iso8859-1\n"
      "italic.psf -misc-Fixed-medium-I-normal--16-160-75-75-c-80-iso8859-1\n"
      "ghost.pcf -misc-Nope-medium-r-normal--0-0-0-0-p-0-iso8859-1\n"));
  ASSERT_TRUE(write_text(tree.child("fonts.scale"), "1\nnot-a-font.pcf\n"));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  EXPECT_EQ(find_ending(held.set, "/ghost.pcf"), nullptr);
  EXPECT_EQ(find_skip_ending(held.set, "/fonts.scale"), nullptr);
  const GFNT_FontRecord * bdf = find_ending(held.set, "/bitmap.bdf");
  const GFNT_FontRecord * psf = find_ending(held.set, "/console.psf");
  const GFNT_FontRecord * italic = find_ending(held.set, "/italic.psf");
  const GFNT_FontRecord * basic = find_ending(held.set, "/basic.ttf");
  ASSERT_NE(bdf, nullptr);
  ASSERT_NE(psf, nullptr);
  ASSERT_NE(italic, nullptr);
  ASSERT_NE(basic, nullptr);
  EXPECT_STREQ(bdf->family, "Ghoti Fixture Bitmap");
  EXPECT_EQ(bdf->weight, 500u);
  EXPECT_EQ(bdf->width, 5u);
  EXPECT_EQ(bdf->slant, GFNT_SLANT_ROMAN);
  EXPECT_STREQ(psf->family, "");
  EXPECT_STREQ(psf->style, "");
  EXPECT_EQ(psf->weight, 700u);
  EXPECT_EQ(psf->width, 3u);
  EXPECT_EQ(psf->slant, GFNT_SLANT_OBLIQUE);
  EXPECT_EQ(italic->slant, GFNT_SLANT_ITALIC);
  EXPECT_EQ(basic->weight, 400u);
  EXPECT_EQ(gfnt_fontset_count(held.set), 4u);
}

TEST(Discover, IndexLinesAreReadQuotedCommentedAndWithCarriageReturns) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  for (const char * name : {"a b.psf", "ro.psf", "ri.psf", "odd.psf", "long.psf", "plain.psf"}) {
    ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.psf"), tree.child(name)));
  }
  // No count line: the first line is an entry. A name in quotes may hold a space, a "!" line is
  // a comment, and an entry whose XLFD does not start with "-" or stops early states nothing it
  // does not reach.
  ASSERT_TRUE(write_text(tree.child("fonts.dir"),
      "\"a b.psf\" -misc-Fixed-Ultra Bold-r-Ultra-Expanded--0-0-0-0-p-0-iso8859-1\r\n"
      "! ro.psf -misc-Fixed-black-r-normal--0-0-0-0-p-0-iso8859-1\r\n"
      "\r\n"
      "ro.psf -misc-Fixed-DemiBold-RO-Semi Condensed--0-0-0-0-p-0-iso8859-1\r\n"
      "ri.psf -misc-Fixed-heavy-ri-extraexpanded--0-0-0-0-p-0-iso8859-1\n"
      "odd.psf -misc-Fixed-chunky-ot-wide--0-0-0-0-p-0-iso8859-1\n"
      "long.psf -misc-Fixed-a weight word far longer than any weight has-italics-x\n"
      "plain.psf notanxlfd\n"
      "plain.psf -misc\n"
      "plain.psf\n"));
  ASSERT_TRUE(write_text(tree.child("fonts.alias"),
      "! a comment\r\n"
      "\"two words\" \"a b.psf\"\r\n"
      "lonely\r\n"
      "open \"never closed\n"));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  const GFNT_FontRecord * spaced = find_ending(held.set, "/a b.psf");
  const GFNT_FontRecord * ro = find_ending(held.set, "/ro.psf");
  const GFNT_FontRecord * ri = find_ending(held.set, "/ri.psf");
  const GFNT_FontRecord * odd = find_ending(held.set, "/odd.psf");
  const GFNT_FontRecord * longer = find_ending(held.set, "/long.psf");
  const GFNT_FontRecord * plain = find_ending(held.set, "/plain.psf");
  ASSERT_NE(spaced, nullptr);
  ASSERT_NE(ro, nullptr);
  ASSERT_NE(ri, nullptr);
  ASSERT_NE(odd, nullptr);
  ASSERT_NE(longer, nullptr);
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(spaced->weight, 800u);
  EXPECT_EQ(ro->weight, 600u);
  EXPECT_EQ(ro->width, 4u);
  EXPECT_EQ(ro->slant, GFNT_SLANT_OBLIQUE);
  EXPECT_EQ(ri->weight, 900u);
  EXPECT_EQ(ri->width, 8u);
  EXPECT_EQ(ri->slant, GFNT_SLANT_ITALIC);
  // Words and letters that name nothing leave what a face without them has.
  for (const GFNT_FontRecord * unsaid : {odd, longer}) {
    EXPECT_EQ(unsaid->weight, plain->weight);
    EXPECT_EQ(unsaid->width, plain->width);
    EXPECT_EQ(unsaid->slant, GFNT_SLANT_ROMAN);
  }
  const char * resolved = nullptr;
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "two words", &resolved, &error), GFNT_OK);
  EXPECT_STREQ(resolved, "a b.psf");
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "open", &resolved, &error), GFNT_OK);
  EXPECT_STREQ(resolved, "never closed");
  EXPECT_EQ(gfnt_fontset_alias_count(held.set), 2u);
}

TEST(Discover, Alias) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), tree.child("basic.ttf")));
  ASSERT_TRUE(write_text(tree.child("fonts.alias"),
      "sans -misc-should-lose-medium-r-normal--0-0-0-0-p-0-iso8859-1\n"
      "serif -adobe-times-medium-r-normal--0-0-0-0-p-0-iso8859-1\n"
      "mono basic.ttf\n"));
  GFNT_FontAlias caller[] = {
    { "sans", "Caller Sans" },
    { "courier", "-adobe-courier-medium-r-normal--0-0-0-0-p-0-iso8859-1" },
  };
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), caller, 2, &held.set, &error), GFNT_OK);
  const char * resolved = nullptr;
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "sans", &resolved, &error),
      GFNT_OK);
  EXPECT_STREQ(resolved, "Caller Sans");
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "serif", &resolved, &error),
      GFNT_OK);
  EXPECT_STREQ(resolved, "times");
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "mono", &resolved, &error),
      GFNT_OK);
  EXPECT_STREQ(resolved, "basic.ttf");
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "courier", &resolved, &error),
      GFNT_OK);
  EXPECT_STREQ(resolved, "courier");
  const char * missing = "not-a-name";
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, missing, &resolved, &error),
      GFNT_OK);
  EXPECT_EQ(resolved, missing);
  bool saw_sans = false;
  for (size_t i = 0; i < gfnt_fontset_alias_count(held.set); i++) {
    const GFNT_FontAlias * alias = gfnt_fontset_alias_at(held.set, i);
    if (std::strcmp(alias->name, "sans") == 0) {
      saw_sans = true;
      EXPECT_STREQ(alias->target, "Caller Sans");
    }
  }
  EXPECT_TRUE(saw_sans);
}

TEST(Discover, AliasDepth) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  // Seven steps still resolve. The eighth step is GFNT_ERR_LIMIT.
  GFNT_FontAlias aliases[] = {
    { "a0", "a1" }, { "a1", "a2" }, { "a2", "a3" }, { "a3", "a4" },
    { "a4", "a5" }, { "a5", "a6" }, { "a6", "done" },
    { "b0", "b1" }, { "b1", "b2" }, { "b2", "b3" }, { "b3", "b4" },
    { "b4", "b5" }, { "b5", "b6" }, { "b6", "b7" }, { "b7", "too-far" },
    { "c", "d" }, { "d", "c" },
  };
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), aliases, sizeof aliases / sizeof aliases[0],
                &held.set, &error),
      GFNT_OK);
  const char * resolved = nullptr;
  ASSERT_EQ(gfnt_fontset_resolve_alias(held.set, "a0", &resolved, &error),
      GFNT_OK);
  EXPECT_STREQ(resolved, "done");
  EXPECT_EQ(gfnt_fontset_resolve_alias(held.set, "b0", &resolved, &error),
      GFNT_ERR_LIMIT);
  EXPECT_EQ(error.result, GFNT_ERR_LIMIT);
  EXPECT_EQ(gfnt_fontset_resolve_alias(held.set, "c", &resolved, &error),
      GFNT_ERR_LIMIT);
}

TEST(Discover, Os2ItalicWinsOverOblique) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  std::string path = tree.child("both.ttf");
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"), path));
  ASSERT_TRUE(patch_fs_selection(path, 0x0201u));
  Set held;
  GFNT_Error error;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, &error), GFNT_OK);
  const GFNT_FontRecord * rec = find_ending(held.set, "/both.ttf");
  ASSERT_NE(rec, nullptr);
  EXPECT_EQ(rec->slant, GFNT_SLANT_ITALIC);
}

TEST(Discover, BadArgs) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  GFNT_FontSet * set = nullptr;
  GFNT_Error error;
  const char * dirs[] = { tree.path().c_str() };
  EXPECT_EQ(gfnt_fontset_scan(nullptr, 1, nullptr, 0, nullptr, &set, &error),
      GFNT_ERR_INVALID);
  EXPECT_EQ(set, nullptr);
  EXPECT_EQ(gfnt_fontset_scan(dirs, 1, nullptr, 0, nullptr, nullptr, &error),
      GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_fontset_scan_system(nullptr, 0, nullptr, nullptr, &error),
      GFNT_ERR_INVALID);
  EXPECT_EQ(gfnt_fontset_count(nullptr), 0u);
  EXPECT_EQ(gfnt_fontset_at(nullptr, 0), nullptr);
  gfnt_fontset_free(nullptr);
}

#if defined(__linux__)

TEST(Discover, ScanDoesNotOpenHostFonts) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("scan"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("scan/fixture.ttf")));
  IsolateCtx ctx;
  ctx.fixture = tree.child("scan");
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_scan_only));
  g_ctx = nullptr;
}

TEST(Discover, System) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home/.local/share/fonts"));
  ASSERT_TRUE(tree.mkdir_p("xdg-home/fonts"));
  ASSERT_TRUE(tree.mkdir_p("xdg-data/fonts"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("home/.local/share/fonts/local.ttf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/collection.ttc"),
      tree.child("xdg-home/fonts/xdg.ttf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.bdf"),
      tree.child("xdg-data/fonts/data.ttf")));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_system));
  g_ctx = nullptr;
}

TEST(Discover, SystemUsesHomeWhenXdgDataHomeIsUnset) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home/.local/share/fonts"));
  ASSERT_TRUE(tree.mkdir_p("xdg-data/fonts"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("home/.local/share/fonts/local.ttf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.bdf"),
      tree.child("xdg-data/fonts/data.ttf")));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = true;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_system));
  g_ctx = nullptr;
}

TEST(Discover, SystemListsHomeDotFonts) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home/.fonts"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("home/.fonts/dot.ttf")));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_dot_fonts));
  g_ctx = nullptr;
}

TEST(Discover, SystemDefaultDataDirs) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home"));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_default_data_dirs));
  g_ctx = nullptr;
}

TEST(Discover, SystemTwoDataDirs) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home"));
  ASSERT_TRUE(tree.mkdir_p("xdg-a/fonts"));
  ASSERT_TRUE(tree.mkdir_p("xdg-b/fonts"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/basic.ttf"),
      tree.child("xdg-a/fonts/a.ttf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.bdf"),
      tree.child("xdg-b/fonts/b.ttf")));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_two_data_dirs));
  g_ctx = nullptr;
}

TEST(Discover, SystemDataDirsReplaceDefault) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home"));
  ASSERT_TRUE(tree.mkdir_p("xdg-data/fonts"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.bdf"),
      tree.child("xdg-data/fonts/data.ttf")));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_data_dirs_replace));
  g_ctx = nullptr;
}

TEST(Discover, SystemEmptyWhenDirectoriesAreAbsent) {
  SKIP_WITHOUT_NAMESPACES();
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  ASSERT_TRUE(tree.mkdir_p("home"));
  IsolateCtx ctx;
  ctx.fixture = tree.path();
  ctx.basic = gfnttest::data("fonts/basic.ttf");
  ctx.home_fallback = false;
  g_ctx = &ctx;
  EXPECT_TRUE(run_isolated(child_empty_system));
  g_ctx = nullptr;
}

#endif

// --- keeping a set -------------------------------------------------------------------

namespace {

/** A tree holding a variable font, a collection and a bitmap font, with an alias and a fonts.dir. */
bool keep_tree(TempTree & tree) {
  return tree.ok()
      && copy_file(gfnttest::data("fonts/variable-gvar.ttf"), tree.child("variable.ttf"))
      && copy_file(gfnttest::data("fonts/collection.ttc"), tree.child("collection.ttc"))
      && copy_file(gfnttest::data("fonts/cff-names.otf"), tree.child("names.otf"))
      && copy_file(gfnttest::data("fonts/bitmap.pcf"), tree.child("bitmap.pcf"));
}

std::vector<uint8_t> serialised(const GFNT_FontSet * set) {
  size_t need = 0;
  EXPECT_EQ(gfnt_fontset_serialize(set, nullptr, 0, &need, nullptr), GFNT_ERR_LIMIT);
  std::vector<uint8_t> bytes(need);
  size_t wrote = 0;
  EXPECT_EQ(gfnt_fontset_serialize(set, bytes.data(), bytes.size(), &wrote, nullptr), GFNT_OK);
  EXPECT_EQ(wrote, need);
  return bytes;
}

void expect_same_record(const GFNT_FontRecord * a, const GFNT_FontRecord * b) {
  EXPECT_STREQ(a->path, b->path);
  EXPECT_STREQ(a->family, b->family);
  EXPECT_STREQ(a->style, b->style);
  EXPECT_STREQ(a->full_name, b->full_name);
  EXPECT_STREQ(a->postscript_name, b->postscript_name);
  EXPECT_EQ(a->legacy_family == nullptr, b->legacy_family == nullptr);
  if (a->legacy_family && b->legacy_family) {
    EXPECT_STREQ(a->legacy_family, b->legacy_family);
  }
  EXPECT_EQ(a->index, b->index);
  EXPECT_EQ(a->weight, b->weight);
  EXPECT_EQ(a->width, b->width);
  EXPECT_EQ(a->slant, b->slant);
  EXPECT_EQ(a->flavour, b->flavour);
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(a->unicode_range[i], b->unicode_range[i]);
  }
  EXPECT_EQ(a->oblique_angle, b->oblique_angle);
  const GFNT_FontAxisRange * ax[2][4] = {
      {&a->wght_axis, &a->wdth_axis, &a->slnt_axis, &a->ital_axis},
      {&b->wght_axis, &b->wdth_axis, &b->slnt_axis, &b->ital_axis}};
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(ax[0][i]->present, ax[1][i]->present);
    EXPECT_EQ(ax[0][i]->min, ax[1][i]->min);
    EXPECT_EQ(ax[0][i]->max, ax[1][i]->max);
  }
  EXPECT_EQ(a->file_size, b->file_size);
  EXPECT_EQ(a->file_mtime_ns, b->file_mtime_ns);
  ASSERT_EQ(a->instance_count, b->instance_count);
  for (size_t i = 0; i < a->instance_count; ++i) {
    const GFNT_FontInstance & x = a->instances[i];
    const GFNT_FontInstance & y = b->instances[i];
    EXPECT_STREQ(x.style, y.style);
    EXPECT_STREQ(x.full_name, y.full_name);
    EXPECT_STREQ(x.postscript_name, y.postscript_name);
    EXPECT_EQ(x.wght, y.wght);
    EXPECT_EQ(x.wdth, y.wdth);
    EXPECT_EQ(x.slnt, y.slnt);
    EXPECT_EQ(x.ital, y.ital);
    EXPECT_EQ(x.is_default, y.is_default);
  }
}

}  // namespace

// An instance with no PostScript name of its own is named from its coordinates: whole numbers
// bare, others to two places, a negative one with its sign, as Adobe's technical note 5902 has it.
TEST(DiscoverInstances, AFractionalOrNegativeCoordinateIsSpelledInTheName) {
  std::ifstream file(gfnttest::data("fonts/variable-gvar.ttf"), std::ios::binary);
  std::vector<uint8_t> font((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  ASSERT_FALSE(font.empty());
  const auto u16 = [&](size_t at) { return static_cast<size_t>(font[at] << 8 | font[at + 1]); };
  size_t fvar = 0;
  for (size_t i = 0; i < u16(4); ++i) {
    if (!std::memcmp(font.data() + 12 + 16 * i, "fvar", 4)) {
      fvar = u16(12 + 16 * i + 8) << 16 | u16(12 + 16 * i + 10);
    }
  }
  ASSERT_NE(fvar, 0u);
  const size_t first = fvar + u16(fvar + 4) + u16(fvar + 8) * u16(fvar + 10);
  const auto put = [&](size_t at, int32_t value) {
    for (int b = 0; b < 4; ++b) {
      font[at + b] = static_cast<uint8_t>(static_cast<uint32_t>(value) >> (24 - 8 * b));
    }
  };
  struct Case {
    int32_t wght, wdth;
    const char * expected;
  };
  const Case cases[] = {
      {312 * 65536 + 16384, 100 * 65536, "_312.25wght"},
      {312 * 65536 + 32768, 100 * 65536, "_312.5wght"},
      {313 * 65536 - 1, 100 * 65536, "_313wght"},
      {300 * 65536, -(12 * 65536 + 32768), "_300wght_-12.5wdth"},
      {300 * 65536 + 3277, 100 * 65536, "_300.05wght"},
  };
  for (const Case & c : cases) {
    put(first + 4, c.wght);
    put(first + 8, c.wdth);
    TempTree tree;
    ASSERT_TRUE(tree.ok());
    ASSERT_TRUE(write_bytes(tree.child("v.ttf"), font.data(), font.size()));
    Set held;
    ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
    const GFNT_FontRecord * record = find_ending(held.set, "/v.ttf");
    ASSERT_NE(record, nullptr);
    ASSERT_GE(record->instance_count, 1u);
    std::string prefix;
    for (const char * p = record->family; *p; ++p) {
      if (*p != ' ') {
        prefix += *p;
      }
    }
    EXPECT_EQ(std::string(record->instances[0].postscript_name), prefix + c.expected);
  }
}

TEST(DiscoverInstances, AVariableFaceListsItsNamedInstancesAndAStaticFaceNone) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  Set held;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
  const GFNT_FontRecord * variable = nullptr;
  size_t with_instances = 0;
  for (size_t i = 0; i < gfnt_fontset_count(held.set); ++i) {
    const GFNT_FontRecord * r = gfnt_fontset_at(held.set, i);
    if (r->wght_axis.present) {
      variable = r;
    }
    if (r->instance_count) {
      ++with_instances;
      EXPECT_NE(r->instances, nullptr);
    } else {
      EXPECT_EQ(r->instances, nullptr);
    }
  }
  EXPECT_EQ(with_instances, 1u) << "only the variable face has instances";
  ASSERT_NE(variable, nullptr);
  ASSERT_EQ(variable->instance_count, 3u);
  const GFNT_FontInstance * in = variable->instances;
  const std::string family = variable->family;
  // fvar order. Light is off the default and has no PostScript name of its own.
  EXPECT_STREQ(in[0].style, "Light");
  EXPECT_EQ(in[0].wght, 300 * 65536);
  EXPECT_EQ(in[0].wdth, 100 * 65536);
  EXPECT_FALSE(in[0].is_default);
  EXPECT_EQ(std::string(in[0].full_name), family + " Light");
  // Regular sits on the default of both axes, and fvar names its PostScript name.
  EXPECT_STREQ(in[1].style, "Regular");
  EXPECT_TRUE(in[1].is_default);
  EXPECT_STREQ(in[1].postscript_name, "VariableGvar-Regular");
  // Bold Condensed moves both axes; the recommended PostScript name lists each, in fvar order.
  EXPECT_STREQ(in[2].style, "Bold Condensed");
  EXPECT_EQ(in[2].wght, 700 * 65536);
  EXPECT_EQ(in[2].wdth, 75 * 65536);
  std::string prefix;
  for (char c : family) {
    if (c != ' ') {
      prefix += c;
    }
  }
  EXPECT_EQ(std::string(in[0].postscript_name), prefix + "_300wght");
  EXPECT_EQ(std::string(in[2].postscript_name), prefix + "_700wght_75wdth");
}

TEST(DiscoverKeep, ASetComesBackWithEveryFieldOfEveryRecordAndAlias) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  const GFNT_FontAlias aliases[] = {{"sans-serif", "Ghoti Fixture Basic"}, {"mono", "Other"}};
  Set held;
  ASSERT_EQ(scan_one(tree.path(), aliases, 2, &held.set, nullptr), GFNT_OK);
  ASSERT_GE(gfnt_fontset_count(held.set), 4u);
  const std::vector<uint8_t> bytes = serialised(held.set);
  Set back;
  ASSERT_EQ(gfnt_fontset_deserialize(bytes.data(), bytes.size(), nullptr, &back.set, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_count(back.set), gfnt_fontset_count(held.set));
  for (size_t i = 0; i < gfnt_fontset_count(held.set); ++i) {
    expect_same_record(gfnt_fontset_at(held.set, i), gfnt_fontset_at(back.set, i));
  }
  ASSERT_EQ(gfnt_fontset_alias_count(back.set), gfnt_fontset_alias_count(held.set));
  for (size_t i = 0; i < gfnt_fontset_alias_count(held.set); ++i) {
    EXPECT_STREQ(gfnt_fontset_alias_at(back.set, i)->name, gfnt_fontset_alias_at(held.set, i)->name);
    EXPECT_STREQ(gfnt_fontset_alias_at(back.set, i)->target, gfnt_fontset_alias_at(held.set, i)->target);
  }
  // The control: the set has the things that are easy to drop.
  bool variable = false;
  bool legacy_or_wide = false;
  for (size_t i = 0; i < gfnt_fontset_count(held.set); ++i) {
    variable = variable || gfnt_fontset_at(held.set, i)->wght_axis.present;
    legacy_or_wide = legacy_or_wide || gfnt_fontset_at(held.set, i)->file_size > 0;
  }
  EXPECT_TRUE(variable);
  EXPECT_TRUE(legacy_or_wide);
  EXPECT_EQ(serialised(back.set), bytes) << "serialising what was read back gives the same bytes";
}

TEST(DiscoverKeep, ABufferTooShortIsReportedWithTheSizeNeeded) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  Set held;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
  const std::vector<uint8_t> bytes = serialised(held.set);
  std::vector<uint8_t> small(bytes.size() - 1);
  size_t need = 0;
  EXPECT_EQ(gfnt_fontset_serialize(held.set, small.data(), small.size(), &need, nullptr), GFNT_ERR_LIMIT);
  EXPECT_EQ(need, bytes.size());
  EXPECT_EQ(gfnt_fontset_serialize(nullptr, nullptr, 0, &need, nullptr), GFNT_ERR_INVALID);
}

TEST(DiscoverKeep, AnEmptySetRoundTrips) {
  TempTree tree;
  ASSERT_TRUE(tree.ok());
  Set held;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
  const std::vector<uint8_t> bytes = serialised(held.set);
  Set back;
  ASSERT_EQ(gfnt_fontset_deserialize(bytes.data(), bytes.size(), nullptr, &back.set, nullptr), GFNT_OK);
  EXPECT_EQ(gfnt_fontset_count(back.set), 0u);
}

TEST(DiscoverKeep, EveryTruncationAndEveryChangedByteIsRefused) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  Set held;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
  const std::vector<uint8_t> bytes = serialised(held.set);
  for (size_t cut = 0; cut < bytes.size(); ++cut) {
    GFNT_FontSet * set = nullptr;
    EXPECT_NE(gfnt_fontset_deserialize(bytes.data(), cut, nullptr, &set, nullptr), GFNT_OK)
        << "cut at " << cut;
    EXPECT_EQ(set, nullptr);
  }
  for (size_t at = 0; at < bytes.size(); ++at) {
    std::vector<uint8_t> broken = bytes;
    broken[at] ^= 0x5A;
    GFNT_FontSet * set = nullptr;
    EXPECT_NE(gfnt_fontset_deserialize(broken.data(), broken.size(), nullptr, &set, nullptr), GFNT_OK)
        << "byte " << at;
    EXPECT_EQ(set, nullptr);
  }
}

TEST(DiscoverKeep, ValuesTheChecksumCannotCatchAreRefusedOnTheirOwn) {
  // A writer that is wrong but self-consistent: the checksum is right, the content is not.
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  Set held;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
  const std::vector<uint8_t> good = serialised(held.set);
  auto resealed = [](std::vector<uint8_t> b) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i + 4 < b.size(); ++i) {
      h = (h ^ b[i]) * 16777619u;
    }
    for (int i = 0; i < 4; ++i) {
      b[b.size() - 4 + i] = static_cast<uint8_t>(h >> (8 * i));
    }
    return b;
  };
  GFNT_FontSet * set = nullptr;
  // A count that claims more faces than the bytes could hold.
  std::vector<uint8_t> many = good;
  many[8] = many[9] = many[10] = many[11] = 0xFF;
  many = resealed(many);
  EXPECT_EQ(gfnt_fontset_deserialize(many.data(), many.size(), nullptr, &set, nullptr), GFNT_ERR_CORRUPT);
  // A face count that is short of what follows: the bytes left over are refused.
  std::vector<uint8_t> fewer = good;
  fewer[8] -= 1;
  fewer = resealed(fewer);
  EXPECT_EQ(gfnt_fontset_deserialize(fewer.data(), fewer.size(), nullptr, &set, nullptr), GFNT_ERR_CORRUPT);
  // A string that holds a NUL: the first path's first byte (after the 4-byte length at 16).
  std::vector<uint8_t> nul = good;
  nul[20] = 0;
  nul = resealed(nul);
  EXPECT_EQ(gfnt_fontset_deserialize(nul.data(), nul.size(), nullptr, &set, nullptr), GFNT_ERR_CORRUPT);
  // Fields of the first face with a value they cannot have: where they sit follows from the
  // five strings before them (path, family, style, full name, PostScript name).
  size_t at = 16;
  for (int s = 0; s < 5; ++s) {
    at += 4 + (good[at] | (good[at + 1] << 8) | (good[at + 2] << 16));
  }
  const size_t legacy_flag = at;
  const size_t legacy_len = good[at + 1] | (good[at + 2] << 8) | (good[at + 3] << 16);
  const size_t slant_at = at + 1 + 4 + legacy_len + 8 + 2 + 2;
  const size_t axis_present = slant_at + 1 + 4 + 16 + 4;
  for (size_t where : {legacy_flag, slant_at, axis_present}) {
    std::vector<uint8_t> bad = good;
    bad[where] = 7;
    bad = resealed(bad);
    EXPECT_EQ(gfnt_fontset_deserialize(bad.data(), bad.size(), nullptr, &set, nullptr), GFNT_ERR_CORRUPT)
        << "a byte of 7 at " << where;
  }
  // Another version, and not a set at all.
  std::vector<uint8_t> other = good;
  other[7] = '9';
  other = resealed(other);
  EXPECT_EQ(gfnt_fontset_deserialize(other.data(), other.size(), nullptr, &set, nullptr), GFNT_ERR_UNSUPPORTED);
  const std::vector<uint8_t> junk(64, 'x');
  EXPECT_EQ(gfnt_fontset_deserialize(junk.data(), junk.size(), nullptr, &set, nullptr), GFNT_ERR_FORMAT);
  EXPECT_EQ(gfnt_fontset_deserialize(nullptr, 0, nullptr, &set, nullptr), GFNT_ERR_INVALID);
  EXPECT_EQ(set, nullptr);
}

TEST(DiscoverKeep, ARecordKnowsWhetherItsFileHasChanged) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  Set held;
  ASSERT_EQ(scan_one(tree.path(), nullptr, 0, &held.set, nullptr), GFNT_OK);
  const GFNT_FontRecord * rec = find_ending(held.set, "/names.otf");
  ASSERT_NE(rec, nullptr);
  EXPECT_GT(rec->file_size, 0u);
  bool current = false;
  ASSERT_EQ(gfnt_fontset_record_current(rec, &current, nullptr), GFNT_OK);
  EXPECT_TRUE(current);
  // Kept and read back, the record is still current.
  const std::vector<uint8_t> bytes = serialised(held.set);
  Set back;
  ASSERT_EQ(gfnt_fontset_deserialize(bytes.data(), bytes.size(), nullptr, &back.set, nullptr), GFNT_OK);
  ASSERT_EQ(gfnt_fontset_record_current(find_ending(back.set, "/names.otf"), &current, nullptr), GFNT_OK);
  EXPECT_TRUE(current);
  // Appending a byte changes the size.
  {
    FILE * f = fopen(tree.child("names.otf").c_str(), "ab");
    ASSERT_NE(f, nullptr);
    fputc(0, f);
    fclose(f);
  }
  ASSERT_EQ(gfnt_fontset_record_current(rec, &current, nullptr), GFNT_OK);
  EXPECT_FALSE(current);
  // And a file that is gone is not current.
  ASSERT_EQ(unlink(tree.child("bitmap.pcf").c_str()), 0);
  ASSERT_EQ(gfnt_fontset_record_current(find_ending(held.set, "/bitmap.pcf"), &current, nullptr), GFNT_OK);
  EXPECT_FALSE(current);
  EXPECT_EQ(gfnt_fontset_record_current(nullptr, &current, nullptr), GFNT_ERR_INVALID);
}

TEST(DiscoverKeep, EveryAllocationFailureReadingASetIsSurvived) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  const GFNT_FontAlias aliases[] = {{"sans-serif", "Ghoti Fixture Basic"}};
  Set held;
  ASSERT_EQ(scan_one(tree.path(), aliases, 1, &held.set, nullptr), GFNT_OK);
  const std::vector<uint8_t> bytes = serialised(held.set);
  size_t requests = 0;
  {
    gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
    GFNT_FontSet * set = nullptr;
    ASSERT_EQ(gfnt_fontset_deserialize(bytes.data(), bytes.size(), counting.get(), &set, nullptr), GFNT_OK);
    requests = counting.requests();
    gfnt_fontset_free(set);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(requests, 10u);
  for (size_t fail = 0; fail < requests; ++fail) {
    gfnttest::FailingAllocator failing(fail);
    GFNT_FontSet * set = nullptr;
    EXPECT_EQ(gfnt_fontset_deserialize(bytes.data(), bytes.size(), failing.get(), &set, nullptr),
        GFNT_ERR_OOM) << "request " << fail;
    EXPECT_EQ(set, nullptr);
    EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
  }
}

TEST(Discover, ARefusedAllocationFailsTheScanOrChangesNothing) {
  TempTree tree;
  ASSERT_TRUE(keep_tree(tree));
  ASSERT_TRUE(tree.mkdir_p("nested"));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/variable-stat.ttf"), tree.child("nested/stat.ttf")));
  ASSERT_TRUE(copy_file(gfnttest::data("fonts/bitmap.psf"), tree.child("console.psf")));
  ASSERT_TRUE(write_text(tree.child("fonts.dir"),
      "1\r\n\"console.psf\" -misc-Fixed-Bold-O-Condensed--16-160-75-75-c-80-iso8859-1\r\n"));
  ASSERT_TRUE(write_text(tree.child("fonts.alias"),
      "! a comment\nmono -misc-fixed-medium-r-normal--0-0-0-0-p-0-iso8859-1\n\n\"two words\" mono\n"));
  ASSERT_TRUE(write_text(tree.child("nested/broken.ttf"), std::string("\0\1\0\0\0\5", 6)));
  const std::string root = tree.path();
  const char * dirs[] = {root.c_str()};
  const GFNT_FontAlias aliases[] = {{"sans-serif", "Ghoti Fixture Basic"}};

  size_t requests = 0;
  std::vector<uint8_t> expected;
  {
    gfnttest::FailingAllocator counting(static_cast<size_t>(-1));
    GFNT_FontSet * set = nullptr;
    ASSERT_EQ(gfnt_fontset_scan(dirs, 1, aliases, 1, counting.get(), &set, nullptr), GFNT_OK);
    requests = counting.requests();
    expected = serialised(set);
    gfnt_fontset_free(set);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(requests, 50u);
  for (size_t run : {size_t(1), static_cast<size_t>(-1)}) {
    for (size_t fail = 0; fail < requests; ++fail) {
      gfnttest::FailingAllocator failing(fail, run);
      GFNT_FontSet * set = nullptr;
      const GFNT_Result result = gfnt_fontset_scan(dirs, 1, aliases, 1, failing.get(), &set, nullptr);
      if (result == GFNT_OK) {
        EXPECT_EQ(serialised(set), expected) << "request " << fail << " was refused and not missed";
        gfnt_fontset_free(set);
      }
      else {
        EXPECT_EQ(result, GFNT_ERR_OOM) << "request " << fail;
        EXPECT_EQ(set, nullptr);
      }
      EXPECT_EQ(failing.live(), 0u) << "request " << fail << " leaked";
      if (::testing::Test::HasFailure()) {
        return;
      }
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

TEST(Discover, TheSetListsFacesInTheByteOrderOfTheirNamesWhateverOrderTheyWereMade) {
  Fonts fonts;
  Spec spec;
  spec.family = "Family";
  const std::vector<uint8_t> face = face_bytes(spec);
  const std::string bytes(face.begin(), face.end());
  const std::vector<std::string> made = {"m.ttf", "c.ttf", "x.ttf", "a.ttf", "Z.ttf", "k.ttf", "b.ttf", "t.ttf",
      "10.ttf", "2.ttf", "q.ttf", "e.ttf"};
  for (const std::string & name : made) {
    fonts.add_file(name, bytes);
  }
  const GFNT_FontSet * set = fonts.scan();
  std::vector<std::string> listed;
  for (size_t i = 0; i < gfnt_fontset_count(set); i++) {
    const std::string path = gfnt_fontset_at(set, i)->path;
    listed.push_back(path.substr(path.find_last_of("/\\") + 1));
  }
  std::vector<std::string> sorted = made;
  std::sort(sorted.begin(), sorted.end());
  EXPECT_EQ(listed, sorted);
}

