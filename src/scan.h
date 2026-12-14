// scan.h: the folder tree a scan builds, the threads that read folders into it, and what the page
// asks of it: the part of a folder worth drawing, and how much each file type takes. No window and
// no WebView2 here, so tests/scan.test.cpp checks all of it on folders it makes itself.
//
// Sizes: every file has two, its length ("size") and what it takes on disk ("alloc": whole
// clusters, less when compressed, 0 when it lives only in the cloud). Both come from the folder
// listing itself, so nothing is opened but folders. Hard links are counted once per name.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace scan {

struct Dir;

// One entry of a folder: a file, or a subfolder (dir set). A subfolder's sizes are its totals,
// filled in by Tree::Totals.
struct Item {
  uint64_t size = 0;
  uint64_t alloc = 0;
  Dir* dir = nullptr;
  uint32_t nameAt = 0, nameLen = 0;  // where its name is in the folder's `names`
};

enum class State : uint8_t {
  Pending,  // not read (yet, or ever: the scan was stopped first)
  Read,
  Denied,   // couldn't be opened: what's in it isn't counted
};

struct Dir {
  Dir* parent = nullptr;
  uint32_t id = 0;    // its place in Tree::dirs; a subfolder's id is always above its folder's
  uint32_t slot = 0;  // its item in parent->items
  State state = State::Pending;
  std::wstring names;  // every item's name, one after another
  std::vector<Item> items;
  // Everything under it, from Tree::Totals: sizes, files and folders (not counting itself), and
  // folders (itself included) that couldn't be read or weren't read.
  uint64_t size = 0, alloc = 0, files = 0, dirs = 0;
  uint32_t denied = 0, pending = 0;

  std::wstring_view Name(const Item& it) const { return {names.data() + it.nameAt, it.nameLen}; }
};

struct Tree {
  std::wstring rootPath;                    // full, as shown: "C:\" or "D:\Games"
  std::vector<std::unique_ptr<Dir>> dirs;   // [0] is the root; null where a rescan let one go

  Dir* Root() const { return dirs.empty() ? nullptr : dirs[0].get(); }
  Dir* Get(uint64_t id) const { return id < dirs.size() ? dirs[(size_t)id].get() : nullptr; }

  void Reset(const std::wstring& path) {
    rootPath = path;
    dirs.clear();
    dirs.push_back(std::make_unique<Dir>());
  }

  // A new folder for parent->items[slot]. The scanner calls it under its lock.
  Dir* Add(Dir* parent, uint32_t slot) {
    auto d = std::make_unique<Dir>();
    d->parent = parent;
    d->slot = slot;
    d->id = (uint32_t)dirs.size();
    parent->items[slot].dir = d.get();
    dirs.push_back(std::move(d));
    return dirs.back().get();
  }

  std::wstring Path(const Dir* d) const {
    std::vector<std::wstring_view> parts;
    for (const Dir* x = d; x->parent; x = x->parent) parts.push_back(x->parent->Name(x->parent->items[x->slot]));
    std::wstring p = rootPath;
    for (size_t i = parts.size(); i-- > 0;) {
      if (p.empty() || p.back() != L'\\') p += L'\\';
      p += parts[i];
    }
    return p;
  }

  std::wstring Path(const Dir* d, std::wstring_view name) const {
    std::wstring p = Path(d);
    if (name.empty()) return p;
    if (p.empty() || p.back() != L'\\') p += L'\\';
    return p += name;
  }

  // Forgets what's in d, letting go of its subfolders, so it can be read again.
  void Clear(Dir* d) {
    std::vector<Dir*> stack;
    for (auto& it : d->items)
      if (it.dir) stack.push_back(it.dir);
    while (!stack.empty()) {
      Dir* x = stack.back();
      stack.pop_back();
      for (auto& it : x->items)
        if (it.dir) stack.push_back(it.dir);
      dirs[x->id].reset();
    }
    d->items = {};
    d->names = {};
    d->state = State::Pending;
  }

  // Each folder's totals, and its sizes in its folder's item. Subfolders come after their folder
  // in `dirs`, so going backwards meets every subfolder first.
  void Totals() {
    for (size_t i = dirs.size(); i-- > 0;) {
      Dir* d = dirs[i].get();
      if (!d) continue;
      d->size = d->alloc = d->files = d->dirs = 0;
      d->denied = d->state == State::Denied;
      d->pending = d->state == State::Pending;
      for (auto& it : d->items) {
        if (const Dir* s = it.dir) {
          it.size = s->size;
          it.alloc = s->alloc;
          d->files += s->files;
          d->dirs += s->dirs + 1;
          d->denied += s->denied;
          d->pending += s->pending;
        } else {
          ++d->files;
        }
        d->size += it.size;
        d->alloc += it.alloc;
      }
    }
  }
};

// ---------- reading folders ----------

// `path` in the form that has no length limit: \\?\C:\... or \\?\UNC\server\share\...
inline std::wstring LongPath(const std::wstring& path) {
  if (path.starts_with(L"\\\\?\\")) return path;
  if (path.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + path.substr(2);
  return L"\\\\?\\" + path;
}

struct Progress {
  std::atomic<uint64_t> files{0}, dirs{0}, alloc{0};
  std::atomic<Dir*> current{nullptr};  // a folder being read now
};

// Reads the folder at `path` into d (empty until then): its files and subfolders as Windows lists
// them. Adds the slots of its subfolders to *subdirs. Links to folders (junctions, symbolic links,
// mount points) are left out: what they point to is counted where it really is. `buf` is scratch.
inline void ReadDir(const std::wstring& path, Dir* d, std::vector<uint32_t>* subdirs, std::vector<uint64_t>& buf,
                    Progress* progress) {
  HANDLE h = CreateFileW(LongPath(path).c_str(), FILE_LIST_DIRECTORY,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    d->state = State::Denied;
    return;
  }
  if (buf.size() < 8192) buf.resize(8192);  // 64 KB, 8-byte aligned as the entries need
  uint64_t files = 0, alloc = 0;
  FILE_INFO_BY_HANDLE_CLASS cls = FileFullDirectoryRestartInfo;
  while (GetFileInformationByHandleEx(h, cls, buf.data(), (DWORD)(buf.size() * sizeof(uint64_t)))) {
    cls = FileFullDirectoryInfo;
    const BYTE* at = reinterpret_cast<const BYTE*>(buf.data());
    for (;;) {
      const auto* e = reinterpret_cast<const FILE_FULL_DIR_INFO*>(at);
      const std::wstring_view name(e->FileName, e->FileNameLength / sizeof(wchar_t));
      const bool isDir = e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY;
      // For a reparse point the listing puts its tag where the EA size would be (MS-FSCC 2.4.17).
      const bool link = (e->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(e->EaSize);
      if (name != L"." && name != L".." && !(isDir && link)) {
        Item it;
        it.nameAt = (uint32_t)d->names.size();
        it.nameLen = (uint32_t)name.size();
        d->names += name;
        if (isDir) {
          subdirs->push_back((uint32_t)d->items.size());
        } else {
          it.size = (uint64_t)e->EndOfFile.QuadPart;
          it.alloc = (uint64_t)e->AllocationSize.QuadPart;
          ++files;
          alloc += it.alloc;
        }
        d->items.push_back(it);
      }
      if (!e->NextEntryOffset) break;
      at += e->NextEntryOffset;
    }
  }
  CloseHandle(h);
  d->state = State::Read;
  d->items.shrink_to_fit();
  d->names.shrink_to_fit();
  if (progress) {
    progress->files += files;
    progress->alloc += alloc;
    progress->dirs += 1;
  }
}

// Reads a folder and everything under it on several threads. The UI thread may read `progress`
// meanwhile, and must leave the tree alone until `done` has run.
class Scanner {
 public:
  using DoneFn = void (*)(void* ctx);

  ~Scanner() {
    Stop();
    Wait();
  }

  // Reads d again from scratch, with `threads` threads. `done` runs on the last of them once
  // everything is read, or once they stopped. False if a scan is still running.
  bool Start(Tree* tree, Dir* d, int threads, DoneFn done, void* ctx) {
    if (alive_ > 0) return false;
    Wait();
    tree->Clear(d);
    tree_ = tree;
    done_ = done;
    ctx_ = ctx;
    stop_ = false;
    progress.files = progress.dirs = progress.alloc = 0;
    progress.current = d;
    queue_.assign(1, d);
    active_ = 0;
    threads = std::clamp(threads, 1, 32);
    alive_ = threads;
    for (int i = 0; i < threads; ++i) {
      HANDLE t = CreateThread(nullptr, 0, ThreadMain, this, 0, nullptr);
      if (t) {
        threads_.push_back(t);
      } else if (--alive_ == 0 && done_) {  // none could start: done all the same
        done_(ctx_);
      }
    }
    return true;
  }

  // The threads finish the folder each is reading and end. Folders not read stay Pending.
  void Stop() {
    stop_ = true;
    AcquireSRWLockExclusive(&lock_);
    WakeAllConditionVariable(&cv_);
    ReleaseSRWLockExclusive(&lock_);
  }

  // Until every thread has ended.
  void Wait() {
    for (HANDLE t : threads_) {
      WaitForSingleObject(t, INFINITE);
      CloseHandle(t);
    }
    threads_.clear();
  }

  bool Busy() const { return alive_ > 0; }
  bool Stopped() const { return stop_; }

  Progress progress;

 private:
  static DWORD WINAPI ThreadMain(void* self) {
    static_cast<Scanner*>(self)->Work();
    return 0;
  }

  void Work() {
    std::vector<uint64_t> buf;
    std::vector<uint32_t> subs;
    for (;;) {
      AcquireSRWLockExclusive(&lock_);
      while (queue_.empty() && active_ > 0 && !stop_) SleepConditionVariableSRW(&cv_, &lock_, INFINITE, 0);
      if (queue_.empty() || stop_) {  // all read (nothing queued, nobody reading), or stopped
        WakeAllConditionVariable(&cv_);
        ReleaseSRWLockExclusive(&lock_);
        break;
      }
      Dir* d = queue_.back();  // the newest first: the queue stays short
      queue_.pop_back();
      ++active_;
      ReleaseSRWLockExclusive(&lock_);

      progress.current = d;
      subs.clear();
      ReadDir(tree_->Path(d), d, &subs, buf, &progress);

      AcquireSRWLockExclusive(&lock_);
      for (const uint32_t slot : subs) queue_.push_back(tree_->Add(d, slot));
      --active_;
      WakeAllConditionVariable(&cv_);
      ReleaseSRWLockExclusive(&lock_);
    }
    if (--alive_ == 0 && done_) done_(ctx_);
  }

  Tree* tree_ = nullptr;
  DoneFn done_ = nullptr;
  void* ctx_ = nullptr;
  SRWLOCK lock_ = SRWLOCK_INIT;
  CONDITION_VARIABLE cv_ = CONDITION_VARIABLE_INIT;
  std::vector<Dir*> queue_;  // folders waiting to be read
  int active_ = 0;           // threads reading a folder now
  std::atomic<int> alive_{0};
  std::atomic<bool> stop_{false};
  std::vector<HANDLE> threads_;
};

// ---------- for the page: JSON ----------

inline std::wstring Num(uint64_t n) { return std::to_wstring(n); }

// A JSON string literal. A lone surrogate (Windows allows them in names) becomes U+FFFD, so the
// message stays valid UTF-16.
inline std::wstring Json(std::wstring_view s) {
  static constexpr wchar_t kHex[] = L"0123456789abcdef";
  std::wstring o;
  o.reserve(s.size() + 2);
  o += L'"';
  for (size_t i = 0; i < s.size(); ++i) {
    const wchar_t c = s[i];
    if (c == L'"' || c == L'\\') {
      o += L'\\';
      o += c;
    } else if (c < 0x20) {
      o += L"\\u00";
      o += kHex[c >> 4];
      o += kHex[c & 15];
    } else if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
      o += c;
      o += s[++i];
    } else if (c >= 0xD800 && c <= 0xDFFF) {
      o += L'\xFFFD';
    } else {
      o += c;
    }
  }
  o += L'"';
  return o;
}

// The part of d worth drawing, as one JSON node. Folders are opened biggest first while the whole
// stays within `maxNodes` nodes (d itself always is); in an opened folder, the items smaller than
// `minBytes` are summed into one node. `alloc`: sizes on disk, else file sizes.
//   folder: {"n": name, "s": size, "d": id, "f": files, ["x": 1 denied | 2 not read], ["c": [children]]}
//   file:   {"n": name, "s": size}
//   the small ones: {"n": "", "s": total, "k": how many}
// Children come biggest first; d's own name is "".
inline std::wstring ViewJson(const Tree& t, const Dir* d, bool alloc, uint64_t minBytes, size_t maxNodes) {
  const auto sizeOf = [alloc](const Item& it) { return alloc ? it.alloc : it.size; };
  struct Shown {
    std::vector<uint32_t> big;  // slots, biggest first
    uint64_t smallCount = 0, smallSize = 0;
  };
  std::unordered_map<const Dir*, Shown> shown;
  std::priority_queue<std::pair<uint64_t, const Dir*>> next;
  next.push({alloc ? d->alloc : d->size, d});
  size_t nodes = 1;
  while (!next.empty()) {
    const Dir* x = next.top().second;
    next.pop();
    Shown sh;
    for (uint32_t i = 0; i < x->items.size(); ++i) {
      const uint64_t s = sizeOf(x->items[i]);
      if (s > 0 && s >= minBytes) {
        sh.big.push_back(i);
      } else {
        ++sh.smallCount;
        sh.smallSize += s;
      }
    }
    std::sort(sh.big.begin(), sh.big.end(),
              [&](uint32_t a, uint32_t b) { return sizeOf(x->items[a]) > sizeOf(x->items[b]); });
    if (nodes + sh.big.size() + 1 > maxNodes) {
      if (x != d) continue;  // too many to show: drawn as one block
      while (!sh.big.empty() && nodes + sh.big.size() + 1 > maxNodes) {
        ++sh.smallCount;
        sh.smallSize += sizeOf(x->items[sh.big.back()]);
        sh.big.pop_back();
      }
    }
    nodes += sh.big.size() + (sh.smallCount ? 1 : 0);
    for (const uint32_t i : sh.big)
      if (const Dir* sub = x->items[i].dir; sub && !sub->items.empty()) next.push({sizeOf(x->items[i]), sub});
    shown.emplace(x, std::move(sh));
  }

  std::wstring o;
  o.reserve(nodes * 48);
  // Writes a folder's node up to its children; true if it has them (then "]}" closes it).
  const auto open = [&](const Dir* x, std::wstring_view name, uint64_t size) {
    o += L"{\"n\":" + Json(name) + L",\"s\":" + Num(size) + L",\"d\":" + Num(x->id) + L",\"f\":" + Num(x->files);
    if (x->state == State::Denied) o += L",\"x\":1";
    if (x->state == State::Pending) o += L",\"x\":2";
    if (shown.count(x)) {
      o += L",\"c\":[";
      return true;
    }
    o += L'}';
    return false;
  };
  struct Frame {
    const Dir* dir;
    const Shown* sh;
    size_t next;
  };
  std::vector<Frame> stack;  // not recursion: folders can nest thousands deep
  if (open(d, L"", alloc ? d->alloc : d->size)) stack.push_back({d, &shown[d], 0});
  while (!stack.empty()) {
    Frame& f = stack.back();
    if (f.next < f.sh->big.size()) {
      if (f.next) o += L',';
      const Item& it = f.dir->items[f.sh->big[f.next++]];
      if (it.dir) {
        if (open(it.dir, f.dir->Name(it), sizeOf(it))) stack.push_back({it.dir, &shown[it.dir], 0});
      } else {
        o += L"{\"n\":" + Json(f.dir->Name(it)) + L",\"s\":" + Num(sizeOf(it)) + L'}';
      }
      continue;
    }
    if (f.sh->smallCount)
      o += std::wstring(f.sh->big.empty() ? L"" : L",") + L"{\"n\":\"\",\"s\":" + Num(f.sh->smallSize) + L",\"k\":" +
           Num(f.sh->smallCount) + L'}';
    o += L"]}";
    stack.pop_back();
  }
  return o;
}

// A file name's type: what follows its last dot, in lower case ("" for none). A leading dot (as
// in ".gitignore"), a trailing one, or more than 12 characters or a space after it isn't one.
// src/ui.html's extOf must agree.
inline std::wstring ExtOf(std::wstring_view name) {
  const size_t dot = name.rfind(L'.');
  if (dot == std::wstring_view::npos || dot == 0 || dot + 1 == name.size() || name.size() - dot - 1 > 12) return {};
  std::wstring e(name.substr(dot + 1));
  for (wchar_t& c : e) {
    if (c == L' ') return {};
    if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
  }
  return e;
}

// How much each file type takes under d, biggest first, as a JSON array of {"e": type, "s": size,
// "c": files}; past the first `top`, the rest come as one {"e": "*", ...}.
inline std::wstring TypesJson(const Tree&, const Dir* d, bool alloc, size_t top) {
  struct Sum {
    uint64_t size = 0, count = 0;
  };
  std::unordered_map<std::wstring, Sum> sums;
  std::vector<const Dir*> stack{d};
  while (!stack.empty()) {
    const Dir* x = stack.back();
    stack.pop_back();
    for (const auto& it : x->items) {
      if (it.dir) {
        stack.push_back(it.dir);
      } else {
        Sum& s = sums[ExtOf(x->Name(it))];
        s.size += alloc ? it.alloc : it.size;
        ++s.count;
      }
    }
  }
  std::vector<std::pair<std::wstring, Sum>> list(sums.begin(), sums.end());
  std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
    return a.second.size != b.second.size ? a.second.size > b.second.size : a.first < b.first;
  });
  Sum rest;
  std::wstring o = L"[";
  for (size_t i = 0; i < list.size(); ++i) {
    if (i >= top) {
      rest.size += list[i].second.size;
      rest.count += list[i].second.count;
      continue;
    }
    if (i) o += L',';
    o += L"{\"e\":" + Json(list[i].first) + L",\"s\":" + Num(list[i].second.size) + L",\"c\":" +
         Num(list[i].second.count) + L'}';
  }
  if (rest.count)
    o += L",{\"e\":\"*\",\"s\":" + Num(rest.size) + L",\"c\":" + Num(rest.count) + L'}';
  return o + L"]";
}

}  // namespace scan
