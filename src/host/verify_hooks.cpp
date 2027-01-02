// 视觉验证钩子：仅在 MATE_VERIFY_SHOT / MATE_VERIFY_SHOTS 等环境变量存在时被 WebViewHost 调用，生产路径不进入。
// 2026-01-01 从 webview_host.cpp 拆出：CapturePreview / ExecuteScript 回调类、DOM 报告脚本、
// MATE_VERIFY_SHOTS 解析（含重建后 _rN 后缀）、抓帧入口。定时器与 HWND 调度仍留在 WebViewHost。
// 本文件不包含 <initguid.h>：WebView2 IID 仍只在 webview_host.cpp 一处定义，这里按 extern 引用（同 bridge 层）。
#include "verify_hooks.h"
#include "../common/common.h"
#include "../common/com_ptr.h"

#include <cctype>
#include <cstdlib>
#include <shlwapi.h>

namespace mt {
namespace verify {
namespace {

void writeUtf8File(const std::wstring& path, const std::string& content) {
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (f) { fwrite(content.data(), 1, content.size(), f); fclose(f); }
}

// ---------- 视觉验证：DOM 报告 ----------
class ExecScriptDone : public HandlerBase<ICoreWebView2ExecuteScriptCompletedHandler, nullptr> {
 public:
  explicit ExecScriptDone(const std::wstring& outPath) : out_(outPath) { iid_ = IID_ICoreWebView2ExecuteScriptCompletedHandler; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT, LPCWSTR resultJson) override {
    std::string j = resultJson ? wideToUtf8(resultJson) : "";
    logLine("[verify] dom report: " + j);
    writeUtf8File(out_, j);
    if (std::getenv("MATE_VERIFY_EXIT") && quitHandler_) quitHandler_();
    return S_OK;
  }

  void setQuitHandler(std::function<void()> h) { quitHandler_ = std::move(h); }

 private:
  std::wstring out_;
  GUID iid_{};
  std::function<void()> quitHandler_;
};

class CaptureDone : public HandlerBase<ICoreWebView2CapturePreviewCompletedHandler, nullptr> {
 public:
  CaptureDone(std::wstring outPath, std::function<void()> quitHandler, ICoreWebView2* webview)
      : out_(std::move(outPath)), quitHandler_(std::move(quitHandler)), webview_(webview) {
    iid_ = IID_ICoreWebView2CapturePreviewCompletedHandler;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr) override {
    logLine("[verify] capture preview hr=" + std::to_string(hr));
    std::wstring domOut = out_ + L".json";
    // 设置写入探针（仅测试用）：MATE_VERIFY_SETTING_PROBE="lyrics=0" 时在抓快照前调用
    // 一次 setSetting 并读回，用来验证"页面写入 → 宿主保存 → 重载后重新读到"的完整链路。
    bool probeOn = false;
    // 支持逗号分隔的多条写入（"lyrics=0,glow=0,lyrics=1"），用于构造连续快速切换
    std::vector<std::pair<std::string, bool>> probeOps;
    const std::string probeSpec = envStr("MATE_VERIFY_SETTING_PROBE");
    if (probeSpec.size() > 3) {
      size_t pos = 0;
      while (pos <= probeSpec.size()) {
        const size_t comma = probeSpec.find(',', pos);
        const std::string item = probeSpec.substr(
            pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const size_t eq = item.find('=');
        if (eq != std::string::npos && eq + 2 == item.size() && eq > 0 && eq <= 24) {
          const std::string key = item.substr(0, eq);
          const char v = item[eq + 1];
          bool keyOk = !key.empty();
          for (char c : key) if (!isalnum((static_cast<unsigned char>(c)))) keyOk = false;
          if (keyOk && (v == '0' || v == '1')) probeOps.emplace_back(key, v == '1');
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
      }
      if (!probeOps.empty()) probeOn = true;
    }

    std::wstring probeJs;
    if (probeOn) {
      // 只发起写入，不等待（ExecuteScript 不等 Promise）；读取走页面维护的同步快照。
      // 多条按顺序连发，模拟用户连续快速切换设置。
      for (const auto& op : probeOps) {
        probeJs += L"try { window.desktop.setSetting(\"" + utf8ToWide(op.first) + L"\", " +
                  (op.second ? L"true" : L"false") + L"); } catch (e) {}\n        ";
      }
    }

    // 媒体命令探针（仅测试用）：MATE_VERIFY_MEDIA_CMD=toggle|play|pause|next|prev
    // 只对文件名含 "dom0" 的快照执行一次，用于验证恢复后的命令链路是否真的到达媒体层，
    // 以及是否出现"一次点击执行两次"（重复监听）。
    const std::string mediaCmd = envStr("MATE_VERIFY_MEDIA_CMD");
    if (!mediaCmd.empty() && out_.find(L"dom0") != std::wstring::npos &&
        (mediaCmd == "toggle" || mediaCmd == "play" || mediaCmd == "pause" ||
         mediaCmd == "next" || mediaCmd == "prev")) {
      probeJs += L"try { window.desktop.mediaCommand(\"" + utf8ToWide(mediaCmd) + L"\"); } catch (e) {}\n        ";
    }

    // UI 级探针（仅测试用）：MATE_VERIFY_UI_TOGGLE=lyrics → 在本帧快照脚本里真实点击该开关。
    // 只对 dom0 执行一次，回滚结果由后续帧（dom1）读取：用来验证"保存失败时界面不能假装成功"。
    const std::string uiToggle = envStr("MATE_VERIFY_UI_TOGGLE");
    if (!uiToggle.empty() && out_.find(L"dom0") != std::wstring::npos) {
      const wchar_t* el = nullptr;
      if (uiToggle == "lyrics") el = L"#set-lyrics";
      else if (uiToggle == "glow") el = L"#set-glow";
      else if (uiToggle == "glass") el = L"#set-glass";
      else if (uiToggle == "showTimeWeather") el = L"#set-show-weather";
      else if (uiToggle == "fullscreen") el = L"#set-fullscreen";
      if (el) {
        probeJs += std::wstring(L"try { const el = document.querySelector(\"") + el +
                   L"\"); if (el) el.click(); } catch (e) {}\n        ";
        logLine("[verify] ui toggle scheduled: " + uiToggle);
      }
    }

    // 通用 UI 探针（仅测试用）：只对文件名含 dom0 的快照执行，选择器只接受 "#id" 或 "#id [attr]"（单个 ≤48 字符），
    // 后缀 "@n" 取 querySelectorAll 第 n 个匹配（0 起，≤2 位数字）；多个目标用 ';' 分隔、按书写顺序在同一段脚本里执行，
    // 执行后的状态由 DOM 报告的 search / ui 字段读回。
    //   MATE_VERIFY_UI_CLICK="#set-organize;#ob-done"   -> 依次 el.click()（进入整理 → 完成）
    //   MATE_VERIFY_UI_CTX="#home-row [data-tv-menu]"   -> 依次派发 contextmenu（右键菜单 / 长按菜单路径）
    //   MATE_VERIFY_UI_DRAG="#a>#b"                     -> 指针序列（down@a → 6 步 move → up@b）驱动真实拖拽路径
    // 任一目标不合法则整个探针不执行（不猜意图，也不记 scheduled）。
    const auto isNameChar = [](char c) {
      const unsigned char u = static_cast<unsigned char>(c);
      return std::isalnum(u) != 0 || c == '-' || c == '_';
    };
    // 解析 "#id [attr]@n" → (基础选择器, 索引-1)；语法外一律 false
    const auto parseSel = [&](const std::string& s, std::string& base, long& idx) {
      base.clear(); idx = -1;
      if (s.size() < 2 || s.size() > 48 || s[0] != '#') return false;
      size_t i = 1;
      while (i < s.size() && isNameChar(s[i])) ++i;
      if (i == 1) return false;                                             // id 名不能为空
      if (i < s.size() && s[i] == ' ') {                                    // 可选 " [attr]"
        if (++i >= s.size() || s[i++] != '[') return false;
        const size_t start = i;
        while (i < s.size() && isNameChar(s[i])) ++i;
        if (!(i > start && i < s.size() && s[i] == ']')) return false;      // 属性名非空且以 ']' 收尾
        ++i;
      }
      if (i < s.size()) {                                                   // 可选 "@n"
        if (s[i] != '@' || i + 1 >= s.size()) return false;
        const size_t d0 = ++i;
        while (i < s.size() && isdigit(static_cast<unsigned char>(s[i]))) ++i;
        if (i != s.size() || i - d0 == 0 || i - d0 > 2) return false;       // 1~2 位数字收尾
        idx = atol(s.c_str() + d0);
      }
      base = s.substr(0, s.find('@'));
      return true;
    };
    const auto resolveJs = [](const std::string& base, long idx) -> std::wstring {
      if (idx < 0) return L"document.querySelector(\"" + utf8ToWide(base) + L"\")";
      return L"document.querySelectorAll(\"" + utf8ToWide(base) + L"\")[" + std::to_wstring(idx) + L"]";
    };
    const auto injectUi = [&](const char* envName, const char* what, const std::wstring& act) {
      const std::string spec = envStr(envName);
      if (spec.empty() || out_.find(L"dom0") == std::wstring::npos) return;
      std::vector<std::string> sels;
      size_t pos = 0;
      for (;;) {
        const size_t semi = spec.find(';', pos);
        sels.push_back(spec.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos));
        if (semi == std::string::npos) break;
        pos = semi + 1;
      }
      std::vector<std::pair<std::string, long>> parsed;
      for (const auto& s : sels) {
        std::string base; long idx;
        if (!parseSel(s, base, idx)) return;
        parsed.emplace_back(base, idx);
      }
      for (const auto& [base, idx] : parsed) {
        probeJs += L"try { const el = " + resolveJs(base, idx) + L"; if (el) { " + act +
                   L" } } catch (e) {}\n        ";
        logLine("[verify] ui " + std::string(what) + " scheduled: " + base +
                (idx >= 0 ? "@" + std::to_string(idx) : ""));
      }
    };
    injectUi("MATE_VERIFY_UI_CLICK", "click", L"el.click();");
    injectUi("MATE_VERIFY_UI_CTX", "ctx",
             L"el.dispatchEvent(new MouseEvent(\"contextmenu\", { bubbles: true, cancelable: true, clientX: 120, clientY: 600 }));");

    // 拖拽探针（仅测试用）：MATE_VERIFY_UI_DRAG="#src>#dst" → 在源元素中心 pointerdown，6 步 pointermove 插值，
    // pointerup 落在目标中心向右偏移 30% 宽度处（app.js 按 x>cx 判前后，正好落中心是平分边界，右偏避开）。
    const std::string uiDrag = envStr("MATE_VERIFY_UI_DRAG");
    if (!uiDrag.empty() && out_.find(L"dom0") != std::wstring::npos) {
      const size_t gt = uiDrag.find('>');
      std::string baseS, baseD; long idxS = -1, idxD = -1;
      if (gt != std::string::npos && parseSel(uiDrag.substr(0, gt), baseS, idxS) &&
          parseSel(uiDrag.substr(gt + 1), baseD, idxD)) {
        probeJs += L"try { const s = " + resolveJs(baseS, idxS) + L", t = " + resolveJs(baseD, idxD) +
                   L"; if (s && t) { const r1 = s.getBoundingClientRect(), r2 = t.getBoundingClientRect();"
                   L" const x1 = r1.left + r1.width / 2, y1 = r1.top + r1.height / 2, x2 = r2.left + r2.width / 2, y2 = r2.top + r2.height / 2;"
                   L" const tx = x2 + r2.width * 0.3;"  // 落点 = 目标中心右偏 30% 宽度；finishDrag 只读占位位置，最后一次 move 必须已越过 cx
                   L" const o = (x, y) => ({ bubbles: true, cancelable: true, clientX: x, clientY: y, button: 0, buttons: 1, pointerId: 1, pointerType: 'mouse', isPrimary: true });"
                   L" s.dispatchEvent(new PointerEvent(\"pointerdown\", o(x1, y1)));"
                   L" for (let i = 1; i <= 6; i++) document.dispatchEvent(new PointerEvent(\"pointermove\", o(x1 + (tx - x1) * i / 6, y1 + (y2 - y1) * i / 6)));"
                   L" document.dispatchEvent(new PointerEvent(\"pointerup\", o(tx, y2)));"
                   L" } } catch (e) {}\n        ";
        logLine("[verify] ui drag scheduled: " + baseS + (idxS >= 0 ? "@" + std::to_string(idxS) : "") + " -> " +
                baseD + (idxD >= 0 ? "@" + std::to_string(idxD) : ""));
      }
    }

    // 指针移动探针（仅测试用）：MATE_VERIFY_UI_MOVE="mouse:300,200;touch:640,360;touchup:0,0"
    // 在 document 上派发 pointermove/pointerup（冒泡到 window），驱动追光光标的跟手路径
    // （鼠标 / 触控 / 抬起）；结果由 DOM 报告的 glow 字段（内联 transform / class）读回。
    const std::string uiMove = envStr("MATE_VERIFY_UI_MOVE");
    if (!uiMove.empty() && out_.find(L"dom0") != std::wstring::npos) {
      size_t pos = 0;
      bool allOk = true;
      std::vector<std::wstring> moves;
      while (pos <= uiMove.size()) {
        const size_t semi = uiMove.find(';', pos);
        const std::string item = uiMove.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
        const size_t colon = item.find(':'), comma = colon == std::string::npos ? std::string::npos : item.find(',', colon + 1);
        const std::string kind = colon == std::string::npos ? "" : item.substr(0, colon);
        if (kind == "click") {  // click:#id：模拟键盘激活按钮（只发 el.click()，不发指针事件），用于串在指针动作后测非指针路径
          std::string base; long idx = -1;
          if (!parseSel(item.substr(colon + 1), base, idx)) { allOk = false; break; }
          moves.push_back(L"try { const el = " + resolveJs(base, idx) + L"; if (el) el.click(); } catch (e) {}\n        ");
          if (semi == std::string::npos) break;
          pos = semi + 1;
          continue;
        }
        bool ok = colon != std::string::npos && comma != std::string::npos && comma > colon + 1 && comma + 1 < item.size();
        if (ok) {
          for (size_t i = colon + 1; i < comma; ++i) if (!isdigit(static_cast<unsigned char>(item[i]))) ok = false;
          for (size_t i = comma + 1; i < item.size(); ++i) if (!isdigit(static_cast<unsigned char>(item[i]))) ok = false;
        }
        const long x = ok ? atol(item.c_str() + colon + 1) : -1;
        const long y = ok ? atol(item.c_str() + comma + 1) : -1;
        if (ok && (x < 0 || x > 20000 || y < 0 || y > 20000)) ok = false;
        const bool isUp = kind == "touchup" || kind == "mouseup";
        const std::string ptype = kind == "mouse" || kind == "mouseup" ? "mouse"
                                : kind == "touch" || kind == "touchup" ? "touch" : "";
        if (!ok || ptype.empty()) { allOk = false; break; }
        moves.push_back(L"try { document.dispatchEvent(new PointerEvent(\"" +
                        std::wstring(isUp ? L"pointerup" : L"pointermove") + L"\", { bubbles: true, cancelable: true, clientX: " +
                        std::to_wstring(x) + L", clientY: " + std::to_wstring(y) + L", pointerId: 1, pointerType: \"" +
                        utf8ToWide(ptype) + L"\", isPrimary: true })); } catch (e) {}\n        ");
        if (semi == std::string::npos) break;
        pos = semi + 1;
      }
      if (allOk) {
        for (const auto& m : moves) probeJs += m;
        logLine("[verify] ui move scheduled: " + uiMove);
      }
    }

    // 输入探针（仅测试用）：MATE_VERIFY_UI_TYPE="#search-input=windows" → 对该 #id 元素设 value 并派发 input 事件。
    // 只接受 "#id=文本"，文本 ≤ 32 字符且仅 ASCII 可打印（getenv 走 ANSI 代码页，非 ASCII 会乱）；同样只对 dom0 执行。
    const std::string uiType = envStr("MATE_VERIFY_UI_TYPE");
    const size_t eqT = uiType.find('=');
    if (eqT != std::string::npos && out_.find(L"dom0") != std::wstring::npos) {
      const std::string selT = uiType.substr(0, eqT);
      const std::string textT = uiType.substr(eqT + 1);
      bool ok = !textT.empty() && !selT.empty() && selT[0] == '#' && selT.size() <= 48 && textT.size() <= 32;
      for (char c : selT) if (!isalnum((static_cast<unsigned char>(c))) && c != '#' && c != '-' && c != '_') ok = false;
      for (char c : textT) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u > 0x7e || c == '"' || c == '\\') ok = false;
      }
      if (ok) {
        probeJs += L"try { const el = document.querySelector(\"" + utf8ToWide(selT) + L"\"); if (el) { el.value = \"" +
                   utf8ToWide(textT) + L"\"; el.dispatchEvent(new Event(\"input\", { bubbles: true })); } } catch (e) {}\n        ";
        logLine("[verify] ui type scheduled: " + selT + " <- " + textT);
      }
    }

    const std::wstring script = std::wstring(LR"JS((function() {
      try {
        const imgs = Array.from(document.querySelectorAll('img'));
        const homeRow = document.getElementById('home-row');
        // 设置侧验收：页面本次加载后从宿主读到的值（页面在启动/invalidations 时写入该快照）
        const rawCfg = window.__settingsSnapshot;
        const cfg = rawCfg ? { glass: rawCfg.glass, glow: rawCfg.glow, fullscreen: rawCfg.fullscreen,
                               lyrics: rawCfg.lyrics, showTimeWeather: rawCfg.showTimeWeather,
                               lastPage: rawCfg.lastPage, hasWallpaper: !!rawCfg.wallpaper,
                               keys: Object.keys(rawCfg).length } : null;
        )JS") + probeJs + LR"JS(return JSON.stringify({)JS" + LR"JS(
          dpr: window.devicePixelRatio,
          inner: [window.innerWidth, window.innerHeight],
          apiType: typeof window.desktop,
          imgsTotal: imgs.length,
          imgsLoaded: imgs.filter(i => i.complete && i.naturalWidth > 0).length,
          homeCards: homeRow ? homeRow.children.length : -1,
          bodyBg: getComputedStyle(document.body).backgroundColor,
          firstCardRect: homeRow && homeRow.children[0] ? homeRow.children[0].getBoundingClientRect().toJSON() : null,
          settings: cfg,
          // 落盘失败闭环验收：开关控件的实际勾选态 + 提示条文本。
          // 只看 settings 无法区分"宿主回滚了内存值"与"界面仍显示新值"。
          toggle: (function() {
            const ids = ['set-lyrics', 'set-glow', 'set-glass', 'set-show-weather', 'set-fullscreen'];
            const o = {};
            for (const id of ids) {
              const n = document.getElementById(id);
              if (n) o[id] = !!n.checked;
            }
            return o;
          })(),
          toast: (function() {
            const n = document.getElementById('toast');
            return n ? (n.textContent || '').trim() : '';
          })(),
          // 故障恢复验收：音乐卡片是否真的拿回状态（不是只看窗口是否重新出现）
          music: (function() {
            const card = document.getElementById('home-music');
            if (!card) return { present: false };
            const txt = (id) => { const n = document.getElementById(id); return n ? (n.textContent || '').trim() : ''; };
            const cover = document.getElementById('music-cover');
            const fill = document.getElementById('music-progress-fill');
            const btn = (id) => { const n = document.getElementById(id); return !!n && !n.hidden; };
            return {
              present: true,
              cls: card.className,
              tag: txt('music-tag'),
              name: txt('music-name'),
              sub: txt('music-sub'),
              time: txt('music-time') + ' / ' + txt('music-duration'),
              coverLoaded: !!(cover && cover.complete && cover.naturalWidth > 0),
              progressWidth: fill ? Math.round(fill.getBoundingClientRect().width * 100) / 100 : -1,
              btns: { prev: btn('music-prev'), play: btn('music-play'), next: btn('music-next') }
            };
          })(),
          // 搜索面板状态（MATE_VERIFY_UI_CLICK=#btn-search 打开后读取）：是否打开 / 结果行数 / 快捷入口数 / 焦点元素
          search: (function() {
            const pop = document.getElementById('search-pop');
            return {
              open: pop ? !pop.hidden : null,
              items: document.querySelectorAll('#search-pop .search-item').length,
              quick: document.querySelectorAll('#search-pop .search-quick').length,
              focus: document.activeElement ? (document.activeElement.id || document.activeElement.tagName) : ''
            };
          })(),
          // 交互内核状态（MATE_VERIFY_UI_CLICK / UI_CTX 执行后读取）：整理模式 / 右键菜单（menuLabels = 菜单项文字，'|' 分隔）
          ui: (function() {
            const bar = document.getElementById('organize-bar');
            const menu = document.getElementById('ctx-menu');
            const title = menu ? menu.querySelector('.menu-title') : null;
            return {
              organizing: document.body.classList.contains('organizing'),
              organizeBar: bar ? !bar.hidden : null,
              menuOpen: !!menu,
              menuItems: menu ? menu.querySelectorAll('.menu-item').length : 0,
              menuTitle: title ? (title.textContent || '').trim() : '',
              menuLabels: menu ? Array.from(menu.querySelectorAll('.menu-item .menu-label')).map((n) => n.textContent).join('|') : '',
              // 拖拽排序验收：可排序分区的当前顺序（app.js finishDrag 保存并重建后的结果）
              dockOrder: Array.from(document.querySelectorAll('[data-sort-zone="dock"] [data-path]')).map((n) => n.dataset.path),
              folderOrder: Array.from(document.querySelectorAll('[data-sort-zone="folder"] [data-path]')).map((n) => n.dataset.path),
              dockWave: Array.from(document.querySelectorAll('#dock .dock-item')).slice(0, 6).map((n) => { const r = n.getBoundingClientRect(); return [Math.round(r.left + r.width / 2), Math.round(r.top + r.height / 2), n.style.transform || '']; }),
              dockHops: document.querySelectorAll('#dock .hopping').length
            };
          })(),
          // 追光光标（MATE_VERIFY_UI_MOVE 派发指针移动后读取）：内联 transform 与可见类
          glow: (function() {
            const g = document.getElementById('cursor-glow');
            return g ? { transform: g.style.transform || '', cls: g.className } : null;
          })()
        });
      } catch (e) {
        return JSON.stringify({ error: String(e && (e.stack || e.message)) });
      }
    })())JS";
    auto* done = new ExecScriptDone(domOut);
    done->setQuitHandler(quitHandler_);
    if (webview_) webview_->ExecuteScript(script.c_str(), done);
    else delete done;
    return S_OK;
  }

 private:
  std::wstring out_;
  GUID iid_{};
  std::function<void()> quitHandler_;
  ICoreWebView2* webview_ = nullptr;
};

}  // namespace

bool singleShotRequested() {
  return GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0) != 0;
}

bool requested() {
  return singleShotRequested() || !envStr("MATE_VERIFY_SHOTS").empty();
}

std::wstring singleShotPath() {
  char p[MAX_PATH]{};
  GetEnvironmentVariableA("MATE_VERIFY_SHOT", p, MAX_PATH);
  return utf8ToWide(p);
}

std::vector<std::pair<std::wstring, uint32_t>> parseShotSpec(int rebuilds) {
  std::string spec = envStr("MATE_VERIFY_SHOTS");
  std::vector<std::pair<std::wstring, uint32_t>> slots;
  size_t pos = 0;
  while (pos <= spec.size() && slots.size() < 4) {
    size_t semi = spec.find(';', pos);
    std::string item = spec.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
    size_t at = item.rfind('@');
    if (at != std::string::npos && at > 0) {
      std::string path = item.substr(0, at);
      long delay = std::strtol(item.c_str() + at + 1, nullptr, 10);
      if (!path.empty() && delay >= 0) slots.emplace_back(utf8ToWide(path), (uint32_t)delay);
    }
    if (semi == std::string::npos) break;
    pos = semi + 1;
  }
  // 重建后的一轮取证另存一份（path_rN.png），避免覆盖故障前的首屏帧
  if (rebuilds > 0) {
    const std::wstring suffix = L"_r" + std::to_wstring(rebuilds);
    for (auto& slot : slots) {
      const size_t dot = slot.first.rfind(L'.');
      if (dot == std::wstring::npos) slot.first += suffix;
      else slot.first = slot.first.substr(0, dot) + suffix + slot.first.substr(dot);
    }
  }
  return slots;
}

void captureTo(ICoreWebView2* webview, const std::wstring& path, const std::function<void()>& quitHandler) {
  if (!webview || path.empty()) return;
  IStream* st = nullptr;
  HRESULT hr = SHCreateStreamOnFileW(path.c_str(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_DENY_NONE, &st);
  logLine("[verify] SHCreateStreamOnFile hr=" + std::to_string(hr));
  if (FAILED(hr) || !st) {
    logLine("[verify] cannot create shot stream");
    if (std::getenv("MATE_VERIFY_EXIT") && quitHandler) quitHandler();
    return;
  }
  webview->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, st,
                          new CaptureDone(path, quitHandler, webview));
  st->Release();
}

}  // namespace verify
}  // namespace mt
