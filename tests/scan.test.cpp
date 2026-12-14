// Checks src/scan.h: the tree and its totals, reading real folders (made under %TEMP% and deleted
// after) on one thread and on many, and the JSON the page gets.
// Built and run by: powershell -ExecutionPolicy Bypass -File build.ps1 -Test
#include "../src/scan.h"

#include <cstdio>
#include <cstdlib>

using namespace scan;

namespace {

int g_failed = 0, g_passed = 0;

void Check(bool ok, const char* what) {
  if (ok) {
    ++g_passed;
  } else {
    std::printf("FAIL: %s\n", what);
    ++g_failed;
  }
}

// A folder item with the given sizes, added to d by hand.
Item& AddItem(Dir* d, std::wstring_view name, uint64_t size, uint64_t alloc) {
  Item it;
  it.nameAt = (uint32_t)d->names.size();
  it.nameLen = (uint32_t)name.size();
  it.size = size;
  it.alloc = alloc;
  d->names += name;
  d->items.push_back(it);
  return d->items.back();
}

Dir* AddSub(Tree& t, Dir* d, std::wstring_view name) {
  AddItem(d, name, 0, 0);
  Dir* s = t.Add(d, (uint32_t)d->items.size() - 1);
  s->state = State::Read;
  return s;
}

// root: big.iso 1000, notes.txt 10, games\ (a.pak 600, b.pak 300, tiny.ini 1), empty\ ; locked\ denied
Tree Sample() {
  Tree t;
  t.Reset(L"D:\\");
  Dir* r = t.Root();
  r->state = State::Read;
  AddItem(r, L"big.iso", 1000, 1024);
  AddItem(r, L"notes.txt", 10, 4096);
  Dir* g = AddSub(t, r, L"games");
  AddItem(g, L"a.pak", 600, 1024);
  AddItem(g, L"b.pak", 300, 512);
  AddItem(g, L"tiny.ini", 1, 0);
  AddSub(t, r, L"empty");
  Dir* l = AddSub(t, r, L"locked");
  l->state = State::Denied;
  t.Totals();
  return t;
}

void TestTree() {
  Tree t = Sample();
  const Dir* r = t.Root();
  Check(r->size == 1911 && r->alloc == 6656, "root totals");
  Check(r->files == 5 && r->dirs == 3, "files and folders under the root");
  Check(r->denied == 1 && r->pending == 0, "denied folders are counted up");
  const Dir* g = t.Get(1);
  Check(r->items[2].size == 901 && r->items[2].alloc == 1536, "a folder's item has its totals");
  Check(t.Path(g) == L"D:\\games", "path under a drive root");
  Check(t.Path(g, L"a.pak") == L"D:\\games\\a.pak", "path of a file");
  Check(t.Path(r) == L"D:\\", "path of the root");

  Tree u;
  u.Reset(L"D:\\Data");
  AddSub(u, u.Root(), L"x");
  Check(u.Path(u.Get(1)) == L"D:\\Data\\x", "path under a folder root");

  t.Clear(t.Root());
  Check(t.Root()->items.empty() && !t.Get(1) && !t.Get(2) && t.Root()->state == State::Pending,
        "clearing a folder lets go of its subfolders");
  t.Totals();
  Check(t.Root()->size == 0 && t.Root()->pending == 1, "a cleared folder is pending");
}

void TestJson() {
  Check(Json(L"a\"b\\c") == L"\"a\\\"b\\\\c\"", "JSON escapes quotes and backslashes");
  Check(Json(L"x\ny\x01") == L"\"x\\u000ay\\u0001\"", "JSON escapes control characters");
  Check(Json(L"\xD83D\xDE00") == L"\"\xD83D\xDE00\"", "a surrogate pair stays");
  Check(Json(std::wstring_view(L"a\xD83D" L"b", 3)) == L"\"a\xFFFD" L"b\"", "a lone surrogate becomes U+FFFD");
  Check(LongPath(L"C:\\x") == L"\\\\?\\C:\\x", "long path for a drive");
  Check(LongPath(L"\\\\srv\\share\\x") == L"\\\\?\\UNC\\srv\\share\\x", "long path for a share");
}

void TestExt() {
  Check(ExtOf(L"Movie.MP4") == L"mp4", "extension in lower case");
  Check(ExtOf(L"archive.tar.gz") == L"gz", "the last extension");
  Check(ExtOf(L".gitignore").empty(), "a leading dot isn't an extension");
  Check(ExtOf(L"README").empty() && ExtOf(L"trailing.").empty(), "no extension");
  Check(ExtOf(L"v1.2 final").empty(), "a space after the dot isn't an extension");
  Check(ExtOf(L"a.abcdefghijklm").empty() && ExtOf(L"a.abcdefghijkl") == L"abcdefghijkl", "12 characters at most");
}

void TestView() {
  Tree t = Sample();
  const Dir* r = t.Root();
  Check(ViewJson(t, r, false, 0, 1000) ==
            L"{\"n\":\"\",\"s\":1911,\"d\":0,\"f\":5,\"c\":["
            L"{\"n\":\"big.iso\",\"s\":1000},"
            L"{\"n\":\"games\",\"s\":901,\"d\":1,\"f\":3,\"c\":[{\"n\":\"a.pak\",\"s\":600},{\"n\":\"b.pak\",\"s\":300},"
            L"{\"n\":\"tiny.ini\",\"s\":1}]},"
            L"{\"n\":\"notes.txt\",\"s\":10},"
            L"{\"n\":\"\",\"s\":0,\"k\":2}]}",
        "the whole tree by file size; empty folders are small items");
  Check(ViewJson(t, r, false, 100, 1000) ==
            L"{\"n\":\"\",\"s\":1911,\"d\":0,\"f\":5,\"c\":["
            L"{\"n\":\"big.iso\",\"s\":1000},"
            L"{\"n\":\"games\",\"s\":901,\"d\":1,\"f\":3,\"c\":[{\"n\":\"a.pak\",\"s\":600},{\"n\":\"b.pak\",\"s\":300},"
            L"{\"n\":\"\",\"s\":1,\"k\":1}]},"
            L"{\"n\":\"\",\"s\":10,\"k\":3}]}",
        "items under the minimum are summed");
  Check(ViewJson(t, r, true, 2000, 1000) ==
            L"{\"n\":\"\",\"s\":6656,\"d\":0,\"f\":5,\"c\":["
            L"{\"n\":\"notes.txt\",\"s\":4096},"
            L"{\"n\":\"\",\"s\":2560,\"k\":4}]}",
        "sizes on disk");
  Check(ViewJson(t, r, false, 0, 4) ==
            L"{\"n\":\"\",\"s\":1911,\"d\":0,\"f\":5,\"c\":["
            L"{\"n\":\"big.iso\",\"s\":1000},"
            L"{\"n\":\"games\",\"s\":901,\"d\":1,\"f\":3},"
            L"{\"n\":\"\",\"s\":10,\"k\":3}]}",
        "the root gives up its smallest items to stay within the node limit; games stays shut");
  Check(ViewJson(t, t.Get(1), false, 0, 1000).starts_with(L"{\"n\":\"\",\"s\":901,\"d\":1,\"f\":3,\"c\":["),
        "a view of a subfolder");
  Check(ViewJson(t, t.Get(3), false, 0, 1000) == L"{\"n\":\"\",\"s\":0,\"d\":3,\"f\":0,\"x\":1,\"c\":[]}",
        "a denied folder says so");
}

void TestTypes() {
  Tree t = Sample();
  Check(TypesJson(t, t.Root(), false, 10) ==
            L"[{\"e\":\"iso\",\"s\":1000,\"c\":1},{\"e\":\"pak\",\"s\":900,\"c\":2},{\"e\":\"txt\",\"s\":10,\"c\":1},"
            L"{\"e\":\"ini\",\"s\":1,\"c\":1}]",
        "file types biggest first");
  Check(TypesJson(t, t.Root(), true, 2) ==
            L"[{\"e\":\"txt\",\"s\":4096,\"c\":1},{\"e\":\"pak\",\"s\":1536,\"c\":2},{\"e\":\"*\",\"s\":1024,\"c\":2}]",
        "past the top ones, the rest together");
}

// ---------- real folders ----------

std::wstring g_temp;

void MakeFile(const std::wstring& path, size_t bytes) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  std::string data(bytes, 'x');
  DWORD put = 0;
  if (bytes) ::WriteFile(f, data.data(), (DWORD)bytes, &put, nullptr);
  CloseHandle(f);
}

void RemoveTree(const std::wstring& dir) {
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring name = fd.cFileName, p = dir + L"\\" + name;
      if (name == L"." || name == L"..") continue;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(p.c_str());  // the junction only
      else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveTree(p);
      else DeleteFileW(p.c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  RemoveDirectoryW(dir.c_str());
}

struct DoneFlag {
  HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ~DoneFlag() { CloseHandle(event); }
};
void OnDone(void* ctx) { SetEvent(static_cast<DoneFlag*>(ctx)->event); }

void ScanAll(Tree& t, int threads) {
  Scanner s;
  DoneFlag flag;
  Check(s.Start(&t, t.Root(), threads, OnDone, &flag), "a scan starts");
  Check(!s.Start(&t, t.Root(), threads, OnDone, &flag) || WaitForSingleObject(flag.event, 0) == WAIT_OBJECT_0,
        "a second scan can't start while one runs");
  Check(WaitForSingleObject(flag.event, 20000) == WAIT_OBJECT_0, "the scan says it's done");
  s.Wait();
  t.Totals();
}

void TestRealFolder() {
  const std::wstring root = g_temp + L"\\small";
  CreateDirectoryW(root.c_str(), nullptr);
  MakeFile(root + L"\\a.txt", 10);
  CreateDirectoryW((root + L"\\sub").c_str(), nullptr);
  MakeFile(root + L"\\sub\\b.bin", 5000);
  CreateDirectoryW((root + L"\\sub\\deep").c_str(), nullptr);
  MakeFile(root + L"\\sub\\deep\\c.mp4", 0);
  // A junction back to sub: following it would count sub twice.
  const std::wstring cmd = L"cmd /c mklink /J \"" + root + L"\\link\" \"" + root + L"\\sub\" >nul";
  const bool linked = _wsystem(cmd.c_str()) == 0;
  Check(linked, "made a junction for the test");

  for (const int threads : {1, 4}) {
    Tree t;
    t.Reset(root);
    ScanAll(t, threads);
    const Dir* r = t.Root();
    Check(r->state == State::Read, "the root was read");
    Check(r->size == 5010, "file sizes add up (the junction is skipped)");
    Check(r->files == 3 && r->dirs == 2, "three files in two folders");
    Check(r->alloc >= 5000, "the size on disk is at least the bigger file");
    Check(r->denied == 0 && r->pending == 0, "nothing unread");
    std::wstring names;
    for (const auto& it : r->items) names += std::wstring(r->Name(it)) + L"|";
    Check(names.find(L"link|") == std::wstring::npos, "the junction isn't listed");
  }
}

void TestManyFolders() {
  const std::wstring root = g_temp + L"\\many";
  CreateDirectoryW(root.c_str(), nullptr);
  for (int i = 0; i < 40; ++i) {
    const std::wstring d = root + L"\\d" + std::to_wstring(i);
    CreateDirectoryW(d.c_str(), nullptr);
    for (int j = 0; j < 5; ++j) {
      const std::wstring e = d + L"\\e" + std::to_wstring(j);
      CreateDirectoryW(e.c_str(), nullptr);
      MakeFile(e + L"\\f.dat", 100 + i);
    }
  }
  Tree t;
  t.Reset(root);
  ScanAll(t, 8);
  const Dir* r = t.Root();
  uint64_t want = 0;
  for (int i = 0; i < 40; ++i) want += 5 * (100 + i);
  Check(r->size == want, "eight threads find every file's size");
  Check(r->files == 200 && r->dirs == 240, "eight threads find every file and folder");
  bool ordered = true;
  for (const auto& d : t.dirs)
    if (d && d->parent && d->parent->id >= d->id) ordered = false;
  Check(ordered, "a subfolder's id is above its folder's");

  // Reading one folder again keeps the rest and gets the same totals.
  Scanner s;
  DoneFlag flag;
  Dir* d7 = nullptr;
  for (const auto& it : r->items)
    if (r->Name(it) == L"d7") d7 = it.dir;
  MakeFile(root + L"\\d7\\e0\\more.dat", 1000);
  Check(d7 && s.Start(&t, d7, 4, OnDone, &flag), "a rescan of one folder starts");
  WaitForSingleObject(flag.event, 20000);
  s.Wait();
  t.Totals();
  Check(r->size == want + 1000 && r->files == 201 && r->dirs == 240, "a rescan of one folder updates the totals");
}

void TestMissing() {
  Tree t;
  t.Reset(g_temp + L"\\does-not-exist");
  ScanAll(t, 2);
  Check(t.Root()->state == State::Denied && t.Root()->denied == 1, "a folder that can't be opened is denied");
}

}  // namespace

int main() {
  TestTree();
  TestJson();
  TestExt();
  TestView();
  TestTypes();

  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  g_temp = std::wstring(tmp) + L"disk-map-test-" + std::to_wstring(GetCurrentProcessId());
  CreateDirectoryW(g_temp.c_str(), nullptr);
  TestRealFolder();
  TestManyFolders();
  TestMissing();
  RemoveTree(g_temp);

  std::printf("%d passed, %d failed\n", g_passed, g_failed);
  return g_failed ? 1 : 0;
}
