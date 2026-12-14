// Disk Map: one Win32 window hosting one WebView2 that shows src/ui.html (resource 2 in res/app.rc).
// The page draws everything. This file makes the window, keeps the view behaving like an app
// rather than a browser, and does what a page can't do on its own:
// - list the drives, and ask for a folder;
// - read a folder and everything in it on several threads (src/scan.h), and answer the page's
//   questions about the tree that builds: the part of a folder worth drawing, its file types;
// - open folders in Explorer, show Windows' Properties, copy paths, restart as administrator;
// - keep the settings (written by the page) and the window's place in %LOCALAPPDATA%\DiskMap;
// - say its own words in the page's language, and tell the page Windows' choice.
// Every request from the page is handled through kRequestMsg, outside the WebView2 callback, since a
// modal dialog inside that callback can hang the view; this also keeps requests in order.
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl.h>

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "scan.h"
#include "version.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using scan::Json;
using scan::Num;

namespace {

constexpr wchar_t kClass[] = L"Weili920.DiskMap";
constexpr int kUiResource = 2;  // res/app.rc
// The page's --chrome color in each theme (src/ui.html), shown before the page first paints.
constexpr COLORREF kDarkChrome = RGB(0x17, 0x19, 0x1e), kLightChrome = RGB(0xee, 0xf0, 0xf3);
// Client sizes in CSS pixels: on first opening, and the smallest allowed.
constexpr int kStartW = 1180, kStartH = 760, kMinW = 640, kMinH = 420;
constexpr UINT kRequestMsg = WM_APP + 1;   // lParam: new std::wstring, a message from the page
constexpr UINT kScanDoneMsg = WM_APP + 2;  // the scanner's last thread is done
constexpr UINT kPostMsg = WM_APP + 3;      // lParam: new std::wstring, JSON for the page from another thread
constexpr UINT_PTR kProgressTimer = 1;
constexpr size_t kTopTypes = 80;  // file types listed one by one; the rest are summed

// What this file says itself, in each UI language (src/ui.html's WORDS has the page's). {1}: what
// Fill puts in.
struct Words {
  const wchar_t* lang;  // as the page names it
  LANGID langId;        // for Windows' own error messages
  const wchar_t *appName, *needRuntime, *noWebView, *pickTitle, *notFolder, *error;
};
constexpr Words kEnglish{
    L"en", MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), L"Disk Map",
    L"Disk Map needs the Microsoft Edge WebView2 Runtime (built into Windows 11). Install it, then open Disk Map again.",
    L"WebView2 couldn't start.", L"Choose a folder to map", L"This isn't a folder.", L"Error {1}"};
constexpr Words kChinese{
    L"zh-TW", MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL), L"磁碟地圖",  // 0x0404
    L"這個程式需要 Microsoft Edge WebView2 Runtime（Windows 11 已內建）。請先安裝，再重新開啟。",
    L"WebView2 無法啟動。", L"選擇要分析的資料夾", L"這不是資料夾。", L"錯誤 {1}"};

struct Saved {  // window.bin
  WINDOWPLACEMENT place;
  COLORREF chrome;
  BOOL dark;
  wchar_t lang[8];  // the page's language setting: auto, en or zh-TW
};

HWND g_hwnd = nullptr;
HBRUSH g_brush = nullptr;
ComPtr<ICoreWebView2Controller> g_ctl;
ComPtr<ICoreWebView2> g_view;
std::wstring g_dir;      // DataDir()
std::wstring g_argPath;  // a folder named on the command line, scanned at start
bool g_loaded = false;   // the page has loaded: no navigation after that
bool g_ready = false;    // the page said "ready" and was sent "init"
Saved g_saved{};
const Words* g_words = &kEnglish;  // the UI language's: WordsFor(g_saved.lang)

scan::Tree g_tree;
scan::Scanner g_scanner;
uint32_t g_scanId = 0;        // the folder being read (0: the whole tree)
ULONGLONG g_scanStart = 0;    // GetTickCount64 when it began
std::wstring g_lastScanned;   // the last "scanned" message, for a page that loads again

// The UI language Windows asks for: the top of the user's preferred languages (Settings › Time &
// language › Language & region), not the display language, which can be English with Chinese
// preferred. Traditional Chinese for zh-Hant, zh-TW, zh-HK and zh-MO; English for anything else.
const Words& WindowsWords() {
  constexpr wchar_t kKey[] = L"Control Panel\\International\\User Profile";
  std::wstring top;
  DWORD size = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, kKey, L"Languages", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS &&
      size) {
    std::wstring list(size / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, L"Languages", RRF_RT_REG_MULTI_SZ, nullptr, list.data(), &size) ==
        ERROR_SUCCESS)
      top = list.c_str();  // the first of the list
  }
  if (top.empty()) {  // no list: the display language
    wchar_t name[LOCALE_NAME_MAX_LENGTH];
    if (LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0)) top = name;
  }
  const auto has = [&](const wchar_t* part) { return top.find(part) != std::wstring::npos; };
  const bool zh = top.rfind(L"zh", 0) == 0 && (top.size() == 2 || top[2] == L'-');
  return zh && !has(L"Hans") && (has(L"Hant") || has(L"-TW") || has(L"-HK") || has(L"-MO")) ? kChinese : kEnglish;
}

// The words for the page's language setting: "en", "zh-TW", or "auto" (or none yet) for Windows' choice.
const Words& WordsFor(const std::wstring& setting) {
  if (setting == kEnglish.lang) return kEnglish;
  if (setting == kChinese.lang) return kChinese;
  return WindowsWords();
}

// `pattern` with {1}, {2}... replaced by `args`.
std::wstring Fill(const wchar_t* pattern, std::initializer_list<std::wstring> args) {
  std::wstring s = pattern;
  int i = 0;
  for (const auto& a : args) {
    const std::wstring mark = L"{" + std::to_wstring(++i) + L"}";
    if (const size_t at = s.find(mark); at != std::wstring::npos) s.replace(at, mark.size(), a);
  }
  return s;
}

void Fatal(const wchar_t* msg) { MessageBoxW(g_hwnd, msg, g_words->appName, MB_ICONERROR); }

int Scale(int css, UINT dpi) { return MulDiv(css, dpi, 96); }

std::wstring Wide(const std::string& s) {
  if (s.empty()) return {};
  std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
  return w;
}

std::string Utf8(const std::wstring& w) {
  if (w.empty()) return {};
  std::string s(WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), (int)s.size(), nullptr, nullptr);
  return s;
}

void Post(const std::wstring& json) {
  if (g_view) g_view->PostWebMessageAsJson(json.c_str());
}

// From another thread: the UI thread passes it on.
void PostFromThread(const std::wstring& json) {
  auto m = std::make_unique<std::wstring>(json);
  if (PostMessageW(g_hwnd, kPostMsg, 0, (LPARAM)m.get())) m.release();
}

// An answer to a request the page numbered `req`.
void Reply(const std::wstring& req, const std::wstring& fields) { Post(L"{\"re\":" + Json(req) + L"," + fields + L"}"); }

// `s` cut at its first n - 1 line breaks: always n parts, empty where `s` ran out.
std::vector<std::wstring> Split(const std::wstring& s, size_t n) {
  std::vector<std::wstring> parts;
  size_t at = 0;
  while (parts.size() + 1 < n) {
    const size_t nl = s.find(L'\n', at);
    if (nl == std::wstring::npos) break;
    parts.push_back(s.substr(at, nl - at));
    at = nl + 1;
  }
  parts.push_back(at <= s.size() ? s.substr(at) : L"");
  parts.resize(n);
  return parts;
}

std::vector<std::wstring> Lines(const std::wstring& s) {
  std::vector<std::wstring> lines;
  size_t at = 0;
  while (at < s.size()) {
    size_t nl = s.find(L'\n', at);
    if (nl == std::wstring::npos) nl = s.size();
    if (nl > at) lines.push_back(s.substr(at, nl - at));
    at = nl + 1;
  }
  return lines;
}

uint64_t ToNum(const std::wstring& s) { return wcstoull(s.c_str(), nullptr, 10); }

// Windows' own words for an error code: in the UI language if Windows has that language, else in its own.
std::wstring ErrorText(DWORD err) {
  wchar_t* buf = nullptr;
  for (const DWORD lang : {(DWORD)g_words->langId, 0ul}) {
    if (FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, err, lang, (LPWSTR)&buf, 0, nullptr))
      break;
  }
  std::wstring s = buf ? buf : Fill(g_words->error, {std::to_wstring(err)});
  LocalFree(buf);
  while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
  return s;
}

std::wstring FullPath(const std::wstring& p) {
  const DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
  if (!n) return p;
  std::wstring full(n, L'\0');
  full.resize(GetFullPathNameW(p.c_str(), n, full.data(), nullptr));
  return full;
}

// A path as Windows takes it: "C:" alone would mean the current folder on C:, not its root. A
// quote can't be in a path: one at the end is what the command line makes of "C:\" (\" is a quote).
std::wstring CleanPath(std::wstring raw) {
  while (!raw.empty() && (raw.back() == L'"' || raw.back() == L' ')) raw.pop_back();
  std::wstring p = raw.size() == 2 && raw[1] == L':' ? raw + L'\\' : raw;
  p = FullPath(p);
  while (p.size() > 3 && p.back() == L'\\') p.pop_back();  // "C:\" keeps it
  return p;
}

// The folder a file is in ("C:\" for "C:\x.txt").
std::wstring ParentOf(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return path;
  return path.substr(0, slash == 2 && path[1] == L':' ? 3 : slash);
}

bool IsFolder(const std::wstring& path) {
  const DWORD a = GetFileAttributesW(scan::LongPath(path).c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// ---------- our own data: %LOCALAPPDATA%\DiskMap ----------

// Where WebView2 keeps its cache and the page its settings: away from the exe, so the exe can sit
// anywhere on its own. Empty if Windows can't say (then nothing is remembered).
std::wstring DataDir() {
  PWSTR base = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) dir = std::wstring(base) + L"\\DiskMap";
  CoTaskMemFree(base);
  return dir;
}

// The whole file, or empty if it can't be read.
std::string ReadAll(const std::wstring& path) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return {};
  std::string s;
  LARGE_INTEGER size;
  if (GetFileSizeEx(f, &size) && size.QuadPart < (16 << 20)) {
    s.resize((size_t)size.QuadPart);
    DWORD got = 0;
    if (!ReadFile(f, s.data(), (DWORD)s.size(), &got, nullptr) || got != s.size()) s.clear();
  }
  CloseHandle(f);
  return s;
}

// Writes through a temporary file, so the old file stays whole if this fails halfway.
bool WriteAll(const std::wstring& path, const std::string& data) {
  const std::wstring tmp = path + L".tmp";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD put = 0;
  const bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &put, nullptr) && put == data.size();
  CloseHandle(f);
  if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
  DeleteFileW(tmp.c_str());
  return false;
}

void SaveData(const std::wstring& name, const std::string& data) {
  if (g_dir.empty()) return;
  CreateDirectoryW(g_dir.c_str(), nullptr);
  WriteAll(g_dir + L"\\" + name, data);
}

void SaveWindow() {
  g_saved.place.length = sizeof g_saved.place;
  if (GetWindowPlacement(g_hwnd, &g_saved.place))
    SaveData(L"window.bin", std::string(reinterpret_cast<const char*>(&g_saved), sizeof g_saved));
}

// ---------- drives ----------

// Every drive with something in it, posted to the page after each one (a network drive can take a
// while to answer): local drives first.
DWORD WINAPI DrivesThread(void*) {
  SetThreadErrorMode(SEM_FAILCRITICALERRORS, nullptr);  // no "insert a disk" box for an empty card reader
  wchar_t roots[1024] = L"";
  const DWORD n = GetLogicalDriveStringsW(1023, roots);
  std::wstring list;
  for (int pass = 0; pass < 2 && n && n < 1024; ++pass) {
    for (const wchar_t* p = roots; *p; p += wcslen(p) + 1) {
      const UINT type = GetDriveTypeW(p);
      if ((type == DRIVE_REMOTE) != (pass == 1)) continue;
      const wchar_t* kind = type == DRIVE_FIXED       ? L"fixed"
                            : type == DRIVE_REMOVABLE ? L"removable"
                            : type == DRIVE_REMOTE    ? L"network"
                            : type == DRIVE_CDROM     ? L"cdrom"
                            : type == DRIVE_RAMDISK   ? L"ram"
                                                      : nullptr;
      if (!kind) continue;
      wchar_t label[MAX_PATH + 1] = L"", fs[MAX_PATH + 1] = L"";
      if (!GetVolumeInformationW(p, label, MAX_PATH + 1, nullptr, nullptr, nullptr, fs, MAX_PATH + 1) &&
          type != DRIVE_REMOTE)
        continue;  // no disc or card in it
      ULARGE_INTEGER avail{}, total{}, free{};
      GetDiskFreeSpaceExW(p, &avail, &total, &free);
      if (!list.empty()) list += L',';
      list += L"{\"root\":" + Json(p) + L",\"label\":" + Json(label) + L",\"type\":\"" + kind + L"\",\"fs\":" + Json(fs) +
              L",\"total\":" + Num(total.QuadPart) + L",\"free\":" + Num(free.QuadPart) + L"}";
      PostFromThread(L"{\"type\":\"drives\",\"done\":false,\"drives\":[" + list + L"]}");
    }
  }
  PostFromThread(L"{\"type\":\"drives\",\"done\":true,\"drives\":[" + list + L"]}");
  return 0;
}

// ---------- scanning ----------

// How many folders to read at once: many on an SSD, few where the disk has to seek, some on the network.
int ThreadsFor(const std::wstring& path) {
  if (path.starts_with(L"\\\\")) return 4;
  wchar_t vol[MAX_PATH], name[64];
  if (!GetVolumePathNameW(path.c_str(), vol, MAX_PATH) || GetDriveTypeW(vol) == DRIVE_REMOTE) return 4;
  if (!GetVolumeNameForVolumeMountPointW(vol, name, 64)) return 4;
  if (const size_t len = wcslen(name); len && name[len - 1] == L'\\') name[len - 1] = 0;  // the volume, not its root
  HANDLE h = CreateFileW(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return 4;
  STORAGE_PROPERTY_QUERY q{};
  q.PropertyId = StorageDeviceSeekPenaltyProperty;
  q.QueryType = PropertyStandardQuery;
  DEVICE_SEEK_PENALTY_DESCRIPTOR d{};
  DWORD got = 0;
  const BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr);
  CloseHandle(h);
  return !ok ? 4 : d.IncursSeekPenalty ? 2 : 8;
}

// The used space of the drive `path` is the root of, else 0: how far a scan of it has come.
uint64_t UsedIfRoot(const std::wstring& path) {
  wchar_t vol[MAX_PATH];
  const std::wstring withSlash = path.back() == L'\\' ? path : path + L"\\";
  ULARGE_INTEGER avail{}, total{}, free{};
  if (GetVolumePathNameW(path.c_str(), vol, MAX_PATH) && _wcsicmp(vol, withSlash.c_str()) == 0 &&
      GetDiskFreeSpaceExW(vol, &avail, &total, &free))
    return total.QuadPart - free.QuadPart;
  return 0;
}

void OnScanDone(void*) { PostMessageW(g_hwnd, kScanDoneMsg, 0, 0); }

void BeginScan(scan::Dir* d) {
  g_scanId = d->id;
  g_scanStart = GetTickCount64();
  const std::wstring path = g_tree.Path(d);
  const uint64_t used = UsedIfRoot(path);
  if (!g_scanner.Start(&g_tree, d, ThreadsFor(path), OnScanDone, nullptr)) return;
  Post(L"{\"type\":\"scanning\",\"dir\":" + Num(d->id) + L",\"path\":" + Json(path) + L",\"used\":" + Num(used) + L"}");
  SetTimer(g_hwnd, kProgressTimer, 200, nullptr);
}

// "scan": a new tree for the folder at `raw`.
void StartScan(const std::wstring& raw) {
  if (g_scanner.Busy() || raw.empty()) return;
  const std::wstring path = CleanPath(raw);
  const DWORD a = GetFileAttributesW(scan::LongPath(path).c_str());
  if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
    const std::wstring why = a == INVALID_FILE_ATTRIBUTES ? ErrorText(GetLastError()) : g_words->notFolder;
    Post(L"{\"type\":\"scan-error\",\"path\":" + Json(path) + L",\"error\":" + Json(why) + L"}");
    return;
  }
  g_tree.Reset(path);
  BeginScan(g_tree.Root());
}

void SendProgress() {
  const scan::Dir* cur = g_scanner.progress.current;
  Post(L"{\"type\":\"progress\",\"files\":" + Num(g_scanner.progress.files) + L",\"dirs\":" +
       Num(g_scanner.progress.dirs) + L",\"alloc\":" + Num(g_scanner.progress.alloc) + L",\"ms\":" +
       Num(GetTickCount64() - g_scanStart) + L",\"current\":" + Json(cur ? g_tree.Path(cur) : L"") + L"}");
}

void ScanDone() {
  g_scanner.Wait();
  KillTimer(g_hwnd, kProgressTimer);
  g_tree.Totals();
  const scan::Dir* r = g_tree.Root();
  const scan::Dir* d = g_tree.Get(g_scanId);
  ULARGE_INTEGER avail{}, total{}, free{};
  GetDiskFreeSpaceExW(scan::LongPath(g_tree.rootPath).c_str(), &avail, &total, &free);
  g_lastScanned = L"{\"type\":\"scanned\",\"dir\":" + Num(g_scanId) + L",\"path\":" + Json(d ? g_tree.Path(d) : L"") +
                  L",\"root\":" + Json(g_tree.rootPath) + L",\"ms\":" + Num(GetTickCount64() - g_scanStart) +
                  L",\"stopped\":" + (g_scanner.Stopped() ? L"true" : L"false") + L",\"size\":" + Num(r->size) +
                  L",\"alloc\":" + Num(r->alloc) + L",\"files\":" + Num(r->files) + L",\"dirs\":" + Num(r->dirs) +
                  L",\"denied\":" + Num(r->denied) + L",\"pending\":" + Num(r->pending) + L",\"volTotal\":" +
                  Num(total.QuadPart) + L",\"volFree\":" + Num(free.QuadPart) + L"}";
  Post(g_lastScanned);
}

// "view\n<req>\n<dir id>\n<alloc|size>\n<min area>\n<area>\n<max nodes>": the folder's path, the
// folders from the scanned one down to it, and the part of it worth drawing on `area` pixels when
// nothing under `min area` pixels is (scan.h's ViewJson).
void View(const std::wstring& rest) {
  const auto f = Split(rest, 6);
  if (g_scanner.Busy()) return Reply(f[0], L"\"busy\":true");
  const scan::Dir* d = f[1].empty() ? nullptr : g_tree.Get(ToNum(f[1]));
  if (!d) return Reply(f[0], L"\"missing\":true");
  const bool alloc = f[2] != L"size";
  const uint64_t minArea = std::min<uint64_t>(ToNum(f[3]), 10000), area = std::max<uint64_t>(ToNum(f[4]), 1);
  const size_t maxNodes = (size_t)std::clamp<uint64_t>(ToNum(f[5]), 100, 200000);
  const uint64_t minBytes = (alloc ? d->alloc : d->size) / area * minArea;
  std::vector<const scan::Dir*> chain;
  for (const scan::Dir* x = d; x; x = x->parent) chain.push_back(x);
  std::wstring trail = L"[";
  for (size_t i = chain.size(); i-- > 0;) {
    const scan::Dir* x = chain[i];
    const std::wstring name = x->parent ? std::wstring(x->parent->Name(x->parent->items[x->slot])) : g_tree.rootPath;
    trail += (trail.size() > 1 ? L"," : L"") + std::wstring(L"{\"n\":") + Json(name) + L",\"d\":" + Num(x->id) + L"}";
  }
  Reply(f[0], L"\"path\":" + Json(g_tree.Path(d)) + L",\"trail\":" + trail + L"],\"denied\":" + Num(d->denied) +
                  L",\"pending\":" + Num(d->pending) + L",\"root\":" + scan::ViewJson(g_tree, d, alloc, minBytes, maxNodes));
}

// The path of an item the page names by its folder's id and its own name ("" for the folder itself).
std::wstring ItemPath(const std::wstring& dirId, const std::wstring& name) {
  const scan::Dir* d = dirId.empty() || g_scanner.Busy() ? nullptr : g_tree.Get(ToNum(dirId));
  return d ? g_tree.Path(d, name) : L"";
}

// ---------- the rest the page asks for ----------

void SetClipboard(const std::wstring& text) {
  if (!OpenClipboard(g_hwnd)) return;
  EmptyClipboard();
  const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
    memcpy(GlobalLock(mem), text.c_str(), bytes);
    GlobalUnlock(mem);
    if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
  }
  CloseClipboard();
}

// A folder opens in Explorer; a file's folder opens with it selected.
void OpenInExplorer(const std::wstring& path, bool folder) {
  if (path.empty()) return;
  if (folder) {
    ShellExecuteW(g_hwnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  } else if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str())) {
    SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
    ILFree(pidl);
  }
}

std::wstring ShellItemPath(IShellItem* item) {
  PWSTR p = nullptr;
  std::wstring path;
  if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) path = p;
  CoTaskMemFree(p);
  return path;
}

// "pick\n<req>": asks for a folder; the reply has its "path", or "cancelled".
void PickFolder(const std::wstring& req) {
  ComPtr<IFileOpenDialog> d;
  std::wstring path;
  if (SUCCEEDED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
    FILEOPENDIALOGOPTIONS o = 0;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    d->SetTitle(g_words->pickTitle);
    ComPtr<IShellItem> item;
    if (d->Show(g_hwnd) == S_OK && SUCCEEDED(d->GetResult(&item))) path = ShellItemPath(item.Get());
  }
  Reply(req, path.empty() ? L"\"cancelled\":true" : L"\"path\":" + Json(path));
}

bool IsElevated() {
  HANDLE token = nullptr;
  TOKEN_ELEVATION e{};
  DWORD got = 0;
  const bool yes = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
                   GetTokenInformation(token, TokenElevation, &e, sizeof e, &got) && e.TokenIsElevated;
  if (token) CloseHandle(token);
  return yes;
}

// The same exe as administrator, mapping `path`; this window closes if it starts.
void Elevate(const std::wstring& path) {
  wchar_t exe[MAX_PATH];
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return;
  std::wstring args = L"\"" + path;
  if (!path.empty() && path.back() == L'\\') args += L'\\';  // so "C:\" doesn't end in an escaped quote
  args += L'"';
  SaveWindow();  // the new one opens where this one is
  SHELLEXECUTEINFOW sei{sizeof sei};
  sei.lpVerb = L"runas";
  sei.lpFile = exe;
  sei.lpParameters = args.c_str();
  sei.hwnd = g_hwnd;
  sei.nShow = SW_SHOWNORMAL;
  if (ShellExecuteExW(&sei)) DestroyWindow(g_hwnd);
}

// The title bar and the window behind the page take the page's theme and its --chrome color.
void ApplyTheme(BOOL dark, COLORREF chrome) {
  g_saved.dark = dark;
  g_saved.chrome = chrome;
  DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  DwmSetWindowAttribute(g_hwnd, 35 /* DWMWA_CAPTION_COLOR, Windows 11 */, &chrome, sizeof chrome);
  HBRUSH old = g_brush;
  g_brush = CreateSolidBrush(chrome);
  SetClassLongPtrW(g_hwnd, GCLP_HBRBACKGROUND, (LONG_PTR)g_brush);
  if (old) DeleteObject(old);
  ComPtr<ICoreWebView2Controller2> c2;
  if (g_ctl && SUCCEEDED(g_ctl.As(&c2)))
    c2->put_DefaultBackgroundColor({255, GetRValue(chrome), GetGValue(chrome), GetBValue(chrome)});
}

// "init": the version, Windows' language, the saved settings, whether this runs as administrator,
// and a folder to map at once; or, for
// a page that loads again (its process died), the tree it had ("scanned") or the scan going on.
void SendInit() {
  std::wstring again = L"null";
  if (g_scanner.Busy()) again = L"{\"type\":\"scanning\",\"dir\":" + Num(g_scanId) + L",\"path\":" +
                                Json(g_tree.Path(g_tree.Get(g_scanId))) + L",\"used\":0}";
  else if (!g_lastScanned.empty()) again = g_lastScanned;
  Post(L"{\"type\":\"init\",\"version\":\"" APP_VERSION L"\",\"winLang\":" + Json(WindowsWords().lang) +
       L",\"state\":" + Json(g_dir.empty() ? L"" : Wide(ReadAll(g_dir + L"\\settings.json"))) + L",\"path\":" +
       Json(g_argPath) + L",\"admin\":" + (IsElevated() ? L"true" : L"false") + L",\"again\":" + again + L"}");
  g_argPath.clear();
}

// One message from the page: a verb on the first line, then its fields, one per line, the last of
// which may run over many lines. Those with a reply carry a request number first.
void Handle(const std::wstring& m) {
  const size_t nl = m.find(L'\n');
  const std::wstring verb = m.substr(0, nl);
  const std::wstring rest = nl == std::wstring::npos ? L"" : m.substr(nl + 1);
  if (verb == L"ready") {
    g_ready = true;
    SendInit();
  } else if (verb == L"state") {
    SaveData(L"settings.json", Utf8(rest));
  } else if (verb == L"drives") {
    if (HANDLE t = CreateThread(nullptr, 0, DrivesThread, nullptr, 0, nullptr)) CloseHandle(t);
  } else if (verb == L"pick") {
    PickFolder(rest);
  } else if (verb == L"scan") {  // scan\n<path>
    StartScan(rest);
  } else if (verb == L"rescan") {  // rescan\n<dir id>: read one folder of the tree again
    if (scan::Dir* d = rest.empty() || g_scanner.Busy() ? nullptr : g_tree.Get(ToNum(rest))) BeginScan(d);
  } else if (verb == L"stop") {
    g_scanner.Stop();
  } else if (verb == L"view") {
    View(rest);
  } else if (verb == L"types") {  // types\n<req>\n<dir id>\n<alloc|size>
    const auto f = Split(rest, 3);
    const scan::Dir* d = f[1].empty() || g_scanner.Busy() ? nullptr : g_tree.Get(ToNum(f[1]));
    Reply(f[0], d ? L"\"types\":" + scan::TypesJson(g_tree, d, f[2] != L"size", kTopTypes) : L"\"missing\":true");
  } else if (verb == L"open") {  // open\n<dir id>\n<name or "">
    const auto f = Split(rest, 2);
    OpenInExplorer(ItemPath(f[0], f[1]), f[1].empty());
  } else if (verb == L"copy-path") {  // copy-path\n<dir id>\n<name or "">
    const auto f = Split(rest, 2);
    if (const std::wstring p = ItemPath(f[0], f[1]); !p.empty()) SetClipboard(p);
  } else if (verb == L"properties") {  // properties\n<dir id>\n<name or "">
    const auto f = Split(rest, 2);
    if (const std::wstring p = ItemPath(f[0], f[1]); !p.empty()) SHObjectProperties(g_hwnd, SHOP_FILEPATH, p.c_str(), nullptr);
  } else if (verb == L"elevate") {  // elevate\n<path>
    Elevate(rest);
  } else if (verb == L"title") {
    SetWindowTextW(g_hwnd, rest.c_str());
  } else if (verb == L"lang") {  // lang\n<auto|en|zh-TW>: the page's setting, kept for the next start too
    wcsncpy_s(g_saved.lang, rest.c_str(), _TRUNCATE);
    g_words = &WordsFor(g_saved.lang);
  } else if (verb == L"theme") {  // theme\n<dark|light>\n#rrggbb
    const auto f = Split(rest, 2);
    if (f[1].size() == 7 && f[1][0] == L'#') {
      const unsigned long c = wcstoul(f[1].c_str() + 1, nullptr, 16);
      ApplyTheme(f[0] == L"dark", RGB(c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF));
    }
  } else if (verb == L"drop") {  // drop\n<path>...: filled in by OnPageMessage. A file maps its folder.
    const auto paths = Lines(rest);
    if (!paths.empty()) StartScan(IsFolder(paths[0]) ? paths[0] : ParentOf(paths[0]));
  }
}

// ---------- the view ----------

HRESULT OnPageMessage(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* e) {
  LPWSTR raw = nullptr;
  if (FAILED(e->TryGetWebMessageAsString(&raw)) || !raw) return S_OK;
  auto m = std::make_unique<std::wstring>(raw);
  CoTaskMemFree(raw);
  if (*m == L"drop") {  // the page passed the dropped File objects along: their paths
    ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> e2;
    ComPtr<ICoreWebView2ObjectCollectionView> objects;
    UINT32 n = 0;
    if (SUCCEEDED(e->QueryInterface(IID_PPV_ARGS(&e2))) && SUCCEEDED(e2->get_AdditionalObjects(&objects)) && objects)
      objects->get_Count(&n);
    for (UINT32 i = 0; i < n; ++i) {
      ComPtr<IUnknown> o;
      ComPtr<ICoreWebView2File> file;
      LPWSTR path = nullptr;
      if (SUCCEEDED(objects->GetValueAtIndex(i, &o)) && SUCCEEDED(o.As(&file)) && SUCCEEDED(file->get_Path(&path))) {
        *m += L'\n';
        *m += path;
      }
      CoTaskMemFree(path);
    }
  }
  if (PostMessageW(g_hwnd, kRequestMsg, 0, (LPARAM)m.get())) m.release();
  return S_OK;
}

// No browser menu on a right click: the page has its own.
HRESULT OnContextMenu(ICoreWebView2*, ICoreWebView2ContextMenuRequestedEventArgs* e) {
  ComPtr<ICoreWebView2ContextMenuTarget> target;
  BOOL editable = FALSE;
  if (SUCCEEDED(e->get_ContextMenuTarget(&target))) target->get_IsEditable(&editable);
  if (!editable) e->put_Handled(TRUE);
  return S_OK;
}

std::wstring LoadUi() {
  HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kUiResource), RT_RCDATA);
  HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
  const char* p = mem ? static_cast<const char*>(LockResource(mem)) : nullptr;
  if (!p) return {};
  std::string page(p, SizeofResource(nullptr, res));
  if (page.starts_with("\xEF\xBB\xBF")) page.erase(0, 3);
  return Wide(page);
}

void Navigate() {
  g_loaded = g_ready = false;
  g_view->NavigateToString(LoadUi().c_str());
}

HRESULT OnController(HRESULT hr, ICoreWebView2Controller* raw) {
  if (SUCCEEDED(hr) && raw) {
    g_ctl = raw;
    g_ctl->get_CoreWebView2(&g_view);
  }
  if (!g_view) {
    Fatal(g_words->noWebView);
    PostQuitMessage(1);
    return S_OK;
  }
  ApplyTheme(g_saved.dark, g_saved.chrome);

  ComPtr<ICoreWebView2Settings> s;
  if (SUCCEEDED(g_view->get_Settings(&s))) {
    s->put_AreDevToolsEnabled(FALSE);
    s->put_IsStatusBarEnabled(FALSE);
    s->put_IsZoomControlEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> s3;  // no browser F5, Ctrl+F...: the page handles its keys
    if (SUCCEEDED(s.As(&s3))) s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    ComPtr<ICoreWebView2Settings4> s4;
    if (SUCCEEDED(s.As(&s4))) {
      s4->put_IsGeneralAutofillEnabled(FALSE);
      s4->put_IsPasswordAutosaveEnabled(FALSE);
    }
    ComPtr<ICoreWebView2Settings5> s5;  // a touchpad pinch doesn't zoom the page
    if (SUCCEEDED(s.As(&s5))) s5->put_IsPinchZoomEnabled(FALSE);
    ComPtr<ICoreWebView2Settings6> s6;
    if (SUCCEEDED(s.As(&s6))) s6->put_IsSwipeNavigationEnabled(FALSE);
  }
  EventRegistrationToken token;
  ComPtr<ICoreWebView2_11> v11;
  if (SUCCEEDED(g_view.As(&v11)))
    v11->add_ContextMenuRequested(Callback<ICoreWebView2ContextMenuRequestedEventHandler>(OnContextMenu).Get(), &token);
  g_view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(OnPageMessage).Get(), &token);
  // Once the page is up nothing may replace it: a folder dropped where the page didn't catch it
  // would otherwise be opened as a web page.
  g_view->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) {
                                       if (g_loaded) a->put_Cancel(TRUE);
                                       return S_OK;
                                     }).Get(),
                                 &token);
  g_view->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                      [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) {
                                        g_loaded = true;
                                        return S_OK;
                                      }).Get(),
                                  &token);
  g_view->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) {
                                       a->put_Handled(TRUE);
                                       return S_OK;
                                     }).Get(),
                                 &token);
  // If the page's process dies, load it again: the map comes back from the tree, which lives here.
  g_view->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
                                [](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* a) {
                                  COREWEBVIEW2_PROCESS_FAILED_KIND kind;
                                  if (SUCCEEDED(a->get_ProcessFailedKind(&kind)) &&
                                      kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED)
                                    Navigate();
                                  return S_OK;
                                }).Get(),
                            &token);

  RECT rc;
  GetClientRect(g_hwnd, &rc);
  g_ctl->put_Bounds(rc);
  Navigate();
  g_ctl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  return S_OK;
}

HRESULT OnEnvironment(HRESULT hr, ICoreWebView2Environment* env) {
  if (SUCCEEDED(hr) && env)
    hr = env->CreateCoreWebView2Controller(
        g_hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(OnController).Get());
  if (FAILED(hr) || !env) {
    Fatal(g_words->needRuntime);
    PostQuitMessage(1);
  }
  return S_OK;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case kRequestMsg: {
      std::unique_ptr<std::wstring> msg(reinterpret_cast<std::wstring*>(l));
      Handle(*msg);
      return 0;
    }
    case kPostMsg: {
      std::unique_ptr<std::wstring> json(reinterpret_cast<std::wstring*>(l));
      Post(*json);
      return 0;
    }
    case kScanDoneMsg:
      ScanDone();
      return 0;
    case WM_TIMER:
      if (w == kProgressTimer && g_scanner.Busy()) SendProgress();
      return 0;
    case WM_SIZE:
      if (g_ctl) {
        RECT rc;
        GetClientRect(h, &rc);
        g_ctl->put_Bounds(rc);
      }
      return 0;
    case WM_MOVE:  // keeps the page's popups by the window
      if (g_ctl) g_ctl->NotifyParentWindowPositionChanged();
      return 0;
    case WM_SETFOCUS:
      if (g_ctl) g_ctl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
      return 0;
    case WM_GETMINMAXINFO: {
      const UINT dpi = GetDpiForWindow(h);
      RECT r{0, 0, Scale(kMinW, dpi), Scale(kMinH, dpi)};
      AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
      reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
      return 0;
    }
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(l);
      SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_ENDSESSION:
      if (w) SaveWindow();
      return 0;
    case WM_DESTROY:
      SaveWindow();
      g_scanner.Stop();
      g_scanner.Wait();
      if (g_ctl) g_ctl->Close();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

// The first folder named on the command line, as a full path.
std::wstring ArgPath() {
  int n = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &n);
  std::wstring out;
  for (int i = 1; argv && i < n && out.empty(); ++i)
    if (argv[i][0] && argv[i][0] != L'/') out = CleanPath(argv[i]);
  LocalFree(argv);
  return out;
}

bool SystemUsesDark() {
  DWORD light = 1, size = sizeof light;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
  return light == 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  SetErrorMode(SEM_FAILCRITICALERRORS);  // no "insert a disk" boxes while reading drives
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
  g_argPath = ArgPath();

  g_dir = DataDir();
  const std::string saved = g_dir.empty() ? std::string() : ReadAll(g_dir + L"\\window.bin");
  if (saved.size() == sizeof g_saved) memcpy(&g_saved, saved.data(), saved.size());
  if (g_saved.place.length != sizeof g_saved.place) {
    g_saved = {};
    g_saved.dark = SystemUsesDark();
    g_saved.chrome = g_saved.dark ? kDarkChrome : kLightChrome;
  }
  g_saved.lang[std::size(g_saved.lang) - 1] = 0;
  g_words = &WordsFor(g_saved.lang);
  g_brush = CreateSolidBrush(g_saved.chrome);

  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));  // res/app.rc
  wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                 GetSystemMetrics(SM_CYSMICON), 0);
  wc.hbrBackground = g_brush;
  wc.lpszClassName = kClass;
  RegisterClassExW(&wc);

  // Centered in the primary monitor's work area, shrunk to fit it.
  const UINT dpi = GetDpiForSystem();
  RECT r{0, 0, Scale(kStartW, dpi), Scale(kStartH, dpi)};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  RECT work{0, 0, r.right - r.left, r.bottom - r.top};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const int w = std::min<int>(r.right - r.left, work.right - work.left);
  const int h = std::min<int>(r.bottom - r.top, work.bottom - work.top);
  g_hwnd = CreateWindowExW(0, kClass, g_words->appName, WS_OVERLAPPEDWINDOW, work.left + (work.right - work.left - w) / 2,
                           work.top + (work.bottom - work.top - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
  if (!g_hwnd) return 1;
  ApplyTheme(g_saved.dark, g_saved.chrome);

  // Back where it was last closed (Windows pulls it onto a screen if that one is gone), and
  // maximized again if it was, unless the shortcut asks for something else.
  if (g_saved.place.length == sizeof g_saved.place) {
    WINDOWPLACEMENT wp = g_saved.place;
    if (wp.showCmd == SW_SHOWMAXIMIZED && (show == SW_SHOWNORMAL || show == SW_SHOWDEFAULT)) show = SW_SHOWMAXIMIZED;
    wp.showCmd = SW_HIDE;
    wp.flags = 0;
    SetWindowPlacement(g_hwnd, &wp);
  }
  ShowWindow(g_hwnd, show);
  UpdateWindow(g_hwnd);

  // Windows 11 style scrollbars that float over the lists.
  auto options = Make<CoreWebView2EnvironmentOptions>();
  ComPtr<ICoreWebView2EnvironmentOptions8> o8;
  if (SUCCEEDED(options.As(&o8))) o8->put_ScrollBarStyle(COREWEBVIEW2_SCROLLBAR_STYLE_FLUENT_OVERLAY);
  HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, g_dir.empty() ? nullptr : g_dir.c_str(), options.Get(),
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(OnEnvironment).Get());
  if (FAILED(hr)) {
    Fatal(g_words->needRuntime);
    return 1;
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return (int)msg.wParam;
}
