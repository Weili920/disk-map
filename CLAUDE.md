# 磁碟地圖（disk-map）

用 treemap 看磁碟空間：方塊大小＝佔用空間、顏色＝檔案類別，雙擊在檔案總管開啟。功能與規則見 [docs/PLAN.md](docs/PLAN.md)。

## 結構
- `src/scan.h`：掃描器和樹（namespace `scan`），不碰 WebView2，`tests/scan.test.cpp` 測它
  - 讀資料夾用 `GetFileInformationByHandleEx(FileFullDirectoryInfo)`，64 KB 一批；reparse tag 在 `EaSize` 欄位（MS-FSCC 2.4.17），name surrogate（junction、symlink、mount point）的資料夾不進去
  - 多執行緒用 Win32 `CreateThread` + `SRWLOCK` + `CONDITION_VARIABLE`（不用 `std::thread`／`std::mutex`，exe 會變大）；執行緒數看 seek penalty：SSD 8、HDD 2、網路或不明 4
  - 子資料夾的 id 一定比父資料夾大，`Totals()` 從最大 id 往回加總即可；重新讀取一個資料夾時它保留 id，底下的換新 id
  - `ExtOf` 和 ui.html 的 `extOf` 規則必須一致（兩邊的測試各自檢查同一組例子）
  - `ViewJson` 給頁面的是剪過的樹：小於 `minBytes` 的併成「小項目」，超過 `maxNodes` 的資料夾不展開（沒有 `c`）
- `src/main.cpp`：視窗、WebView2、磁碟機清單、資料夾選擇、檔案總管、剪貼簿、內容對話框、以系統管理員重開
  - 頁面的訊息一律先 `PostMessage(kRequestMsg)` 再在 `Handle()` 處理；掃描執行緒的訊息用 `PostFromThread`
  - 掃描中（`g_scanner.Busy()`）不碰樹：`view`／`types` 回 `busy`，`open` 等找不到路徑就不做
  - 訊息格式見 PLAN.md 最後一段；新增動詞兩邊（`Handle()` 和頁面的 `send`／`call`）都要改
- `src/ui.html`：整個介面
  - 純函式區是 `// ---------- core (pure: no DOM) ----------` 到 `// ---------- page ----------`，`tests/core.test.js` 測它（squarify、layoutTree、hitTest、格式化、類別）
  - 地圖畫兩層 canvas：`#map`（方塊和字，只在換畫面、換大小、換主題時重畫）、`#overlay`（滑鼠指到、選取、檔案類型的反白，常常重畫）
  - 方塊的索引（`boxes`）是畫的順序：資料夾在它的內容前面，所以 `hitTest` 從後往前找到的第一個就是最深的
  - `--chrome` 色要和 main.cpp 的 `kDarkChrome`／`kLightChrome` 一致
  - 版本號在 `src/version.h`
- `res/app.ico`：深色圓角方塊裡四塊 treemap 色塊，`tools/make-icon.ps1` 產生
- 資料都在 `%LOCALAPPDATA%\DiskMap`：`settings.json`（頁面寫）、`window.bin`、`EBWebView\`

## 建置與驗證
- 建置 → `out\disk-map.exe`（約 360 KB）；視窗類別 `Weili920.DiskMap`
- 測試：`node tests/core.test.js`、`build.ps1 -Test`（`tests/scan.test.cpp`，在暫存資料夾建檔案和 junction 實際掃描）
  - `core.test.js` 裡從 vm context 拿到的陣列不是同一個 realm，比較用 `same()`
- headless 截圖：沒有 `chrome.webview` 時頁面用 `fakeHost`（假的 D: 槽、固定亂數種子的樹），副本注入 `<script>` 在 `setTimeout` 裡呼叫 `startScan('D:\\')`、`setSetting(...)`、`openSettings()` 等造狀態
- 實際 exe：命令列帶資料夾就直接掃，用 `PrintWindow` 截圖、`PostMessage(WM_CLOSE)` 關掉；測完刪掉 `%LOCALAPPDATA%\DiskMap`
  - 點選、右鍵、滾輪、重新讀取、停止等操作用遠端除錯在頁面裡 `dispatchEvent`（做法見上層 CLAUDE.md）：在暫存資料夾建檔案、刪檔或加檔後重新讀取，檢查 `S`、`boxes` 和總量。v0.1 發布前這樣測過 29 項
  - `Start-Process` 傳 `"C:\"` 會變成 `C:"`（`\"` 是跳脫的引號）：`CleanPath` 會去掉結尾的引號，測試時也可以直接傳 `C:`

## 慣例
- 介面語言：英文和繁體中文（預設跟隨 Windows）
  - 頁面的字放 ui.html core 的 `WORDS`（兩種語言都要加，`core.test.js` 會檢查兩邊的鍵一致），用 `tr(key, ...)` 取；HTML 標記裡的字用 `data-t`（內文）、`data-tip`（tooltip），`applyLanguage()` 換語言時重填
  - main.cpp 自己說的字（資料夾選擇的標題、錯誤）放 `Words`（`kEnglish`／`kChinese`），用 `g_words`
  - 程式名稱跟著介面語言：Disk Map／磁碟地圖；app.rc 的 FileDescription 固定是 Disk Map
- 檔案類別的顏色固定 8 色＋灰色（PLAN.md 的 Colors）：新的副檔名加進現有類別的 `CAT_EXTS`，不加新顏色
- 點擊行為：單擊選取、雙擊在檔案總管開啟（README 的原始構想是「點方塊打開資料夾」，改成雙擊以免誤開）；放大靠資料夾標題列、滾輪、右鍵選單
