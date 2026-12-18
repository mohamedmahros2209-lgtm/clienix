(() => {
  const DEFAULT_HIDDEN_COLUMNS = ['address', 'contact_person'];

  const BUILTIN_COLUMNS = [
    { key: 'file', label: 'رقم الملف (رقم الفصل / الرقم الفرعي)' },
    { key: 'tax_number', label: 'التسجيل الضريبي' },
    { key: 'commercial_register', label: 'السجل التجاري' },
    { key: 'national_id', label: 'الرقم القومي' },
    { key: 'tax_office', label: 'المأمورية التابع لها' },
    { key: 'legal_entity', label: 'الكيان القانوني' },
    { key: 'activity', label: 'النشاط' },
    { key: 'phone', label: 'رقم التليفون' },
    { key: 'address', label: 'العنوان' },
    { key: 'contact_person', label: 'المسؤول / جهة الاتصال' },
  ];

  const LEGAL_ENTITIES = [
    { code: '1', label: 'فردي' },
    { code: '2', label: 'توصية بسيطة' },
    { code: '3', label: 'تضامن' },
    { code: '4', label: 'شركة واقع' },
    { code: '5', label: 'واقع ورثة' },
    { code: '6', label: 'ذات مسؤولية محدودة' },
    { code: '7', label: 'شخص واحد' },
    { code: '8', label: 'توصية بالأسهم' },
    { code: '9', label: 'مساهمة' },
  ];

  function normalizeLegalEntity(val) {
    const clean = normalizeDigits(String(val ?? '')).trim();
    if (!clean) return '';
    const m = clean.match(/^([1-9])(?:\D|$)/);
    if (m) {
      const found = LEGAL_ENTITIES.find((e) => e.code === m[1]);
      if (found) return found.label;
    }
    const byLabel = LEGAL_ENTITIES.find((e) => e.label === clean);
    return byLabel ? byLabel.label : clean;
  }

  function formatLegalEntityLabel(val) {
    const clean = normalizeDigits(String(val ?? '')).trim();
    if (!clean) return '';
    const byCode = LEGAL_ENTITIES.find((e) => e.code === clean);
    if (byCode) return byCode.label;
    const byLabel = LEGAL_ENTITIES.find((e) => e.label === clean);
    if (byLabel) return byLabel.label;
    return clean;
  }

  const CLIENT_COLLATOR = new Intl.Collator('ar', { numeric: true, sensitivity: 'base' });
  const CLIENT_PAGE_STEP = 120;

  const state = {
    theme: 'light',
    runtime: { version: '1.0.3', backend: 'sqlite', licensing: { enabled: false, valid: true, free_mode: true } },
    user: null,
    nav: 'clients',
    clients: [],
    clientsVisibleLimit: CLIENT_PAGE_STEP,
    selectedClientId: null,
    runInBackground: true,
    customColumns: [],
    hiddenColumns: [...DEFAULT_HIDDEN_COLUMNS],
    searchOpen: false,
    searchFilters: { name: '', tax: '', activity: '', fileMain: '' },
    sort: { key: null, dir: 'asc' },
    secondarySort: null,
    _suppressSortClickUntil: 0,
    updateInfo: null,
    updatePromptDismissedForVersion: null,
    latestAuditId: 0,
    syncVersion: '',
    notifications: [],
    unreadNotifications: 0,
    notifDrawerOpen: false,
    _previewBlobUrl: null,
  };

  let workspaceRenderSeq = 0;
  let searchDebounceTimer = 0;
  let liveSyncTimer = 0;

  function canViewField(fieldKey) {
    const u = state.user;
    if (!u) return true;
    if (u.role === 'admin') return true;
    const prop = `can_view_${fieldKey}`;
    if (u[prop] === undefined) return true;
    return u[prop] === true || Number(u[prop]) === 1;
  }

  function formatPrintStampText(dateObj = new Date()) {
    const p = (n) => String(n).padStart(2, '0');
    const uname = (state.user && state.user.username) ? state.user.username : 'مستخدم';
    const dStr = `${p(dateObj.getDate())} / ${p(dateObj.getMonth() + 1)} / ${dateObj.getFullYear()}`;
    const tStr = `${p(dateObj.getHours())}:${p(dateObj.getMinutes())}`;
    return `طبع بواسطة: ${uname}  |  ${dStr}  |  ${tStr}`;
  }

  // Modern Chromium (WebView2) can draw the stamp in the page margin itself (@page margin boxes),
  // so it always sits below the content, on every page, and can never be cut off or overlap text.
  function supportsPageMarginBoxes() {
    const m = /Chrome\/(\d+)/.exec((navigator && navigator.userAgent) || '');
    return Boolean(m && Number(m[1]) >= 131);
  }

  function buildPrintFooterStampHtml(dateObj = new Date()) {
    if (supportsPageMarginBoxes()) return ''; // drawn by the @page margin box (see applyDynamicPrintPageStyle)
    return `<div class="clx-print-footer-stamp">${escapeHtml(formatPrintStampText(dateObj))}</div>`;
  }

  function cssString(text) {
    return String(text).replace(/\\/g, '\\\\').replace(/"/g, '\\"').replace(/[\r\n]+/g, ' ');
  }

  function printContentBoxMm(paperSize = 'A4', orientation = 'portrait', margin = 'normal') {
    const dims = { A4: [210, 297], A5: [148, 210], Letter: [215.9, 279.4] }[paperSize] || [210, 297];
    const m = margin === 'none' ? [3, 3, 8, 3] : (margin === 'narrow' ? [5, 5, 8.5, 5] : [6, 6, 9, 6]); // top,right,bottom,left
    let [w, h] = dims;
    if (orientation === 'landscape') [w, h] = [h, w];
    return { w: Math.floor(w - m[1] - m[3] - 1), h: Math.floor(h - m[0] - m[2] - 2) };
  }

  function applyDynamicPrintPageStyle({ paperSize = 'A4', orientation = 'portrait', margin = 'normal', zeroMargin = false } = {}) {
    const mCss = zeroMargin ? '0' : margin === 'none'
      ? '3mm 3mm 8mm 3mm'
      : (margin === 'narrow' ? '5mm 5mm 8.5mm 5mm' : '6mm 6mm 9mm 6mm');
    const st = document.getElementById('clx-print-dynamic-style');
    if (st) {
      const stampRule = (!zeroMargin && supportsPageMarginBoxes())
        ? ` @bottom-left { content: "${cssString(formatPrintStampText(new Date()))}"; font: 600 9px "Segoe UI", Tahoma, sans-serif; color: #334155; direction: rtl; white-space: nowrap; text-align: left; vertical-align: top; padding: 1.2mm 0 0 2mm; }`
        : '';
      st.textContent = `@media print { @page { size: ${paperSize} ${orientation}; margin: ${mCss}; background: #ffffff;${stampRule} } }`;
    }
  }

  let rpcSeq = 0;
  const pending = new Map();

  function callBackend(method, params = {}) {
    if (!window.chrome || !window.chrome.webview) {
      return Promise.resolve({ ok: false, error: 'واجهة المعاينة فقط' });
    }
    const id = String(++rpcSeq);
    return new Promise((resolve) => {
      pending.set(id, resolve);
      window.chrome.webview.postMessage(JSON.stringify({ id, method, params }));
    });
  }

  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', (ev) => {
      let msg = ev.data;
      if (typeof msg === 'string') {
        try { msg = JSON.parse(msg); } catch { return; }
      }
      if (!msg) return;
      if (msg.id && pending.has(msg.id)) {
        const resolve = pending.get(msg.id);
        pending.delete(msg.id);
        resolve(msg.result);
        return;
      }
      if (msg.event === 'update_status' && msg.data) {
        handleIncomingUpdateInfo(msg.data, true);
      }
    });
  }

  function showToast(text) {
    const el = document.getElementById('toast-root');
    el.textContent = text;
    el.classList.remove('hidden');
    window.clearTimeout(showToast._timer);
    showToast._timer = window.setTimeout(() => el.classList.add('hidden'), 3400);
  }

  function normalizeDigits(str) {
    return String(str ?? '')
      .replace(/[٠-٩]/g, (d) => String(d.charCodeAt(0) - 0x0660))
      .replace(/[۰-۹]/g, (d) => String(d.charCodeAt(0) - 0x06f0));
  }

  function applyTheme(theme, notifyBackend = false) {
    state.theme = theme === 'dark' ? 'dark' : 'light';
    document.documentElement.setAttribute('data-theme', state.theme);
    document.querySelectorAll('.clx-theme-knob').forEach((k) => {
      k.textContent = state.theme === 'dark' ? '☾' : '☀';
    });
    if (notifyBackend) {
      void callBackend('set_ui_theme', { theme: state.theme });
    }
  }

  function escapeHtml(s) {
    return String(s ?? '')
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  }

  function isColHidden(key) {
    return state.hiddenColumns.includes(key);
  }

  async function persistHiddenColumns() {
    await callBackend('save_ui_prefs', { hidden_columns: state.hiddenColumns });
  }

  function renderUpdateAlertBanner() {
    const btn = document.getElementById('update-available-btn');
    const ver = document.getElementById('update-available-ver');
    if (state.updateInfo && state.updateInfo.update_available) {
      ver.textContent = `v${state.updateInfo.latest_version}`;
      btn.classList.remove('hidden');
    } else {
      btn.classList.add('hidden');
    }
  }

  function handleIncomingUpdateInfo(info, autoPrompt = true) {
    if (!info) return;
    state.updateInfo = info;
    renderUpdateAlertBanner();
    if (
      autoPrompt &&
      state.user &&
      info.update_available &&
      state.updatePromptDismissedForVersion !== info.latest_version &&
      !document.getElementById('clx-backdrop')
    ) {
      openUpdateModal(info);
    }
  }

  function closeModal() {
    if (state._previewBlobUrl) {
      try { URL.revokeObjectURL(state._previewBlobUrl); } catch { /* ignore */ }
      state._previewBlobUrl = null;
    }
    document.getElementById('modal-root').innerHTML = '';
  }

  function openModal(title, bodyHtml, onMount, modalExtraClass = '') {
    if (state._previewBlobUrl) {
      try { URL.revokeObjectURL(state._previewBlobUrl); } catch { /* ignore */ }
      state._previewBlobUrl = null;
    }
    const root = document.getElementById('modal-root');
    root.innerHTML = `
      <div class="clx-modal-backdrop" id="clx-backdrop">
        <div class="clx-modal ${modalExtraClass}" role="dialog" aria-modal="true">
          <div class="clx-modal-header">
            <h2 class="clx-modal-title">${escapeHtml(title)}</h2>
            <button type="button" class="clx-btn clx-btn-secondary" id="clx-modal-close">إغلاق</button>
          </div>
          <div id="clx-modal-body">${bodyHtml}</div>
        </div>
      </div>`;
    document.getElementById('clx-modal-close').onclick = closeModal;
    document.getElementById('clx-backdrop').onclick = (e) => {
      if (e.target.id === 'clx-backdrop') closeModal();
    };
    if (onMount) onMount();
  }

  // Strictly hidden update source: displays version & release notes ONLY, zero links or URLs.
  function openUpdateModal(info) {
    if (!info || !info.update_available) {
      const msg = (info && info.error)
        ? escapeHtml(info.error)
        : `أنت تستخدم أحدث إصدار من برنامج CLIENIX (<strong dir="ltr">v${escapeHtml(state.runtime.version)}</strong>).`;
      openModal('التحديثات', `
        <p style="margin:0 0 14px;line-height:1.8;">${msg}</p>
        <div class="clx-modal-footer">
          <button type="button" class="clx-btn clx-btn-primary" id="upd-ok-btn">موافق</button>
        </div>
      `, () => {
        document.getElementById('upd-ok-btn').onclick = closeModal;
      });
      return;
    }

    const curVer = escapeHtml(info.current_version || state.runtime.version);
    const newVer = escapeHtml(info.latest_version);
    openModal(`تحديث جديد متاح (v${info.latest_version})`, `
      <p style="margin:0 0 12px;line-height:1.8;">
        يتوفر إصدار جديد من البرنامج (<strong dir="ltr">v${newVer}</strong> — الإصدار الحالي <strong dir="ltr">v${curVer}</strong>). هل ترغب في تنزيل التحديث وتثبيته الآن أم متابعة العمل لاحقًا؟
      </p>
      ${info.release_notes ? `<pre style="white-space:pre-wrap;background:var(--clx-surface-elevated);padding:12px;border-radius:10px;border:1px solid var(--clx-border);font-size:12px;max-height:180px;overflow:auto;">${escapeHtml(info.release_notes)}</pre>` : ''}
      <div id="upd-progress" class="hidden" style="margin-top:10px;color:var(--clx-cyan);font-weight:700;">جاري تنزيل وتجهيز التحديث... يرجى الانتظار</div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-secondary" id="upd-later-btn">لا، لاحقًا</button>
        <button type="button" class="clx-btn clx-btn-emerald" id="upd-install-btn">نعم، تحديث وتثبيت الآن</button>
      </div>
    `, () => {
      const dismissForNow = () => {
        state.updatePromptDismissedForVersion = info.latest_version;
        closeModal();
      };
      document.getElementById('upd-later-btn').onclick = dismissForNow;
      document.getElementById('clx-modal-close').onclick = dismissForNow;
      document.getElementById('clx-backdrop').onclick = (e) => {
        if (e.target.id === 'clx-backdrop') dismissForNow();
      };
      document.getElementById('upd-install-btn').onclick = async () => {
        const btn = document.getElementById('upd-install-btn');
        const laterBtn = document.getElementById('upd-later-btn');
        const prog = document.getElementById('upd-progress');
        btn.disabled = true;
        if (laterBtn) laterBtn.disabled = true;
        prog.classList.remove('hidden');
        const res = await callBackend('install_update', {});
        if (!res || !res.ok) {
          btn.disabled = false;
          if (laterBtn) laterBtn.disabled = false;
          prog.textContent = (res && res.error) || 'تعذر بدء التحديث.';
        }
      };
    });
  }

  // Dormant Paid License Activation Modal — ONLY rendered when licensing.enabled === true
  function openLicenseModal(lic) {
    if (!lic || !lic.enabled) return;
    openModal('تفعيل ترخيص CLIENIX', `
      <div style="display:flex;align-items:center;gap:14px;margin-bottom:16px;">
        <div class="clx-ico-license" aria-hidden="true">🔑</div>
        <div>
          <div style="font-weight:700;">هذه النسخة تتطلب مفتاح تفعيل صالح</div>
          <div style="font-size:12px;color:var(--clx-ink-muted);">أرسل معرف الجهاز التالي للحصول على مفتاح التفعيل الخاص بك</div>
        </div>
      </div>
      <div class="clx-field">
        <label>معرف الجهاز (HWID)</label>
        <div class="clx-license-hwid">${escapeHtml(lic.hwid || '')}</div>
      </div>
      <div class="clx-field">
        <label for="lic-key-input">مفتاح التفعيل</label>
        <input id="lic-key-input" class="clx-input" dir="ltr" placeholder="CLX-PRO-20991231-XXXXXXXXXXXX" />
      </div>
      <div id="lic-err" class="clx-error-banner hidden"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="lic-activate-btn">تفعيل البرنامج</button>
      </div>
    `, () => {
      document.getElementById('lic-activate-btn').onclick = async () => {
        const key = document.getElementById('lic-key-input').value.trim();
        const r = await callBackend('activate_license', { key });
        if (r.ok) {
          closeModal();
          showToast('تم تفعيل الترخيص بنجاح.');
        } else {
          const err = document.getElementById('lic-err');
          err.textContent = r.error || 'مفتاح غير صالح.';
          err.classList.remove('hidden');
        }
      };
    });
  }

  function openNetworkDialog() {
    const rt = state.runtime || {};
    openModal('إعداد الشبكة وقاعدة البيانات (PostgreSQL 17/18 و SQLite)', `
      <div class="clx-form-grid">
        <div class="clx-field clx-col-span-2">
          <label for="db-backend-sel">نوع قاعدة البيانات</label>
          <select id="db-backend-sel" class="clx-select">
            <option value="sqlite" ${rt.backend !== 'postgres' ? 'selected' : ''}>قاعدة بيانات محلية (SQLite)</option>
            <option value="postgres" ${rt.backend === 'postgres' ? 'selected' : ''}>خادم شبكة مشترك (PostgreSQL 17 / 18)</option>
          </select>
        </div>
        <div class="clx-field">
          <label for="pg-host">عنوان السيرفر (IP)</label>
          <input id="pg-host" class="clx-input" dir="ltr" value="${escapeHtml(rt.postgres_host || '127.0.0.1')}" />
        </div>
        <div class="clx-field">
          <label for="pg-port">المنفذ (Port)</label>
          <input id="pg-port" class="clx-input" dir="ltr" type="number" value="${escapeHtml(rt.postgres_port || 5432)}" />
        </div>
        <div class="clx-field">
          <label for="pg-db">اسم القاعدة</label>
          <input id="pg-db" class="clx-input" dir="ltr" value="${escapeHtml(rt.postgres_dbname || 'clienix')}" />
        </div>
        <div class="clx-field">
          <label for="pg-user">المستخدم</label>
          <input id="pg-user" class="clx-input" dir="ltr" value="${escapeHtml(rt.postgres_user || 'clienix_app')}" />
        </div>
        <div class="clx-field clx-col-span-2">
          <label for="pg-pass">كلمة مرور PostgreSQL</label>
          <input id="pg-pass" class="clx-input" dir="ltr" type="password" placeholder="اتركها فارغة للإبقاء على الحالية" />
        </div>
        <div class="clx-field clx-col-span-2">
          <label for="pg-datadir">مجلد حفظ المرفقات المشترك (Archive)</label>
          <div style="display:flex;gap:8px;">
            <input id="pg-datadir" class="clx-input" dir="ltr" value="${escapeHtml(rt.data_dir || '')}" />
            <button type="button" class="clx-btn clx-btn-secondary" id="pick-datadir-btn">تصفح</button>
          </div>
        </div>
      </div>
      <div id="pg-test-msg" style="margin-top:8px;font-size:13px;font-weight:600;"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-secondary" id="pg-migrate-btn">ترحيل archive.db إلى PostgreSQL</button>
        <button type="button" class="clx-btn clx-btn-secondary" id="pg-test-btn">اختبار الاتصال</button>
        <button type="button" class="clx-btn clx-btn-primary" id="pg-save-btn">حفظ وتطبيق</button>
      </div>
    `, () => {
      const readCfg = () => ({
        backend: document.getElementById('db-backend-sel').value,
        host: document.getElementById('pg-host').value.trim(),
        port: Number(document.getElementById('pg-port').value) || 5432,
        dbname: document.getElementById('pg-db').value.trim(),
        user: document.getElementById('pg-user').value.trim(),
        password: document.getElementById('pg-pass').value,
        data_dir: document.getElementById('pg-datadir').value.trim(),
      });
      document.getElementById('pick-datadir-btn').onclick = async () => {
        const r = await callBackend('pick_data_dir', {});
        if (r.ok) document.getElementById('pg-datadir').value = r.path;
      };
      document.getElementById('pg-test-btn').onclick = async () => {
        const msg = document.getElementById('pg-test-msg');
        msg.textContent = 'جاري الاختبار...';
        const r = await callBackend('test_postgres', readCfg());
        msg.style.color = r.ok ? 'var(--clx-emerald)' : 'var(--clx-rose)';
        msg.textContent = r.message || '';
      };
      document.getElementById('pg-migrate-btn').onclick = async () => {
        const r = await callBackend('migrate_sqlite', readCfg());
        if (!r.cancelled) showToast(r.message || (r.ok ? 'تم الترحيل بنجاح' : 'فشل الترحيل'));
      };
      document.getElementById('pg-save-btn').onclick = async () => {
        const r = await callBackend('save_db_config', readCfg());
        if (r.ok) {
          state.runtime = r.runtime || state.runtime;
          document.getElementById('login-backend-badge').textContent = state.runtime.backend === 'postgres' ? 'PostgreSQL متصل' : 'SQLite محلي';
          closeModal();
          showToast('تم حفظ وتطبيق إعدادات قاعدة البيانات.');
        } else {
          const msg = document.getElementById('pg-test-msg');
          msg.style.color = 'var(--clx-rose)';
          msg.textContent = r.error || 'تعذر الحفظ.';
        }
      };
    });
  }

  function openImportClientsModal() {
    const defaultArchived = state.nav === 'archive';
    openModal('استيراد بيانات العملاء من شيت إكسل', `
      <p style="margin:0 0 12px;font-size:13px;line-height:1.7;color:var(--clx-ink-muted);">
        الأعمدة المدعومة في شيت الإكسل (<span dir="ltr">.xlsx</span> أو <span dir="ltr">.csv</span>):
        <strong style="color:var(--clx-ink);">اسم العميل، رقم الملف، رقم التسجيل، رقم السجل (اختياري)، الرقم القومي، المأمورية التابع لها، الكيان القانوني (رقم 1 إلى 9)، العنوان، النشاط، رقم التليفون</strong>
        بالإضافة إلى بيانات <strong style="color:var(--clx-ink);">المنظومة الإلكترونية (الضرائب العامة، الساب، الفاتورة الإلكترونية)</strong>.
      </p>
      <div style="font-size:11.5px;color:var(--clx-ink-muted);margin-bottom:12px;padding:8px 10px;border-radius:10px;background:var(--clx-surface-alt);border:1px solid var(--clx-border);line-height:1.7;">
        <strong>رموز الكيان القانوني في الشيت:</strong>
        1. فردي · 2. توصية بسيطة · 3. تضامن · 4. شركة واقع · 5. واقع ورثة · 6. ذات مسؤولية محدودة · 7. شخص واحد · 8. توصية بالأسهم · 9. مساهمة
      </div>
      <div class="clx-import-dest-box">
        <div style="font-size:13px;font-weight:700;">وجهة إضافة العملاء بعد الاستيراد:</div>
        <div class="clx-import-dest-row">
          <label class="clx-import-dest-opt">
            <input type="radio" name="imp-dest" id="imp-dest-active" value="active" ${!defaultArchived ? 'checked' : ''} />
            <span>العملاء النشطين</span>
          </label>
          <label class="clx-import-dest-opt">
            <input type="radio" name="imp-dest" id="imp-dest-archive" value="archive" ${defaultArchived ? 'checked' : ''} />
            <span>قائمة الحفظ (الأرشيف)</span>
          </label>
        </div>
      </div>
      <div class="clx-import-grid">
        <button type="button" class="clx-import-card" id="imp-pick-sheet-btn">
          <div class="clx-ico-license" style="width:42px;height:42px;">
            <span class="clx-ico" style="width:20px;height:20px;"><svg viewBox="0 0 24 24"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="17 8 12 3 7 8"/><line x1="12" y1="3" x2="12" y2="15"/></svg></span>
          </div>
          <div style="font-weight:700;font-size:15px;">اختيار شيت إكسل</div>
          <div style="font-size:12px;color:var(--clx-ink-muted);">اختر ملف Excel (.xlsx) أو (.csv) من جهازك لرفع العملاء وبيانات المنظومة مباشرة</div>
        </button>

        <button type="button" class="clx-import-card" id="imp-download-tpl-btn">
          <div class="clx-ico-license" style="width:42px;height:42px;background:linear-gradient(135deg,#10b981,#059669);">
            <span class="clx-ico" style="width:20px;height:20px;"><svg viewBox="0 0 24 24"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="7 10 12 15 17 10"/><line x1="12" y1="15" x2="12" y2="3"/></svg></span>
          </div>
          <div style="font-weight:700;font-size:15px;">تنزيل شيت إكسل</div>
          <div style="font-size:12px;color:var(--clx-ink-muted);">تنزيل نموذج Excel جاهز يضم بيانات العملاء والكيان القانوني (1-9) والمنظومة الإلكترونية</div>
        </button>
      </div>
      <div id="imp-status" style="margin-top:12px;font-size:13px;line-height:1.7;"></div>
    `, () => {
      const pickBtn = document.getElementById('imp-pick-sheet-btn');
      const tplBtn = document.getElementById('imp-download-tpl-btn');
      pickBtn.onclick = async () => {
        if (pickBtn.disabled) return;
        const st = document.getElementById('imp-status');
        const archivedDest = Boolean(document.getElementById('imp-dest-archive')?.checked);
        pickBtn.disabled = true;
        tplBtn.disabled = true;
        st.textContent = 'جاري قراءة واستيراد البيانات... يرجى الانتظار';
        st.style.color = 'var(--clx-ink-muted)';
        try {
          const res = await callBackend('import_clients_sheet', { archived: archivedDest });
          if (res.cancelled) {
            st.textContent = '';
            return;
          }
          if (res.ok) {
            const errs = (res.errors || []).map((x) => `<li>${escapeHtml(x)}</li>`).join('');
            const addedCnt = Number(res.added || 0);
            const mergedCnt = Number(res.merged || 0);
            const destLabel = archivedDest ? 'قائمة الحفظ' : 'العملاء النشطين';
            st.style.color = 'var(--clx-emerald)';
            st.innerHTML = `تمت إضافة <strong>${addedCnt}</strong> عميل إلى <strong>${destLabel}</strong> بنجاح${mergedCnt ? `، وإضافة <strong>${mergedCnt}</strong> ملف فرعي لعملاء بنفس الرقم الضريبي` : ''}${res.skipped ? ` (تم تخطي ${res.skipped} صف)` : ''}.${errs ? `<ul style="margin:6px 0 0;color:var(--clx-rose);">${errs}</ul>` : ''}`;
            showToast(mergedCnt ? `تم استيراد ${addedCnt} عميل (${destLabel}) ودمج ${mergedCnt} ملف فرعي.` : `تم استيراد ${addedCnt} عميل إلى ${destLabel}.`);
            if (state.nav === 'clients' || state.nav === 'archive') void renderWorkspace();
          } else {
            st.style.color = 'var(--clx-rose)';
            st.textContent = res.error || 'تعذر قراءة أو استيراد الشيت.';
          }
        } finally {
          pickBtn.disabled = false;
          tplBtn.disabled = false;
        }
      };

      tplBtn.onclick = async () => {
        if (tplBtn.disabled) return;
        tplBtn.disabled = true;
        try {
          const res = await callBackend('download_clients_template', {});
          if (!res.cancelled) {
            showToast(res.ok ? 'تم حفظ نموذج شيت الإكسل (.xlsx) بنجاح.' : (res.error || 'تعذر حفظ النموذج.'));
          }
        } finally {
          tplBtn.disabled = false;
        }
      };
    });
  }

  function openBackupModal() {
    const rt = state.runtime || {};
    const ab = rt.auto_backup || {};
    const bkEnabled = ab.enabled !== undefined ? Boolean(ab.enabled) : Boolean(rt.auto_backup_enabled);
    const curDays = Number(ab.interval_days ?? rt.auto_backup_interval_days ?? 7);
    const bkFolder = ab.folder ?? rt.auto_backup_folder ?? '';
    const bkLastAt = ab.last_backup_at ?? rt.auto_backup_last_at ?? '';
    const presetVals = [1, 7, 14, 30];
    const isCustom = !presetVals.includes(curDays);

    openModal('النسخ الاحتياطي والنسخ التلقائي المجدول', `
      <div style="display:flex;flex-direction:column;gap:14px;">
        <div style="padding:12px 14px;border-radius:12px;background:var(--clx-surface-alt);border:1px solid var(--clx-border);">
          <div style="font-weight:700;margin-bottom:10px;">النسخ الاحتياطي التلقائي حسب المدة والمكان</div>
          <div class="clx-form-grid">
            <div class="clx-field clx-col-span-2">
              <label class="clx-check-label">
                <input type="checkbox" id="bk-enabled" ${bkEnabled ? 'checked' : ''} />
                <span>تفعيل النسخ الاحتياطي التلقائي</span>
              </label>
            </div>
            <div class="clx-field">
              <label for="bk-interval">تكرار النسخ التلقائي</label>
              <select id="bk-interval" class="clx-select">
                <option value="1" ${curDays === 1 ? 'selected' : ''}>يوميًا (كل يوم)</option>
                <option value="7" ${curDays === 7 ? 'selected' : ''}>أسبوعيًا (كل 7 أيام)</option>
                <option value="14" ${curDays === 14 ? 'selected' : ''}>كل أسبوعين (14 يومًا)</option>
                <option value="30" ${curDays === 30 ? 'selected' : ''}>شهريًا (كل 30 يومًا)</option>
                <option value="custom" ${isCustom ? 'selected' : ''}>مدة مخصصة بالأيام</option>
              </select>
            </div>
            <div class="clx-field ${isCustom ? '' : 'hidden'}" id="bk-custom-wrap">
              <label for="bk-custom-days">عدد الأيام</label>
              <input id="bk-custom-days" class="clx-input" type="number" min="1" max="365" dir="ltr" value="${curDays}" />
            </div>
            <div class="clx-field clx-col-span-2">
              <label for="bk-folder">مجلد حفظ النسخ الاحتياطية</label>
              <div style="display:flex;gap:8px;">
                <input id="bk-folder" class="clx-input" dir="ltr" value="${escapeHtml(bkFolder)}" placeholder="اختر مجلدًا على الجهاز أو الشبكة..." />
                <button type="button" class="clx-btn clx-btn-secondary" id="bk-pick-dir">تصفح</button>
              </div>
            </div>
          </div>
          <div style="font-size:12px;color:var(--clx-ink-muted);margin-top:6px;">
            آخر نسخة تلقائية: <span dir="ltr">${escapeHtml(bkLastAt || 'لم يتم التنفيذ بعد')}</span>
          </div>
          <div style="display:flex;gap:8px;flex-wrap:wrap;margin-top:12px;">
            <button type="button" class="clx-btn clx-btn-primary" id="bk-save-cfg">حفظ إعدادات التلقائي</button>
            <button type="button" class="clx-btn clx-btn-emerald" id="bk-run-now">تشغيل نسخة تلقائية الآن</button>
          </div>
        </div>

        <div style="display:flex;align-items:center;justify-content:space-between;gap:10px;padding:12px 14px;border-radius:12px;background:var(--clx-surface-alt);border:1px solid var(--clx-border);">
          <div>
            <div style="font-weight:700;">نسخة احتياطية كاملة يدوية (.zip)</div>
            <div style="font-size:12px;color:var(--clx-ink-muted);">حزمة ZIP شاملة تضم قاعدة البيانات بالكامل مع جميع الملفات والمستندات الممسوحة (السكان)</div>
          </div>
          <button type="button" class="clx-btn clx-btn-secondary" id="bk-manual-btn">حفظ نسخة كاملة (.zip)</button>
        </div>

        ${state.user?.role === 'admin' ? `
          <div style="display:flex;align-items:center;justify-content:space-between;gap:10px;padding:12px 14px;border-radius:12px;background:var(--clx-surface-alt);border:1px solid var(--clx-border);">
            <div>
              <div style="font-weight:700;">استعادة نسخة احتياطية كاملة</div>
              <div style="font-size:12px;color:var(--clx-ink-muted);">استرجاع حزمة ZIP (أو JSON) لإعادة العملاء والمستخدمين والمجلدات وكافة الملفات الممسوحة دون أي نقص</div>
            </div>
            <button type="button" class="clx-btn clx-btn-danger" id="bk-restore-btn">استعادة نسخة (.zip)</button>
          </div>
        ` : ''}
      </div>
      <div id="bk-msg" style="margin-top:10px;font-size:13px;font-weight:600;"></div>
    `, () => {
      const intSel = document.getElementById('bk-interval');
      const customWrap = document.getElementById('bk-custom-wrap');
      intSel.onchange = () => customWrap.classList.toggle('hidden', intSel.value !== 'custom');

      const readDays = () => intSel.value === 'custom'
        ? Math.max(1, Number(document.getElementById('bk-custom-days').value) || 7)
        : Number(intSel.value);

      document.getElementById('bk-pick-dir').onclick = async () => {
        const r = await callBackend('pick_backup_dir', {});
        if (r.ok) document.getElementById('bk-folder').value = r.path;
      };

      document.getElementById('bk-save-cfg').onclick = async () => {
        const r = await callBackend('save_backup_config', {
          enabled: document.getElementById('bk-enabled').checked,
          interval_days: readDays(),
          folder: document.getElementById('bk-folder').value.trim(),
        });
        const msg = document.getElementById('bk-msg');
        if (r.ok) {
          if (r.runtime) state.runtime = r.runtime;
          msg.style.color = 'var(--clx-emerald)';
          msg.textContent = 'تم حفظ جدول النسخ الاحتياطي التلقائي.';
          showToast('تم حفظ إعدادات النسخ الاحتياطي.');
        } else {
          msg.style.color = 'var(--clx-rose)';
          msg.textContent = r.error || 'تعذر الحفظ.';
        }
      };

      document.getElementById('bk-run-now').onclick = async () => {
        await callBackend('save_backup_config', {
          enabled: document.getElementById('bk-enabled').checked,
          interval_days: readDays(),
          folder: document.getElementById('bk-folder').value.trim(),
        });
        const r = await callBackend('run_backup_now', {});
        const msg = document.getElementById('bk-msg');
        if (r.ok) {
          if (r.runtime) state.runtime = r.runtime;
          const bundled = Number(r.files_bundled || 0);
          msg.style.color = 'var(--clx-emerald)';
          msg.textContent = `تم إنشاء النسخة الكاملة (.zip) وتضمين ${bundled} ملف ممسوح: ${r.file || ''}`;
          showToast(`تم إنشاء النسخة الاحتياطية الكاملة (.zip) — ${bundled} ملف.`);
        } else {
          msg.style.color = 'var(--clx-rose)';
          msg.textContent = r.error || 'تعذر تنفيذ النسخ الاحتياطي.';
        }
      };

      document.getElementById('bk-manual-btn').onclick = async () => {
        const btn = document.getElementById('bk-manual-btn');
        btn.disabled = true;
        btn.textContent = 'جاري الضغط والحفظ...';
        const res = await callBackend('create_backup', {});
        btn.disabled = false;
        btn.textContent = 'حفظ نسخة كاملة (.zip)';
        if (!res.cancelled) {
          const msg = document.getElementById('bk-msg');
          if (res.ok) {
            const bundled = Number(res.files_bundled || 0);
            msg.style.color = 'var(--clx-emerald)';
            msg.textContent = `تم حفظ الحزمة الكاملة (.zip) بنجاح وتضمين ${bundled} ملف ممسوح.`;
            showToast(`تم حفظ النسخة الكاملة (.zip) — ${bundled} ملف ممسوح.`);
          } else {
            msg.style.color = 'var(--clx-rose)';
            msg.textContent = res.error || 'تعذر الحفظ.';
            showToast(res.error || 'تعذر الحفظ');
          }
        }
      };

      const restoreBtn = document.getElementById('bk-restore-btn');
      if (restoreBtn) {
        restoreBtn.onclick = () => {
          askConfirm(
            'استعادة نسخة احتياطية كاملة',
            'سيتم استبدال البيانات الحالية بمحتوى حزمة النسخة الاحتياطية واسترجاع كافة الملفات والمستندات الممسوحة. هل تريد المتابعة؟',
            'اختيار الملف والاستعادة',
            async () => {
              const res = await callBackend('restore_backup', {});
              if (!res || res.cancelled) return;
              if (res.ok) {
                closeModal();
                showToast(`تمت الاستعادة: ${res.restored_clients || 0} عميل و ${res.restored_files || 0} ملف.`);
                state.nav = 'clients';
                void renderWorkspace();
              } else {
                showToast(res.error || 'تعذرت استعادة النسخة الاحتياطية.');
              }
            }
          );
        };
      }
    });
  }

  function buildClientsPrintableHtml(rows) {
    const today = new Date().toISOString().slice(0, 10);
    const vTax = canViewField('tax_number');
    const vComm = canViewField('commercial_register');
    const vNat = canViewField('national_id');
    const vOffice = canViewField('tax_office');
    const vAddr = canViewField('address');
    const vPhone = canViewField('phone');

    return `
      <div class="clx-pdf-header">
        <div>
          <h2 style="margin:0 0 4px;">CLIENIX — كشف بيانات العملاء</h2>
          <div style="font-size:12px;color:#475569;">إجمالي العملاء: ${rows.length}</div>
        </div>
        <div style="font-size:12px;color:#475569;" dir="ltr">${today}</div>
      </div>
      <table class="clx-pdf-table">
        <thead>
          <tr>
            <th>م</th>
            <th>اسم العميل</th>
            <th>رقم الفصل</th>
            <th>الرقم الفرعي</th>
            ${vTax ? '<th>رقم التسجيل</th>' : ''}
            ${vComm ? '<th>رقم السجل</th>' : ''}
            ${vNat ? '<th>الرقم القومي</th>' : ''}
            ${vOffice ? '<th>المأمورية التابع لها</th>' : ''}
            <th>الكيان القانوني</th>
            ${vAddr ? '<th>العنوان</th>' : ''}
            <th>النشاط</th>
            ${vPhone ? '<th>رقم التليفون</th>' : ''}
          </tr>
        </thead>
        <tbody>
          ${rows.map((c, idx) => `
            <tr>
              <td>${idx + 1}</td>
              <td>${escapeHtml(c.client_name)}</td>
              <td dir="ltr">${escapeHtml(c.file_number)}</td>
              <td dir="ltr">${escapeHtml(c.file_sub)}</td>
              ${vTax ? `<td dir="ltr">${escapeHtml(c.tax_number)}</td>` : ''}
              ${vComm ? `<td dir="ltr">${escapeHtml(c.commercial_register)}</td>` : ''}
              ${vNat ? `<td dir="ltr">${escapeHtml(c.national_id)}</td>` : ''}
              ${vOffice ? `<td>${escapeHtml(c.tax_office)}</td>` : ''}
              <td>${escapeHtml(formatLegalEntityLabel(c.legal_entity))}</td>
              ${vAddr ? `<td>${escapeHtml(c.address)}</td>` : ''}
              <td>${escapeHtml(c.activity)}</td>
              ${vPhone ? `<td dir="ltr">${escapeHtml(c.phone)}</td>` : ''}
            </tr>
          `).join('')}
        </tbody>
      </table>`;
  }

  async function printClientsSheetOrPdf(asPdf = true, printOpts = { paperSize: 'A4', orientation: 'landscape', margin: 'normal' }) {
    const r = await callBackend('list_clients', { archived: state.nav === 'archive' });
    const rows = sortClientsList((r && r.clients) || state.clients || [], state.sort, state.secondarySort);
    const sheet = document.getElementById('clx-pdf-export-sheet');
    applyDynamicPrintPageStyle(printOpts);
    sheet.classList.remove('clx-fullpage-mode');
    sheet.classList.toggle('has-fallback-stamp', !supportsPageMarginBoxes());
    sheet.innerHTML = buildClientsPrintableHtml(rows) + buildPrintFooterStampHtml();

    if (asPdf && window.chrome && window.chrome.webview) {
      const res = await callBackend('export_clients_pdf', {});
      sheet.innerHTML = '';
      sheet.classList.remove('has-fallback-stamp');
      if (!res.cancelled) {
        showToast(res.ok ? 'تم تصدير ملف PDF بنجاح.' : (res.error || 'تعذر تصدير PDF.'));
      }
    } else {
      window.print();
      sheet.innerHTML = '';
      sheet.classList.remove('has-fallback-stamp');
    }
  }

  async function exportClientsPdfFlow() {
    await printClientsSheetOrPdf(true);
  }

  async function openClientsPrintPreview() {
    const rows = getFilteredClients();
    openPrintPreviewModal({
      title: 'عرض للطباعة — كشف العملاء',
      defaultOrientation: 'landscape',
      htmlBuilder: () => buildClientsPrintableHtml(rows),
    });
  }

  function openSettingsModal() {
    const isAdmin = state.user?.role === 'admin';
    openModal('الإعدادات', `
      <div class="clx-settings-stack">
        ${isAdmin ? `
          <div class="clx-settings-card">
            <div class="clx-settings-card-title">الشبكة و PostgreSQL</div>
            <div class="clx-settings-card-desc">إعداد الاتصال بقاعدة البيانات المشتركة PostgreSQL 17 / 18 أو SQLite وتحديد مجلد حفظ المرفقات المشترك (Archive).</div>
            <div>
              <button type="button" class="clx-btn clx-btn-secondary" id="set-network-btn">إعداد الشبكة و PostgreSQL</button>
            </div>
          </div>
        ` : ''}

        <div class="clx-settings-card">
          <div class="clx-settings-card-title">التشغيل في الخلفية والنظام</div>
          <div class="clx-settings-card-desc">عند التفعيل، يتم تصغير البرنامج إلى شريط المهام في الخلفية عند الضغط على إغلاق النافذة مع استمرار استلام الإشعارات والتنبيهات.</div>
          <div style="display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:10px;">
            <label class="clx-check-label">
              <input type="checkbox" id="set-bg-chk" ${state.runInBackground ? 'checked' : ''} />
              <span>تشغيل البرنامج في الخلفية عند الإغلاق</span>
            </label>
            <button type="button" class="clx-btn clx-btn-danger" id="set-exit-app-btn" style="padding:6px 12px;font-size:12px;">إغلاق البرنامج نهائيًا</button>
          </div>
        </div>

        <div class="clx-settings-card">
          <div class="clx-settings-card-title">النسخ الاحتياطي الكامل (.zip) والاستعادة</div>
          <div class="clx-settings-card-desc">ضبط النسخ الاحتياطي التلقائي أو أخذ/استعادة حزمة ZIP كاملة تضم قاعدة البيانات وكافة الملفات الممسوحة.</div>
          <div>
            <button type="button" class="clx-btn clx-btn-primary" id="set-backup-btn">إدارة النسخ الاحتياطي</button>
          </div>
        </div>

        <div class="clx-settings-card">
          <div class="clx-settings-card-title">تحديثات النظام</div>
          <div class="clx-settings-card-desc">فحص توفر إصدارات جديدة من CLIENIX وتثبيتها تلقائيًا (<span dir="ltr">v${escapeHtml(state.runtime?.version || '1.0.3')}</span>).</div>
          <div>
            <button type="button" class="clx-btn clx-btn-secondary" id="set-updates-btn">التحقق من التحديثات</button>
          </div>
        </div>

        <div class="clx-settings-card">
          <div class="clx-settings-card-title">تصدير والطباعة للعملاء</div>
          <div class="clx-settings-card-desc">تصدير سجل العملاء بصيغ CSV أو Excel (.xlsx) أو مستند PDF أو العرض وتنسيق الطباعة.</div>
          <div style="display:flex;gap:8px;flex-wrap:wrap;">
            <button type="button" class="clx-btn clx-btn-secondary" id="set-export-csv-btn">تصدير CSV</button>
            <button type="button" class="clx-btn clx-btn-emerald" id="set-export-xlsx-btn">تصدير Excel (.xlsx)</button>
            <button type="button" class="clx-btn clx-btn-secondary" id="set-print-preview-btn">عرض للطباعة</button>
            <button type="button" class="clx-btn clx-btn-primary" id="set-export-pdf-btn">تصدير PDF</button>
          </div>
        </div>
      </div>
    `, () => {
      const netBtn = document.getElementById('set-network-btn');
      if (netBtn) {
        netBtn.onclick = () => {
          closeModal();
          openNetworkDialog();
        };
      }
      document.getElementById('set-bg-chk').onchange = async (e) => {
        state.runInBackground = Boolean(e.target.checked);
        await callBackend('save_ui_prefs', { run_in_background: state.runInBackground });
        showToast(state.runInBackground ? 'تم تفعيل التشغيل في الخلفية عند إغلاق النافذة.' : 'سيتم إغلاق البرنامج بالكامل عند إغلاق النافذة.');
      };
      document.getElementById('set-exit-app-btn').onclick = () => {
        askConfirm('إغلاق البرنامج نهائيًا', 'هل تريد إغلاق برنامج CLIENIX بالكامل من الخلفية؟', 'إغلاق نهائي', async () => {
          await callBackend('exit_app', {});
        });
      };
      document.getElementById('set-backup-btn').onclick = () => {
        closeModal();
        openBackupModal();
      };
      document.getElementById('set-updates-btn').onclick = async () => {
        const btn = document.getElementById('set-updates-btn');
        btn.disabled = true;
        btn.textContent = 'جاري الفحص...';
        const info = await callBackend('check_updates', {});
        btn.disabled = false;
        btn.textContent = 'التحقق من التحديثات الآن';
        handleIncomingUpdateInfo(info, false);
        openUpdateModal(info);
      };
      document.getElementById('set-export-csv-btn').onclick = async () => {
        const res = await callBackend('export_clients_csv', {});
        if (!res.cancelled) showToast(res.ok ? 'تم تصدير ملف CSV بنجاح.' : (res.error || 'تعذر التصدير.'));
      };
      document.getElementById('set-export-xlsx-btn').onclick = async () => {
        const res = await callBackend('export_clients_xlsx', {});
        if (!res.cancelled) showToast(res.ok ? 'تم تصدير ملف Excel (.xlsx) بنجاح.' : (res.error || 'تعذر تصدير Excel.'));
      };
      document.getElementById('set-print-preview-btn').onclick = () => {
        closeModal();
        void openClientsPrintPreview();
      };
      document.getElementById('set-export-pdf-btn').onclick = () => exportClientsPdfFlow();
    });
  }

  function openManageFieldsModal() {
    openModal('إدارة وإضافة حقول القائمة الرئيسية', `
      <div style="display:flex;flex-direction:column;gap:14px;">
        <div>
          <div style="font-weight:700;margin-bottom:8px;">الأعمدة الأساسية (يمكن إظهارها أو إخفاؤها أو سحبها لأعلى بالماوس)</div>
          <div style="display:grid;grid-template-columns:repeat(auto-fill,minmax(190px,1fr));gap:8px;">
            ${BUILTIN_COLUMNS.map((col) => `
              <label class="clx-check-label" style="padding:8px 10px;border-radius:10px;border:1px solid var(--clx-border);background:var(--clx-surface-alt);">
                <input type="checkbox" class="mf-col-chk" value="${escapeHtml(col.key)}" ${!isColHidden(col.key) ? 'checked' : ''} />
                <span>${escapeHtml(col.label)}</span>
              </label>
            `).join('')}
          </div>
        </div>

        <div>
          <div style="font-weight:700;margin-bottom:8px;">الحقول المخصصة للعملاء</div>
          <div style="display:flex;gap:8px;margin-bottom:10px;">
            <input id="mf-new-label" class="clx-input" placeholder="اسم الحقل الجديد (مثال: المأمورية المختصة)..." />
            <button type="button" class="clx-btn clx-btn-primary" id="mf-add-btn">+ إضافة حقل</button>
          </div>
          <div id="mf-custom-list" style="display:flex;flex-direction:column;gap:8px;">
            ${state.customColumns.length === 0
              ? '<div style="font-size:12px;color:var(--clx-ink-muted);">لا توجد حقول مخصصة مضافة بعد.</div>'
              : state.customColumns.map((f) => `
                <div style="display:flex;align-items:center;justify-content:space-between;gap:8px;padding:8px 10px;border-radius:10px;border:1px solid var(--clx-border);background:var(--clx-surface-alt);">
                  <label class="clx-check-label">
                    <input type="checkbox" class="mf-col-chk" value="${escapeHtml(f.field_key)}" ${!isColHidden(f.field_key) ? 'checked' : ''} />
                    <span>${escapeHtml(f.label)}</span>
                  </label>
                  <button type="button" class="clx-btn clx-btn-danger mf-del-custom" data-key="${escapeHtml(f.field_key)}" style="padding:4px 10px;font-size:12px;">حذف</button>
                </div>
              `).join('')}
          </div>
        </div>
      </div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="mf-apply-btn">حفظ وتطبيق على الجدول</button>
      </div>
    `, () => {
      const saveVisibility = async () => {
        const nextHidden = [];
        document.querySelectorAll('.mf-col-chk').forEach((chk) => {
          if (!chk.checked) nextHidden.push(chk.value);
        });
        state.hiddenColumns = nextHidden;
        await persistHiddenColumns();
      };

      document.getElementById('mf-add-btn').onclick = async () => {
        const label = document.getElementById('mf-new-label').value.trim();
        if (!label) { showToast('أدخل اسم الحقل أولًا.'); return; }
        const res = await callBackend('add_custom_field', { label });
        if (res.ok) {
          showToast('تمت إضافة الحقل الجديد.');
          const fl = await callBackend('list_custom_fields', {});
          state.customColumns = fl.fields || state.customColumns;
          openManageFieldsModal();
          void renderWorkspace();
        } else {
          showToast(res.error || 'تعذرت إضافة الحقل.');
        }
      };

      document.querySelectorAll('.mf-del-custom').forEach((btn) => {
        btn.onclick = async () => {
          const key = btn.getAttribute('data-key');
          await callBackend('delete_custom_field', { field_key: key });
          state.hiddenColumns = state.hiddenColumns.filter((k) => k !== key);
          await persistHiddenColumns();
          const fl = await callBackend('list_custom_fields', {});
          state.customColumns = fl.fields || [];
          openManageFieldsModal();
          void renderWorkspace();
        };
      });

      document.getElementById('mf-apply-btn').onclick = async () => {
        await saveVisibility();
        closeModal();
        void renderWorkspace();
      };
    });
  }

  async function openDocumentExternal(docId) {
    const r = await callBackend('open_document', { doc_id: docId });
    if (!r || !r.ok) showToast((r && r.error) || 'تعذر فتح الملف.');
  }

  async function openDocument(docId) {
    await openPrintPreviewModal({ title: 'عرض المستند', docId });
  }

  function decodeBase64ToBlobUrl(b64, mime) {
    const bin = atob(b64);
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i += 1) bytes[i] = bin.charCodeAt(i);
    const blob = new Blob([bytes], { type: mime || 'application/octet-stream' });
    return URL.createObjectURL(blob);
  }

  async function openPrintPreviewModal({ title = 'عرض وتنسيق للطباعة', docId = 0, defaultOrientation = 'portrait', htmlBuilder = null }) {
    const [previewRes, printersRes] = await Promise.all([
      docId > 0 ? callBackend('get_document_preview', { doc_id: docId }) : Promise.resolve(null),
      callBackend('list_printers', {}),
    ]);
    // Word / Excel files are opened (and printed) in their original program, not inside CLIENIX.
    if (docId > 0 && !htmlBuilder && previewRes && previewRes.ok &&
        ['.doc', '.docx', '.docm', '.rtf', '.xls', '.xlsx', '.xlsm', '.xlsb'].includes(String(previewRes.ext || '').toLowerCase())) {
      await openDocumentExternal(docId);
      showToast('تم فتح الملف في برنامجه الأصلي — اطبع منه مباشرة.');
      return;
    }
    const printers = (printersRes && printersRes.printers) || [];
    const defPrinter = (printersRes && printersRes.default) || '';
    const stampText = formatPrintStampText();
    const canWebviewPrint = Boolean(
      htmlBuilder ||
      (previewRes && previewRes.ok && ['image', 'text', 'pdf'].includes(previewRes.kind))
    );

    openModal(title, `
      <div class="clx-print-preview-layout">
        <div class="clx-print-controls">
          <div style="display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap;">
            <div style="font-weight:800;font-size:14px;">إعدادات التنسيق والطباعة</div>
            <span id="pp-dim-badge" class="clx-badge clx-badge-cyan" dir="ltr" style="font-size:11px;">A4 · 100%</span>
          </div>
          <div class="clx-field">
            <label for="pp-paper">حجم الورق</label>
            <select id="pp-paper" class="clx-select">
              <option value="A4" selected>A4 قياسي (210×297)</option>
              <option value="A5">A5 متوسط (148×210)</option>
              <option value="Letter">Letter (216×279)</option>
            </select>
          </div>
          <div class="clx-field">
            <label for="pp-orient">اتجاه الصفحة</label>
            <select id="pp-orient" class="clx-select">
              <option value="portrait" ${defaultOrientation === 'portrait' ? 'selected' : ''}>طولي (Portrait)</option>
              <option value="landscape" ${defaultOrientation === 'landscape' ? 'selected' : ''}>عرضي (Landscape)</option>
            </select>
          </div>
          <div class="clx-field">
            <label for="pp-margin">الهوامش</label>
            <select id="pp-margin" class="clx-select">
              <option value="normal" selected>هوامش قياسية</option>
              <option value="narrow">هوامش ضيقة</option>
              <option value="none">بدون هوامش</option>
            </select>
          </div>
          <div class="clx-field">
            <label for="pp-scale">مقياس الرسم / التكبير</label>
            <select id="pp-scale" class="clx-select">
              <option value="1" selected>100% (طبيعي)</option>
              <option value="0.9">90%</option>
              <option value="0.8">80%</option>
              <option value="0.7">70% (احتواء واسع)</option>
            </select>
          </div>
          <div class="clx-field">
            <label for="pp-duplex">الطباعة على الوجهين</label>
            <select id="pp-duplex" class="clx-select">
              <option value="simplex" selected>وجه واحد (عادي)</option>
              <option value="duplex_long">وجهين — الحافة الطويلة</option>
              <option value="duplex_short">وجهين — الحافة القصيرة</option>
            </select>
          </div>
          <div class="clx-field hidden" id="pp-range-field">
            <label>نطاق الطباعة</label>
            <div id="pp-range-radios">
              <label class="clx-range-opt"><input type="radio" name="pp-range" id="pp-range-all" value="all" checked /> <span>المستند كله</span></label>
              <label class="clx-range-opt"><input type="radio" name="pp-range" id="pp-range-custom" value="custom" /> <span>صفحات محددة</span></label>
              <div class="clx-range-row hidden" id="pp-range-box">
                <span>من صفحة</span>
                <input type="number" id="pp-from" class="clx-input" min="1" value="1" dir="ltr" />
                <span>إلى صفحة</span>
                <input type="number" id="pp-to" class="clx-input" min="1" value="1" dir="ltr" />
                <span id="pp-range-total" class="clx-range-total"></span>
              </div>
              <div id="pp-range-status" class="clx-range-note hidden"></div>
            </div>
            <div id="pp-range-note" class="clx-range-note hidden">تحديد صفحات معينة متاح لملفات PDF فقط.</div>
          </div>
          ${printers.length ? `
            <div class="clx-field" style="margin-top:4px;">
              <label for="pp-printer-sel">الطابعة</label>
              <div class="clx-printer-row">
                <select id="pp-printer-sel" class="clx-select">
                  ${printers.map((n) => `<option value="${escapeHtml(n)}" ${n === defPrinter ? 'selected' : ''}>${escapeHtml(n)}${n === defPrinter ? ' (الافتراضية)' : ''}</option>`).join('')}
                </select>
                <button type="button" class="clx-btn clx-btn-secondary" id="pp-printer-props-btn" style="padding:7px 10px;font-size:12px;white-space:nowrap;">إعدادات الطابعة</button>
              </div>
            </div>
          ` : ''}
          <div id="pp-msg" style="font-size:12px;font-weight:700;color:var(--clx-rose);"></div>
          <div style="display:flex;flex-direction:column;gap:8px;margin-top:auto;">
            ${canWebviewPrint
              ? `<button type="button" class="clx-btn clx-btn-primary" id="pp-print-btn">طباعة الآن</button>
                 <button type="button" class="clx-btn clx-btn-secondary" id="pp-sys-print-btn">طباعة بالنظام</button>
                 <button type="button" class="clx-btn clx-btn-emerald" id="pp-pdf-btn">حفظ كملف PDF</button>`
              : ''}
            ${docId > 0 && printers.length && !canWebviewPrint ? `<button type="button" class="clx-btn clx-btn-primary" id="pp-direct-print-btn">طباعة مباشرة على الطابعة</button>` : ''}
            ${docId > 0 ? `<button type="button" class="clx-btn clx-btn-secondary" id="pp-open-ext-btn">فتح بالبرنامج الخارجي</button>` : ''}
          </div>
        </div>

        <div class="clx-print-canvas-wrap">
          <div id="pp-paper-sheet" class="clx-print-paper orient-${defaultOrientation}">
            <div id="pp-paper-inner"></div>
            <div id="pp-paper-stamp" class="clx-print-paper-stamp">${escapeHtml(stampText)}</div>
          </div>
        </div>
      </div>
    `, () => {
      const paperSel = document.getElementById('pp-paper');
      const orientSel = document.getElementById('pp-orient');
      const marginSel = document.getElementById('pp-margin');
      const scaleSel = document.getElementById('pp-scale');
      const duplexSel = document.getElementById('pp-duplex');
      const printerSel = document.getElementById('pp-printer-sel');
      const sheetEl = document.getElementById('pp-paper-sheet');
      const innerEl = document.getElementById('pp-paper-inner');

      const rangeFieldEl = document.getElementById('pp-range-field');
      let viewerCtl = null;
      let viewerReady = Promise.resolve();
      let hasViewer = false;
      let pagePrev = false;
      let printableInnerHtml = '';
      if (htmlBuilder) {
        printableInnerHtml = htmlBuilder();
        innerEl.innerHTML = printableInnerHtml;
      } else if (docId > 0) {
        if (!previewRes || !previewRes.ok) {
          innerEl.innerHTML = `<div class="clx-error-banner">${escapeHtml((previewRes && previewRes.error) || 'تعذرت معاينة المستند.')}</div>`;
        } else if (['image', 'text', 'pdf'].includes(previewRes.kind)) {
          hasViewer = true;
          innerEl.innerHTML = `
            <div class="clx-pdf-header">
              <strong>${escapeHtml(previewRes.filename || 'مستند')}</strong>
              <span id="pp-view-info" dir="ltr" style="font-size:11px;color:#475569;"></span>
            </div>
            <div id="pp-viewer" class="clx-vw-root"><div class="clx-vw-loading">جارٍ تحميل المستند...</div></div>`;
          const host = document.getElementById('pp-viewer');
          viewerReady = (async () => {
            try {
              if (!window.ClxViewer) throw new Error('وحدة العرض غير متاحة.');
              viewerCtl = await window.ClxViewer.render(host, previewRes, {
                headless: previewRes.kind === 'pdf' || previewRes.kind === 'image',
              });
              if (!viewerCtl) {
                host.innerHTML = '<div class="clx-error-banner">لا يمكن عرض هذا النوع داخل البرنامج، استخدم «فتح بالبرنامج الخارجي».</div>';
                return;
              }
              const info = document.getElementById('pp-view-info');
              if (info && viewerCtl.kind === 'pdf') info.textContent = `${viewerCtl.pageCount} صفحة`;
              rangeFieldEl.classList.remove('hidden');
              if (viewerCtl.supportsRange) {
                document.getElementById('pp-to').value = String(viewerCtl.pageCount);
                document.getElementById('pp-to').max = String(viewerCtl.pageCount);
                document.getElementById('pp-from').max = String(viewerCtl.pageCount);
                document.getElementById('pp-range-total').textContent = `(من أصل ${viewerCtl.pageCount})`;
              } else {
                document.getElementById('pp-range-radios').classList.add('hidden');
                document.getElementById('pp-range-note').classList.remove('hidden');
              }
              if (viewerCtl.pageBased) {
                // Documents fill the page: no extra margins, and the page follows the document's own orientation.
                pagePrev = true;
                marginSel.value = 'none';
                const sz = viewerCtl.firstPageSize;
                if (sz && sz.width && sz.height) orientSel.value = sz.width > sz.height ? 'landscape' : 'portrait';
                syncPreviewLayout();
              }
              syncRangeStatus();
            } catch (e) {
              host.innerHTML = `<div class="clx-error-banner">${escapeHtml((e && e.message) || 'تعذر عرض المستند.')}</div>`;
            }
          })();
        } else {
          innerEl.innerHTML = `
            <div style="padding:32px 20px;text-align:center;">
              <h3 style="margin:0 0 8px;">${escapeHtml(previewRes.filename || 'ملف مستند')}</h3>
              <p style="margin:0 0 12px;color:#475569;font-size:13px;">${escapeHtml(previewRes.note || `هذا الملف بصيغة (${previewRes.ext || ''}) ويُعرض في برنامجه المخصص أو يُرسل مباشرة للطابعة.`)}</p>
              <span class="clx-badge clx-badge-cyan" dir="ltr">${Math.max(1, Math.round(Number(previewRes.size_bytes || 0) / 1024))} KB</span>
            </div>`;
        }
      }

      const dimBadgeEl = document.getElementById('pp-dim-badge');
      // ---- Live print preview for PDF pages / images: the sheets below follow the side panel exactly
      // (paper size, orientation, margins, scale, page range) and are the same layout that gets printed.
      const MM_PX = 96 / 25.4;
      function pageGeometry() {
        const dims = { A4: [210, 297], A5: [148, 210], Letter: [215.9, 279.4] }[paperSel.value] || [210, 297];
        let [pw, ph] = dims;
        if (orientSel.value === 'landscape') [pw, ph] = [ph, pw];
        const mg = marginSel.value;
        const m = mg === 'none' ? [3, 3, 8, 3] : (mg === 'narrow' ? [5, 5, 8.5, 5] : [6, 6, 9, 6]); // top,right,bottom,left (mm)
        const scale = Number(scaleSel.value || 1);
        const boxW = Math.max(20, pw - m[1] - m[3]);
        const boxH = Math.max(20, ph - m[0] - m[2] - 1.5); // slack so rounding never creates an extra page
        return { pw, ph, m, fitW: boxW * scale, fitH: boxH * scale };
      }
      const sheetCss = (g) => `width:${g.pw}mm;height:${g.ph}mm;padding:${g.m[0]}mm ${g.m[1]}mm ${g.m[2]}mm ${g.m[3]}mm;`;
      const fitCss = (g) => `width:${g.fitW.toFixed(1)}mm;height:${g.fitH.toFixed(1)}mm;`;

      const previewImgCache = new Map();
      let previewIo = null;
      let previewChain = Promise.resolve();
      let previewRenderTimer = null;

      function renderSheetPreview() {
        const host = document.getElementById('pp-viewer');
        if (!host || !viewerCtl || !viewerCtl.pageBased) return;
        let range;
        try { range = readPrintRange(); } catch (e) { range = { from: 1, to: viewerCtl.pageCount }; }
        const g = pageGeometry();
        const availW = Math.max(300, (host.clientWidth || 800) - 12);
        const zoom = Math.max(0.3, Math.min(1.5, availW / (g.pw * MM_PX)));
        const stamp = escapeHtml(formatPrintStampText(new Date()));
        let html = '';
        for (let n = range.from; n <= range.to; n += 1) {
          const cached = previewImgCache.get(n);
          html += `<div class="clx-prev-sheet" data-page="${n}" style="${sheetCss(g)}">
            <div class="clx-fit" style="${fitCss(g)}">${cached ? `<img src="${cached}" alt="" />` : '<span class="clx-prev-loading">جارٍ تحميل الصفحة...</span>'}</div>
            <div class="clx-fullpage-stamp">${stamp}</div>
            ${viewerCtl.pageCount > 1 ? `<span class="clx-vw-page-no">صفحة ${n} / ${viewerCtl.pageCount}</span>` : ''}
          </div>`;
        }
        host.innerHTML = `<div class="clx-sheetprev" style="zoom:${zoom.toFixed(3)}">${html}</div>`;

        if (previewIo) previewIo.disconnect();
        const loadSheet = (el) => {
          const n = Number(el.getAttribute('data-page'));
          previewChain = previewChain.then(async () => {
            if (!document.body.contains(el) || previewImgCache.has(n)) return;
            try {
              const urls = await viewerCtl.getPrintImages({ from: n, to: n, targetPxW: 1300 });
              previewImgCache.set(n, urls[0]);
              const fit = el.querySelector('.clx-fit');
              if (fit && document.body.contains(el)) fit.innerHTML = `<img src="${urls[0]}" alt="" />`;
            } catch (e) {
              const fit = el.querySelector('.clx-fit');
              if (fit) fit.innerHTML = '<span class="clx-prev-loading">تعذر عرض الصفحة.</span>';
            }
          });
        };
        if ('IntersectionObserver' in window) {
          previewIo = new IntersectionObserver((entries) => {
            entries.forEach((en) => {
              if (!en.isIntersecting) return;
              previewIo.unobserve(en.target);
              loadSheet(en.target);
            });
          }, { rootMargin: '600px 0px' });
          host.querySelectorAll('.clx-prev-sheet').forEach((el) => { if (!el.querySelector('img')) previewIo.observe(el); });
        } else {
          host.querySelectorAll('.clx-prev-sheet').forEach((el) => { if (!el.querySelector('img')) loadSheet(el); });
        }
      }

      const syncPreviewLayout = () => {
        const paper = String(paperSel.value || 'A4').toLowerCase();
        const orient = orientSel.value;
        const margin = marginSel.value;
        const scale = Number(scaleSel.value || 1);
        sheetEl.className = pagePrev
          ? `clx-print-paper orient-${orient} margin-${margin}${hasViewer ? ' has-viewer' : ''} pageprev`
          : `clx-print-paper paper-${paper} orient-${orient} margin-${margin}${hasViewer ? ' has-viewer' : ''}`;
        sheetEl.style.transform = '';
        sheetEl.style.zoom = (!pagePrev && scale !== 1) ? String(scale) : '';
        if (dimBadgeEl) {
          const orientAr = orient === 'landscape' ? 'عرضي' : 'طولي';
          dimBadgeEl.textContent = `${paperSel.value} · ${orientAr} · ${Math.round(scale * 100)}%`;
        }
        if (pagePrev) renderSheetPreview();
      };
      paperSel.onchange = syncPreviewLayout;
      orientSel.onchange = syncPreviewLayout;
      marginSel.onchange = syncPreviewLayout;
      scaleSel.onchange = syncPreviewLayout;
      syncPreviewLayout();

      const propsBtn = document.getElementById('pp-printer-props-btn');
      if (propsBtn) {
        propsBtn.onclick = async () => {
          const printer = printerSel ? printerSel.value : '';
          const res = await callBackend('open_printer_properties', {
            printer,
            duplex: duplexSel.value,
            orientation: orientSel.value,
            paper_size: paperSel.value.toLowerCase(),
          });
          if (res && res.ok && res.accepted) {
            if (res.duplex && duplexSel) duplexSel.value = res.duplex;
            if (res.orientation && orientSel) orientSel.value = res.orientation;
            if (res.paper_size && paperSel) {
              const pMap = { a4: 'A4', a5: 'A5', letter: 'Letter' };
              const mapped = pMap[String(res.paper_size).toLowerCase()];
              if (mapped) paperSel.value = mapped;
            }
            syncPreviewLayout();
            showToast('تم تحديث إعدادات الطابعة بنجاح.');
          } else if (res && !res.ok) {
            document.getElementById('pp-msg').textContent = res.error || 'تعذر فتح خصائص الطابعة.';
          }
        };
      }

      const rangeBoxEl = document.getElementById('pp-range-box');
      const rangeStatusEl = document.getElementById('pp-range-status');
      const fromInp = document.getElementById('pp-from');
      const toInp = document.getElementById('pp-to');
      const isCustomRange = () => Boolean(viewerCtl && viewerCtl.supportsRange && document.getElementById('pp-range-custom').checked);

      // Returns { from, to } (1-based, inclusive) or throws an Error with an Arabic message.
      const readPrintRange = () => {
        const total = viewerCtl ? viewerCtl.pageCount : 1;
        if (!isCustomRange()) return { from: 1, to: total };
        const from = Math.floor(Number(normalizeDigits(String(fromInp.value || '')).trim()));
        const to = Math.floor(Number(normalizeDigits(String(toInp.value || '')).trim()));
        if (!Number.isFinite(from) || !Number.isFinite(to) || from < 1 || to < 1) {
          throw new Error('أدخل أرقام صفحات صحيحة (من 1).');
        }
        if (from > to) throw new Error('رقم صفحة البداية يجب ألا يكون أكبر من صفحة النهاية.');
        if (to > total) throw new Error(`عدد صفحات المستند ${total} فقط.`);
        return { from, to };
      };

      function syncRangeStatus() {
        if (!viewerCtl || !viewerCtl.supportsRange) return;
        const msgEl = document.getElementById('pp-msg');
        let from = 1;
        let to = viewerCtl.pageCount;
        let errTxt = '';
        if (isCustomRange()) {
          try {
            const r = readPrintRange();
            from = r.from;
            to = r.to;
          } catch (e) {
            errTxt = (e && e.message) || 'نطاق غير صالح.';
          }
        }
        if (rangeStatusEl) {
          if (isCustomRange() && !errTxt) {
            const count = to - from + 1;
            rangeStatusEl.classList.remove('hidden');
            rangeStatusEl.textContent = `سيتم طباعة ${count} ${count === 1 ? 'صفحة' : 'صفحات'} (من ${from} إلى ${to})`;
          } else {
            rangeStatusEl.classList.add('hidden');
            rangeStatusEl.textContent = '';
          }
        }
        if (msgEl && (errTxt || msgEl.textContent.includes('صفح') || msgEl.textContent.includes('نطاق'))) {
          msgEl.textContent = errTxt;
        }
      }

      const schedulePreviewRender = () => {
        syncRangeStatus();
        if (!pagePrev) return;
        clearTimeout(previewRenderTimer);
        previewRenderTimer = setTimeout(renderSheetPreview, 120);
      };

      document.querySelectorAll('input[name="pp-range"]').forEach((r) => {
        r.onchange = () => {
          const custom = document.getElementById('pp-range-custom').checked;
          rangeBoxEl.classList.toggle('hidden', !custom);
          schedulePreviewRender();
        };
      });
      if (fromInp) fromInp.oninput = schedulePreviewRender;
      if (toInp) toInp.oninput = schedulePreviewRender;

      // PDF pages and images are laid out as exact full-page boxes (paper size, orientation,
      // margins and scale from the panel). The print engine adds no margins of its own in this
      // mode, so nothing can spill over and create blank pages.
      const isPageBasedPrint = () => Boolean(hasViewer && viewerCtl && viewerCtl.pageBased);

      const buildFullPageHtml = (urls) => {
        const g = pageGeometry();
        const pageH = (g.ph - 1.5).toFixed(1); // small slack so rounding never creates an extra page
        const stampHtml = `<div class="clx-fullpage-stamp">${escapeHtml(formatPrintStampText(new Date()))}</div>`;
        return urls.map((u, i) => `<div class="clx-fullpage" style="width:${g.pw}mm;height:${pageH}mm;padding:${g.m[0]}mm ${g.m[1]}mm ${g.m[2]}mm ${g.m[3]}mm;${i === urls.length - 1 ? 'break-after:auto;page-break-after:auto;' : ''}"><div class="clx-fit" style="${fitCss(g)}"><img src="${u}" alt="" /></div>${stampHtml}</div>`).join('');
      };

      const buildPrintableHtml = async () => {
        if (htmlBuilder || !hasViewer) return printableInnerHtml;
        await viewerReady;
        if (!viewerCtl) throw new Error('المستند غير جاهز للطباعة.');
        const { from, to } = readPrintRange();
        const msgEl = document.getElementById('pp-msg');
        if (viewerCtl.pageBased) {
          const box = printContentBoxMm(paperSel.value, orientSel.value, marginSel.value);
          const scale = Number(scaleSel.value || 1);
          const targetPxW = Math.round(Math.min(2400, Math.max(1000, (box.w * scale / 25.4) * 200)));
          const urls = await viewerCtl.getPrintImages({
            from,
            to,
            targetPxW,
            onProgress: (done, all) => { if (msgEl && all > 3) msgEl.textContent = `جارٍ تجهيز الصفحات ${done}/${all}...`; },
          });
          if (msgEl) msgEl.textContent = '';
          return buildFullPageHtml(urls);
        }
        const body = await viewerCtl.getPrintHtml({ from, to });
        const nm = (previewRes && previewRes.filename) || 'مستند';
        return `<div class="clx-pdf-header"><strong>${escapeHtml(nm)}</strong><span dir="ltr" style="font-size:11px;color:#475569;">${escapeHtml(new Date().toISOString().slice(0, 10))}</span></div>${body}`;
      };

      const prepareExportSheet = async () => {
        const scale = Number(scaleSel.value || 1);
        const fullPage = isPageBasedPrint();
        const innerHtml = await buildPrintableHtml();
        applyDynamicPrintPageStyle({
          paperSize: paperSel.value,
          orientation: orientSel.value,
          margin: marginSel.value,
          zeroMargin: fullPage,
        });
        const exportSheet = document.getElementById('clx-pdf-export-sheet');
        exportSheet.classList.toggle('clx-fullpage-mode', fullPage);
        exportSheet.classList.toggle('has-fallback-stamp', !fullPage && !supportsPageMarginBoxes());
        exportSheet.innerHTML = `
          <div style="${(!fullPage && scale !== 1) ? `zoom:${scale};` : ''}">${innerHtml}</div>
          ${fullPage ? '' : buildPrintFooterStampHtml()}`;
        return exportSheet;
      };

      const runWindowPrintWithCleanup = (exportSheet) => {
        closeModal();
        const cleanup = () => {
          if (exportSheet) exportSheet.innerHTML = '';
        };
        window.addEventListener('afterprint', cleanup, { once: true });
        window.setTimeout(() => {
          window.print();
          window.setTimeout(cleanup, 1200);
        }, 80);
      };

      const printBtn = document.getElementById('pp-print-btn');
      if (printBtn) {
        printBtn.onclick = async () => {
          let exportSheet;
          try {
            printBtn.disabled = true;
            exportSheet = await prepareExportSheet();
          } catch (e) {
            document.getElementById('pp-msg').textContent = (e && e.message) || 'تعذر تجهيز الطباعة.';
            printBtn.disabled = false;
            return;
          }
          printBtn.disabled = false;
          if (window.chrome && window.chrome.webview) {
            printBtn.disabled = true;
            const res = await callBackend('print_webview_direct', {
              printer: printerSel ? printerSel.value : '',
              duplex: duplexSel.value,
              orientation: orientSel.value,
              paper_size: paperSel.value.toLowerCase(),
              margin: marginSel.value,
              scale: Number(scaleSel.value || 1),
              zero_margin: isPageBasedPrint(),
            });
            printBtn.disabled = false;
            if (res && res.ok) {
              exportSheet.innerHTML = '';
              closeModal();
              showToast('تم إرسال الطباعة إلى الطابعة.');
              return;
            }
            if (res && !res.fallback_window_print) {
              exportSheet.innerHTML = '';
              document.getElementById('pp-msg').textContent = res.error || 'تعذرت الطباعة.';
              return;
            }
          }
          runWindowPrintWithCleanup(exportSheet);
        };
      }

      const sysPrintBtn = document.getElementById('pp-sys-print-btn');
      if (sysPrintBtn) {
        sysPrintBtn.onclick = async () => {
          let exportSheet;
          try {
            sysPrintBtn.disabled = true;
            exportSheet = await prepareExportSheet();
          } catch (e) {
            document.getElementById('pp-msg').textContent = (e && e.message) || 'تعذر تجهيز الطباعة.';
            sysPrintBtn.disabled = false;
            return;
          }
          sysPrintBtn.disabled = false;
          const clearExportSheet = () => {
            if (!exportSheet) return;
            exportSheet.innerHTML = '';
            exportSheet.classList.remove('has-fallback-stamp');
          };
          // Keep the print preview modal open behind the native print dialog
          // (#modal-root is hidden via @media print), so cancelling or closing
          // the system dialog returns straight to the same print preview.
          if (window.chrome && window.chrome.webview) {
            const res = await callBackend('open_system_print_ui', {});
            if (res && res.ok) {
              window.addEventListener('afterprint', clearExportSheet, { once: true });
              return;
            }
          }
          window.addEventListener('afterprint', clearExportSheet, { once: true });
          window.setTimeout(() => {
            window.print();
          }, 80);
        };
      }

      const pdfBtn = document.getElementById('pp-pdf-btn');
      if (pdfBtn) {
        pdfBtn.onclick = async () => {
          let exportSheet;
          try {
            exportSheet = await prepareExportSheet();
          } catch (e) {
            document.getElementById('pp-msg').textContent = (e && e.message) || 'تعذر تجهيز الملف.';
            return;
          }
          if (window.chrome && window.chrome.webview) {
            const baseName = String((previewRes && previewRes.filename) || '').replace(/\.[^.]+$/, '');
            const res = await callBackend('export_clients_pdf', {
              paper_size: paperSel.value.toLowerCase(),
              orientation: orientSel.value,
              margin: marginSel.value,
              scale: Number(scaleSel.value || 1),
              zero_margin: isPageBasedPrint(),
              filename: baseName ? `${baseName}.pdf` : '',
            });
            exportSheet.innerHTML = '';
            if (!res.cancelled) {
              if (res.ok) closeModal();
              showToast(res.ok ? 'تم حفظ ملف PDF بنجاح.' : (res.error || 'تعذر حفظ PDF.'));
            }
          } else {
            runWindowPrintWithCleanup(exportSheet);
          }
        };
      }

      const directBtn = document.getElementById('pp-direct-print-btn');
      if (directBtn) {
        directBtn.onclick = async () => {
          if (isCustomRange() && printBtn) { printBtn.click(); return; }
          directBtn.disabled = true;
          const printer = printerSel ? printerSel.value : '';
          const res = await callBackend('print_document', {
            doc_id: docId,
            printer,
            duplex: duplexSel.value,
            orientation: orientSel.value,
            paper_size: paperSel.value.toLowerCase(),
          });
          directBtn.disabled = false;
          if (res && res.ok) {
            closeModal();
            showToast('تم إرسال المستند إلى الطابعة مع تذييل المستخدم والتاريخ.');
          } else {
            document.getElementById('pp-msg').textContent = (res && res.error) || 'تعذرت الطباعة.';
          }
        };
      }

      const openExtBtn = document.getElementById('pp-open-ext-btn');
      if (openExtBtn) {
        openExtBtn.onclick = () => {
          closeModal();
          void openDocumentExternal(docId);
        };
      }
    }, 'clx-modal-xl');
  }

  async function openPrintDialog(docId) {
    await openPrintPreviewModal({ title: 'عرض وتنسيق المستند قبل الطباعة', docId });
  }

  function formatSystemNowLabel() {
    const d = new Date();
    const p = (n) => String(n).padStart(2, '0');
    return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`;
  }

  function setupMainSubFolderSelectors(mainSelId, subWrapId, subSelId, allFolders, initialFolderId, clientFiles = []) {
    const mainSel = document.getElementById(mainSelId);
    const subWrap = document.getElementById(subWrapId);
    const subSel = document.getElementById(subSelId);
    const roots = allFolders.filter((f) => !f.parent_id);
    const fileLabelMap = new Map();
    if (Array.isArray(clientFiles) && clientFiles.length > 1) {
      const primFile = clientFiles.find((x) => Number(x.is_primary) === 1) || clientFiles[0];
      clientFiles.forEach((f) => {
        const isPrim = Number(f.is_primary) === 1 || (primFile && Number(f.id) === Number(primFile.id));
        const code = `${f.file_number || ''}${f.file_sub ? '/' + f.file_sub : ''}`;
        fileLabelMap.set(Number(f.id), isPrim ? `ملف رئيسي ${code}` : `ملف فرعي ${code}`);
      });
    }

    let initMainId = roots[0] ? Number(roots[0].id) : 0;
    let initSubId = 0;
    if (initialFolderId > 0) {
      const target = allFolders.find((f) => Number(f.id) === Number(initialFolderId));
      if (target) {
        if (target.parent_id) {
          let cur = target;
          let top = target;
          for (let g = 0; cur && cur.parent_id && g < 12; g += 1) {
            const parent = allFolders.find((f) => Number(f.id) === Number(cur.parent_id));
            if (!parent) break;
            top = parent;
            cur = parent;
          }
          initMainId = Number(top.id);
          initSubId = Number(target.id);
        } else {
          initMainId = Number(target.id);
        }
      }
    }

    mainSel.innerHTML = roots.length === 0
      ? '<option value="">لا توجد مجلدات رئيسية</option>'
      : roots.map((r) => {
          const rfid = Number(r.file_id || 0);
          const prefix = fileLabelMap.size > 0
            ? (fileLabelMap.get(rfid) || [...fileLabelMap.values()][0])
            : '';
          const txt = prefix ? `[${prefix}] ${r.folder_name}` : r.folder_name;
          return `<option value="${r.id}" ${Number(r.id) === initMainId ? 'selected' : ''}>${escapeHtml(txt)}</option>`;
        }).join('');

    const collectSubtree = (rootId) => {
      const list = [];
      const walk = (pid, prefix) => {
        allFolders
          .filter((f) => Number(f.parent_id) === Number(pid))
          .forEach((child) => {
            const label = prefix ? `${prefix} › ${child.folder_name}` : child.folder_name;
            list.push({ id: child.id, label });
            walk(child.id, label);
          });
      };
      walk(rootId, '');
      return list;
    };

    const syncSubs = (keepSubId) => {
      const mid = Number(mainSel.value || 0);
      const subs = mid > 0 ? collectSubtree(mid) : [];
      if (subs.length === 0) {
        subWrap.classList.add('hidden');
        subSel.innerHTML = '';
        return;
      }
      subWrap.classList.remove('hidden');
      subSel.innerHTML =
        '<option value="">-- اختر الملف الفرعي --</option>' +
        subs.map((s) => `<option value="${s.id}" ${Number(s.id) === Number(keepSubId) ? 'selected' : ''}>${escapeHtml(s.label)}</option>`).join('');
    };

    mainSel.onchange = () => syncSubs(0);
    syncSubs(initSubId);

    return () => {
      const mid = Number(mainSel.value || 0);
      const subs = mid > 0 ? collectSubtree(mid) : [];
      if (!mid) return { ok: false, error: 'اختر الملف الرئيسي أولًا.' };
      if (subs.length > 0) {
        const sid = Number(subSel.value || 0);
        if (!sid) return { ok: false, error: 'اختر الملف الفرعي داخل الملف الرئيسي أولًا.' };
        return { ok: true, folderId: sid };
      }
      return { ok: true, folderId: mid };
    };
  }

  function openUploadDocumentModal(client, allFolders, defaultFolderId, onDone) {
    const todayIso = new Date().toISOString().slice(0, 10);
    openModal('رفع مستند جديد', `
      <div class="clx-form-grid">
        <div class="clx-field clx-col-span-2">
          <label for="doc-up-title">اسم المستند</label>
          <input id="doc-up-title" class="clx-input" placeholder="مثال: إقرار ضريبي 2026 أو عقد إيجار..." />
        </div>
        <div class="clx-field">
          <label for="doc-up-date">تاريخ المستند</label>
          <input id="doc-up-date" class="clx-input" type="date" dir="ltr" value="${todayIso}" />
        </div>
        <div class="clx-field">
          <label for="doc-up-sysdate">تاريخ الرفع (تلقائي من النظام)</label>
          <input id="doc-up-sysdate" class="clx-input" dir="ltr" value="${escapeHtml(formatSystemNowLabel())}" readonly disabled />
        </div>
        <div class="clx-field clx-col-span-2">
          <label for="doc-up-main-folder">الملف الرئيسي</label>
          <select id="doc-up-main-folder" class="clx-select"></select>
        </div>
        <div class="clx-field clx-col-span-2 hidden" id="doc-up-sub-wrap">
          <label for="doc-up-sub-folder">الملف الفرعي</label>
          <select id="doc-up-sub-folder" class="clx-select"></select>
        </div>
      </div>
      <div id="doc-up-err" class="clx-error-banner hidden" style="margin-top:10px;"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="doc-up-pick-btn">اختيار الملف ورفع المستند</button>
      </div>
    `, () => {
      const resolveFolder = setupMainSubFolderSelectors('doc-up-main-folder', 'doc-up-sub-wrap', 'doc-up-sub-folder', allFolders, defaultFolderId, client.files || []);
      const upPickBtn = document.getElementById('doc-up-pick-btn');
      upPickBtn.onclick = async () => {
        const err = document.getElementById('doc-up-err');
        err.classList.add('hidden');
        const docTitle = document.getElementById('doc-up-title').value.trim();
        const docDate = document.getElementById('doc-up-date').value.trim();
        if (!docTitle) {
          err.textContent = 'أدخل اسم المستند أولًا.';
          err.classList.remove('hidden');
          return;
        }
        if (!docDate) {
          err.textContent = 'اختر تاريخ المستند أولًا.';
          err.classList.remove('hidden');
          return;
        }
        const fPick = resolveFolder();
        if (!fPick.ok) {
          err.textContent = fPick.error;
          err.classList.remove('hidden');
          return;
        }
        const docYear = docDate.slice(0, 4);
        upPickBtn.disabled = true;
        const origLabel = upPickBtn.textContent;
        upPickBtn.textContent = 'جاري الرفع والحفظ...';
        try {
          const r = await callBackend('pick_and_add_documents', {
            client_id: client.id,
            folder_id: fPick.folderId,
            doc_title: docTitle,
            doc_date: docDate,
            doc_year: docYear,
          });
          if (!r.cancelled) {
            if (r.ok) {
              closeModal();
              showToast(`تمت إضافة ${r.added} مستند بنجاح.`);
              if (onDone) onDone();
            } else {
              err.textContent = r.error || 'تعذر رفع المستند.';
              err.classList.remove('hidden');
            }
          }
        } finally {
          if (document.body.contains(upPickBtn)) {
            upPickBtn.disabled = false;
            upPickBtn.textContent = origLabel;
          }
        }
      };
    });
  }

  function openEditDocumentModal(client, doc, allFolders, onDone) {
    const initialDate = (doc.doc_date && doc.doc_date.trim()) ? doc.doc_date.trim() : ((doc.doc_year || '2026') + '-01-01');
    openModal('تعديل بيانات المستند', `
      <div class="clx-form-grid">
        <div class="clx-field clx-col-span-2">
          <label for="doc-ed-title">اسم المستند</label>
          <input id="doc-ed-title" class="clx-input" value="${escapeHtml(doc.doc_title || '')}" />
        </div>
        <div class="clx-field">
          <label for="doc-ed-date">تاريخ المستند</label>
          <input id="doc-ed-date" class="clx-input" type="date" dir="ltr" value="${escapeHtml(initialDate)}" />
        </div>
        <div class="clx-field">
          <label for="doc-ed-sysdate">تاريخ الرفع (تلقائي)</label>
          <input id="doc-ed-sysdate" class="clx-input" dir="ltr" value="${escapeHtml(doc.uploaded_at || '')}" readonly disabled />
        </div>
        <div class="clx-field clx-col-span-2">
          <label for="doc-ed-main-folder">الملف الرئيسي</label>
          <select id="doc-ed-main-folder" class="clx-select"></select>
        </div>
        <div class="clx-field clx-col-span-2 hidden" id="doc-ed-sub-wrap">
          <label for="doc-ed-sub-folder">الملف الفرعي</label>
          <select id="doc-ed-sub-folder" class="clx-select"></select>
        </div>
      </div>
      <div id="doc-ed-err" class="clx-error-banner hidden" style="margin-top:10px;"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="doc-ed-save-btn">حفظ التعديلات</button>
      </div>
    `, () => {
      const resolveFolder = setupMainSubFolderSelectors('doc-ed-main-folder', 'doc-ed-sub-wrap', 'doc-ed-sub-folder', allFolders, Number(doc.folder_id || 0), client.files || []);
      document.getElementById('doc-ed-save-btn').onclick = async () => {
        const err = document.getElementById('doc-ed-err');
        err.classList.add('hidden');
        const docTitle = document.getElementById('doc-ed-title').value.trim();
        const docDate = document.getElementById('doc-ed-date').value.trim();
        if (!docTitle) {
          err.textContent = 'أدخل اسم المستند أولًا.';
          err.classList.remove('hidden');
          return;
        }
        if (!docDate) {
          err.textContent = 'اختر تاريخ المستند أولًا.';
          err.classList.remove('hidden');
          return;
        }
        const fPick = resolveFolder();
        if (!fPick.ok) {
          err.textContent = fPick.error;
          err.classList.remove('hidden');
          return;
        }
        const res = await callBackend('update_document', {
          doc_id: doc.id,
          doc_title: docTitle,
          doc_date: docDate,
          doc_year: docDate.slice(0, 4),
          folder_id: fPick.folderId,
        });
        if (res && res.ok) {
          closeModal();
          showToast('تم حفظ تعديلات المستند.');
          if (onDone) onDone();
        } else {
          err.textContent = (res && res.error) || 'تعذر حفظ التعديلات.';
          err.classList.remove('hidden');
        }
      };
    });
  }

  async function openUserModal(existing = null) {
    const [activeRes, archRes] = await Promise.all([
      callBackend('list_clients', { archived: false }),
      callBackend('list_clients', { archived: true }),
    ]);
    const clientMap = new Map();
    [...(activeRes.clients || []), ...(archRes.clients || [])].forEach((c) => {
      clientMap.set(Number(c.id), c);
    });
    const clients = Array.from(clientMap.values());
    const u = existing || {};
    const assignedIds = new Set((u.allowed_client_ids || []).map((x) => Number(x)));
    const assignedFileIds = new Set((u.allowed_file_ids || []).map((x) => Number(x)));
    const isEdit = Boolean(existing);

    openModal(isEdit ? `تعديل المستخدم: ${u.username}` : 'إضافة مستخدم جديد', `
      <div class="clx-form-grid">
        <div class="clx-field">
          <label for="um-name">اسم المستخدم</label>
          <input id="um-name" class="clx-input" dir="ltr" autocomplete="off" value="${escapeHtml(u.username || '')}" ${isEdit ? 'disabled' : ''} />
        </div>
        <div class="clx-field">
          <label for="um-pass">كلمة المرور ${isEdit ? '(اختياري للتغيير)' : ''}</label>
          <input id="um-pass" class="clx-input" dir="ltr" type="password" autocomplete="new-password" placeholder="${isEdit ? 'اتركها فارغة للإبقاء على الحالية' : ''}" />
        </div>
        <div class="clx-field">
          <label for="um-role">الدور</label>
          <select id="um-role" class="clx-select">
            <option value="user" ${(u.role || 'user') === 'user' ? 'selected' : ''}>مستخدم</option>
            <option value="manager" ${u.role === 'manager' ? 'selected' : ''}>مدير</option>
            <option value="admin" ${u.role === 'admin' ? 'selected' : ''}>مدير عام</option>
          </select>
        </div>
        <div class="clx-field"><label for="um-email">البريد الإلكتروني للمستخدم${isEdit ? '' : ' *'}</label>
          <input id="um-email" class="clx-input" dir="ltr" type="email" autocomplete="off" placeholder="name@example.com" value="${escapeHtml(u.email || '')}" />
        </div>
        <div class="clx-field" id="um-scope-wrap"><label for="um-scope">العملاء الظاهرون له</label>
          <select id="um-scope" class="clx-select">
            <option value="all" ${u.client_scope !== 'selected' ? 'selected' : ''}>جميع العملاء</option>
            <option value="selected" ${u.client_scope === 'selected' ? 'selected' : ''}>عملاء محددون فقط</option>
          </select>
        </div>
        <div class="clx-field clx-col-span-2" id="um-perms">
          <div class="clx-perm-section" style="margin-bottom:10px;">
            <label style="font-weight:700;">صلاحيات التشغيل الأساسية</label>
            <div style="display:flex;gap:16px;flex-wrap:wrap;margin-top:8px;">
              <label class="clx-check-label"><input type="checkbox" id="um-add" ${(!isEdit || Number(u.can_add) === 1 || u.can_add === true) ? 'checked' : ''} /> <span>إضافة</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-edit" ${(!isEdit || Number(u.can_edit) === 1 || u.can_edit === true) ? 'checked' : ''} /> <span>تعديل</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-del" ${(Number(u.can_delete) === 1 || u.can_delete === true) ? 'checked' : ''} /> <span>حذف</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-upload" ${(!isEdit || Number(u.can_upload) === 1 || u.can_upload === true) ? 'checked' : ''} /> <span>رفع مستندات</span></label>
            </div>
          </div>
          <div class="clx-perm-section">
            <label style="font-weight:700;">البيانات التي يمكن الاطلاع عليها</label>
            <div class="clx-perm-grid">
              <label class="clx-check-label"><input type="checkbox" id="um-view-phone" ${(!isEdit || u.can_view_phone === undefined || Number(u.can_view_phone) === 1 || u.can_view_phone === true) ? 'checked' : ''} /> <span>رقم التليفون</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-nat" ${(!isEdit || u.can_view_national_id === undefined || Number(u.can_view_national_id) === 1 || u.can_view_national_id === true) ? 'checked' : ''} /> <span>الرقم القومي</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-tax" ${(!isEdit || u.can_view_tax_number === undefined || Number(u.can_view_tax_number) === 1 || u.can_view_tax_number === true) ? 'checked' : ''} /> <span>التسجيل الضريبي</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-comm" ${(!isEdit || u.can_view_commercial_register === undefined || Number(u.can_view_commercial_register) === 1 || u.can_view_commercial_register === true) ? 'checked' : ''} /> <span>السجل التجاري</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-addr" ${(!isEdit || u.can_view_address === undefined || Number(u.can_view_address) === 1 || u.can_view_address === true) ? 'checked' : ''} /> <span>العنوان</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-tax-office" ${(!isEdit || u.can_view_tax_office === undefined || Number(u.can_view_tax_office) === 1 || u.can_view_tax_office === true) ? 'checked' : ''} /> <span>المأمورية التابع لها</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-portals" ${(!isEdit || u.can_view_portals === undefined || Number(u.can_view_portals) === 1 || u.can_view_portals === true) ? 'checked' : ''} /> <span>المنظومة الإلكترونية</span></label>
              <label class="clx-check-label"><input type="checkbox" id="um-view-reports" ${(!isEdit || u.can_view_reports === undefined || Number(u.can_view_reports) === 1 || u.can_view_reports === true) ? 'checked' : ''} /> <span>تقارير العميل</span></label>
            </div>
          </div>
        </div>
        <div class="clx-field clx-col-span-2 hidden" id="um-clients-box">
          <div style="display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap;">
            <label>اختر العملاء المسموح بهم</label>
            <div style="display:flex;align-items:center;gap:8px;">
              <span id="um-selected-count" class="clx-badge clx-badge-cyan">0 محدد</span>
              <button type="button" class="clx-btn clx-btn-secondary" id="um-select-all-btn" style="padding:4px 10px;font-size:12px;">تحديد الكل</button>
            </div>
          </div>
          <div class="clx-um-search-row">
            <input id="um-client-name-q" class="clx-input" placeholder="بحث باسم العميل..." />
            <input id="um-client-file-q" class="clx-input" dir="ltr" placeholder="بحث برقم الملف..." />
          </div>
          <div class="clx-pick-list" id="um-client-list">
            ${clients.length === 0 ? '<div style="padding:10px;color:var(--clx-ink-muted);">لا يوجد عملاء بعد.</div>' : clients.map((c) => {
              const filesTokens = [
                c.file_number || '',
                c.file_sub || '',
                (c.file_number && c.file_sub) ? `${c.file_number}/${c.file_sub}` : '',
                ...(c.files || []).flatMap((f) => [
                  f.file_number || '',
                  f.file_sub || '',
                  (f.file_number && f.file_sub) ? `${f.file_number}/${f.file_sub}` : '',
                ]),
              ].filter(Boolean).join(' ');
              const cFiles = c.files || [];
              const singleFileId = cFiles.length === 1 ? Number(cFiles[0].id || 0) : 0;
              return `
              <label class="clx-pick-row"
                data-name="${escapeHtml(normalizeDigits(c.client_name || '').toLowerCase())}"
                data-files="${escapeHtml(normalizeDigits(filesTokens).toLowerCase())}">
                <input type="checkbox" class="um-client-chk" value="${c.id}" ${singleFileId > 0 ? `data-only-file-id="${singleFileId}"` : ''} ${assignedIds.has(Number(c.id)) ? 'checked' : ''} />
                <span>${escapeHtml(c.client_name)}${Number(c.archived) === 1 ? ' (محفوظ)' : ''}</span>
                <span dir="ltr" style="color:var(--clx-ink-muted);">${escapeHtml(c.file_number)}${c.file_sub ? '/' + escapeHtml(c.file_sub) : ''}${cFiles.length >= 2 ? ` · (${cFiles.length} ملفات)` : ''}</span>
              </label>${(() => {
                if (cFiles.length < 2) return '';
                const clientSelected = assignedIds.has(Number(c.id));
                const anySaved = cFiles.some((f) => assignedFileIds.has(Number(f.id)));
                return `<div class="um-files-box" data-client="${c.id}">
                  <span class="um-files-title">الملفات المصرّح بها فقط:${(clientSelected && !anySaved) ? ' <strong style="color:var(--clx-rose);font-size:11px;">(اختر ملفًا واحدًا على الأقل واحفظ)</strong>' : ''}</span>
                  ${cFiles.map((f) => {
                    const isChecked = clientSelected && assignedFileIds.has(Number(f.id));
                    return `<label class="um-file-opt"><input type="checkbox" class="um-file-chk" data-client="${c.id}" value="${f.id}" ${isChecked ? 'checked' : ''} /><span dir="ltr">${escapeHtml(f.file_number || '')}${f.file_sub ? '/' + escapeHtml(f.file_sub) : ''}</span><span>${Number(f.is_primary) === 1 ? '(رئيسي)' : '(فرعي)'}${f.label && f.label !== 'الملف الأساسي' ? ' ' + escapeHtml(f.label) : ''}</span></label>`;
                  }).join('')}
                </div>`;
              })()}`;
            }).join('')}
          </div>
        </div>
      </div>
      <div id="um-err" class="clx-error-banner hidden" style="margin-top:10px;"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="um-save-btn">${isEdit ? 'حفظ التعديلات' : 'إضافة المستخدم'}</button>
      </div>
    `, () => {
      const roleSel = document.getElementById('um-role');
      const scopeSel = document.getElementById('um-scope');
      const countBadge = document.getElementById('um-selected-count');
      const selAllBtn = document.getElementById('um-select-all-btn');
      const nameSearchInp = document.getElementById('um-client-name-q');
      const fileSearchInp = document.getElementById('um-client-file-q');

      const syncSelectAllBtnLabel = () => {
        if (!selAllBtn) return;
        const visibleChks = Array.from(document.querySelectorAll('#um-client-list .clx-pick-row:not(.hidden) .um-client-chk'));
        const allChecked = visibleChks.length > 0 && visibleChks.every((chk) => chk.checked);
        selAllBtn.textContent = allChecked ? 'إلغاء تحديد الكل' : 'تحديد الكل';
        selAllBtn.disabled = visibleChks.length === 0;
      };

      const updateCount = () => {
        countBadge.textContent = `${document.querySelectorAll('.um-client-chk:checked').length} محدد`;
        syncSelectAllBtnLabel();
      };
      const syncUi = () => {
        const role = roleSel.value;
        document.getElementById('um-perms').classList.toggle('hidden', role === 'admin');
        document.getElementById('um-scope-wrap').classList.toggle('hidden', role === 'admin');
        document.getElementById('um-clients-box').classList.toggle('hidden', role === 'admin' || scopeSel.value !== 'selected');
      };
      roleSel.onchange = syncUi;
      scopeSel.onchange = syncUi;

      document.querySelectorAll('.um-client-chk').forEach((c) => {
        c.onchange = () => {
          const cid = c.value;
          const box = document.querySelector(`#um-client-list .um-files-box[data-client="${cid}"]`);
          if (box) {
            box.querySelectorAll('.um-file-chk').forEach((fc) => { fc.checked = c.checked; });
          }
          updateCount();
        };
      });

      document.querySelectorAll('.um-file-chk').forEach((fc) => {
        fc.onchange = () => {
          const cid = fc.getAttribute('data-client');
          const box = document.querySelector(`#um-client-list .um-files-box[data-client="${cid}"]`);
          const cchk = document.querySelector(`.um-client-chk[value="${cid}"]`);
          if (box && cchk) {
            const anyOn = Array.from(box.querySelectorAll('.um-file-chk')).some((x) => x.checked);
            cchk.checked = anyOn;
          }
          updateCount();
        };
      });

      updateCount();
      syncUi();

      const applyPickFilter = () => {
        const qName = normalizeDigits(nameSearchInp.value).trim().toLowerCase();
        const qFile = normalizeDigits(fileSearchInp.value).trim().toLowerCase();
        document.querySelectorAll('#um-client-list .clx-pick-row').forEach((row) => {
          const okName = !qName || (row.getAttribute('data-name') || '').includes(qName);
          const okFile = !qFile || (row.getAttribute('data-files') || '').includes(qFile);
          const show = okName && okFile;
          row.classList.toggle('hidden', !show);
          const nxt = row.nextElementSibling;
          if (nxt && nxt.classList.contains('um-files-box')) {
            nxt.classList.toggle('hidden', !show);
          }
        });
        syncSelectAllBtnLabel();
      };
      nameSearchInp.oninput = applyPickFilter;
      fileSearchInp.oninput = applyPickFilter;

      selAllBtn.onclick = () => {
        const visibleRows = Array.from(document.querySelectorAll('#um-client-list .clx-pick-row:not(.hidden)'));
        const visibleChks = visibleRows.map((r) => r.querySelector('.um-client-chk')).filter(Boolean);
        const shouldCheck = !visibleChks.every((chk) => chk.checked);
        visibleChks.forEach((chk) => {
          chk.checked = shouldCheck;
          const box = document.querySelector(`#um-client-list .um-files-box[data-client="${chk.value}"]`);
          if (box) box.querySelectorAll('.um-file-chk').forEach((fc) => { fc.checked = shouldCheck; });
        });
        updateCount();
      };

      document.getElementById('um-save-btn').onclick = async () => {
        const err = document.getElementById('um-err');
        err.classList.add('hidden');
        const role = roleSel.value;
        const scope = role === 'admin' ? 'all' : scopeSel.value;
        const ids = Array.from(document.querySelectorAll('.um-client-chk:checked')).map((x) => Number(x.value));
        if (scope === 'selected' && ids.length === 0) {
          err.textContent = 'اختر عميلًا واحدًا على الأقل أو غيّر النطاق إلى جميع العملاء.';
          err.classList.remove('hidden');
          return;
        }
        // Strict mandatory file-level permissions: persist exact allowed file IDs for every selected client.
        const fileIds = [];
        let emptyFilesClient = '';
        document.querySelectorAll('.um-client-chk:checked').forEach((cchk) => {
          const cid = cchk.value;
          const box = document.querySelector(`#um-client-list .um-files-box[data-client="${cid}"]`);
          if (box) {
            const onF = Array.from(box.querySelectorAll('.um-file-chk:checked'));
            if (onF.length === 0) {
              const row = cchk.closest('.clx-pick-row');
              emptyFilesClient = emptyFilesClient || (row ? (row.querySelector('span') || {}).textContent : '') || 'عميل';
            } else {
              onF.forEach((x) => fileIds.push(Number(x.value)));
            }
          } else {
            const onlyFid = Number(cchk.getAttribute('data-only-file-id') || 0);
            if (onlyFid > 0) fileIds.push(onlyFid);
          }
        });
        if (scope === 'selected' && emptyFilesClient) {
          err.textContent = `اختر ملفًا واحدًا على الأقل للعميل «${emptyFilesClient}» أو ألغِ تحديد العميل.`;
          err.classList.remove('hidden');
          return;
        }
        const payload = {
          allowed_file_ids: fileIds,
          user_id: u.id,
          username: document.getElementById('um-name').value,
          password: document.getElementById('um-pass').value,
          email: document.getElementById('um-email').value.trim(),
          role,
          client_scope: scope,
          allowed_client_ids: ids,
          can_add: document.getElementById('um-add').checked,
          can_edit: document.getElementById('um-edit').checked,
          can_delete: document.getElementById('um-del').checked,
          can_upload: document.getElementById('um-upload').checked,
          can_view_phone: document.getElementById('um-view-phone').checked,
          can_view_national_id: document.getElementById('um-view-nat').checked,
          can_view_tax_number: document.getElementById('um-view-tax').checked,
          can_view_commercial_register: document.getElementById('um-view-comm').checked,
          can_view_address: document.getElementById('um-view-addr').checked,
          can_view_tax_office: document.getElementById('um-view-tax-office').checked,
          can_view_portals: document.getElementById('um-view-portals').checked,
          can_view_reports: document.getElementById('um-view-reports').checked,
        };
        const res = await callBackend(isEdit ? 'update_user' : 'add_user', payload);
        if (res && res.ok) {
          if (scope === 'selected' && Array.isArray(res.saved_file_ids)) {
            const want = [...new Set(fileIds.map(Number))].sort((a, b) => a - b);
            const got = [...new Set(res.saved_file_ids.map(Number))].sort((a, b) => a - b);
            if (want.length !== got.length || want.some((v, i) => v !== got[i])) {
              err.textContent = 'لم تتطابق صلاحيات الملفات المحفوظة في قاعدة البيانات مع اختيارك. أعد المحاولة.';
              err.classList.remove('hidden');
              return;
            }
          }
          closeModal();
          showToast(isEdit ? 'تم حفظ تعديلات المستخدم وصلاحيات الملفات.' : 'تمت إضافة المستخدم.');
          void renderWorkspace();
        } else {
          err.textContent = (res && res.error) || 'تعذر حفظ بيانات المستخدم.';
          err.classList.remove('hidden');
        }
      };
    });
  }

  async function openReminderModal(fixedClientId, onDone) {
    let clientsHtml = '';
    if (!fixedClientId) {
      const cr = await callBackend('list_clients', { archived: false });
      const list = cr.clients || [];
      clientsHtml = `<div class="clx-field clx-col-span-2"><label for="rm-client">العميل</label>
        <select id="rm-client" class="clx-select">
          ${list.map((c) => `<option value="${c.id}">${escapeHtml(c.client_name)} (${escapeHtml(c.file_number)})</option>`).join('')}
        </select></div>`;
    }
    openModal('إضافة تنبيه / موعد', `
      <div class="clx-form-grid">
        ${clientsHtml}
        <div class="clx-field clx-col-span-2"><label for="rm-title">عنوان التنبيه</label><input id="rm-title" class="clx-input" placeholder="مثال: تقديم إقرار القيمة المضافة" /></div>
        <div class="clx-field"><label for="rm-date">تاريخ الاستحقاق</label><input id="rm-date" class="clx-input" type="date" dir="ltr" /></div>
      </div>
      <div id="rm-err" class="clx-error-banner hidden" style="margin-top:10px;"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="rm-save-btn">حفظ التنبيه</button>
      </div>
    `, () => {
      document.getElementById('rm-save-btn').onclick = async () => {
        const sel = document.getElementById('rm-client');
        const clientId = fixedClientId || (sel ? Number(sel.value) : 0);
        const err = document.getElementById('rm-err');
        if (!clientId) {
          err.textContent = 'اختر العميل أولًا.';
          err.classList.remove('hidden');
          return;
        }
        const res = await callBackend('add_reminder', {
          client_id: clientId,
          title: document.getElementById('rm-title').value,
          due_date: document.getElementById('rm-date').value,
        });
        if (res && res.ok) {
          closeModal();
          showToast('تمت إضافة التنبيه.');
          if (onDone) onDone();
        } else {
          err.textContent = (res && res.error) || 'تعذرت إضافة التنبيه.';
          err.classList.remove('hidden');
        }
      };
    });
  }

  async function renderClientReminders(clientId) {
    const box = document.getElementById('client-reminders');
    if (!box) return;
    const r = await callBackend('list_reminders', { client_id: clientId });
    const rows = r.reminders || [];
    const today = new Date().toISOString().slice(0, 10);
    box.innerHTML = `
      <div class="clx-toolbar">
        <h3 style="margin:0;">التنبيهات والمواعيد</h3>
        <button type="button" class="clx-btn clx-btn-primary" id="client-add-rem-btn">+ تنبيه جديد</button>
      </div>
      <div class="clx-table-wrap">
        <table class="clx-table clx-table-grid">
          <thead><tr><th class="clx-cell-name">التنبيه</th><th>تاريخ الاستحقاق</th><th>الحالة</th><th>إجراءات</th></tr></thead>
          <tbody>
            ${rows.length === 0 ? '<tr><td colspan="4" style="text-align:center;padding:18px;color:var(--clx-ink-muted);">لا توجد تنبيهات لهذا العميل.</td></tr>' :
              rows.map((x) => {
                const done = Number(x.done) === 1;
                const late = !done && x.due_date && x.due_date < today;
                return `<tr>
                  <td class="clx-cell-name">${escapeHtml(x.title)}</td>
                  <td dir="ltr">${escapeHtml(x.due_date)}</td>
                  <td><span class="clx-badge ${done ? 'clx-badge-emerald' : (late ? 'clx-badge-rose' : 'clx-badge-amber')}">${done ? 'تم' : (late ? 'متأخر' : 'قيد الانتظار')}</span></td>
                  <td>
                    <button type="button" class="clx-btn clx-btn-secondary crem-toggle" data-id="${x.id}" data-done="${done ? 0 : 1}">${done ? 'إعادة فتح' : 'تم التنفيذ'}</button>
                    <button type="button" class="clx-btn clx-btn-danger crem-del" data-id="${x.id}">حذف</button>
                  </td>
                </tr>`;
              }).join('')}
          </tbody>
        </table>
      </div>`;
    document.getElementById('client-add-rem-btn').onclick = () => openReminderModal(clientId, () => renderClientReminders(clientId));
    box.querySelectorAll('.crem-toggle').forEach((b) => {
      b.onclick = async () => {
        await callBackend('toggle_reminder', { reminder_id: Number(b.getAttribute('data-id')), done: b.getAttribute('data-done') === '1' });
        void renderClientReminders(clientId);
      };
    });
    box.querySelectorAll('.crem-del').forEach((b) => {
      b.onclick = async () => {
        await callBackend('delete_reminder', { reminder_id: Number(b.getAttribute('data-id')) });
        void renderClientReminders(clientId);
      };
    });
  }

  function getClientExtraSubfiles(c) {
    const files = c.files || [];
    return files.filter((f) => {
      if (Number(f.is_primary) !== 0 || Number(f.is_hidden) !== 0) return false;
      if (c.has_restricted_files && files.length === 1 &&
          String(f.file_number || '') === String(c.file_number || '') &&
          String(f.file_sub || '') === String(c.file_sub || '')) {
        return false;
      }
      return true;
    });
  }

  function formatClientSubfilesCell(c) {
    const mainSub = String(c.file_sub || '').trim();
    const extras = getClientExtraSubfiles(c);
    if (!mainSub && extras.length === 0) return '';
    const parts = [];
    if (mainSub) parts.push(`<span dir="ltr">${escapeHtml(mainSub)}</span>`);
    extras.forEach((f) => {
      const code = `${f.file_number || ''}${f.file_sub ? '/' + f.file_sub : ''}`;
      parts.push(`<span class="clx-subfile-tag" dir="ltr" title="ملف فرعي: ${escapeHtml(f.label || 'ملف فرعي')}">فرعي: ${escapeHtml(code)}</span>`);
    });
    return `<div class="clx-subfile-list">${parts.join('')}</div>`;
  }

  function getClientSortValue(c, key) {
    if (!key) return '';
    if (key.startsWith('cf:')) {
      const fk = key.slice(3);
      return normalizeDigits((c.custom_fields && c.custom_fields[fk]) || '').trim();
    }
    if (key === 'file_sub') {
      const mainSub = normalizeDigits(c.file_sub || '').trim();
      if (mainSub) return mainSub;
      const extras = getClientExtraSubfiles(c);
      return extras.length ? normalizeDigits(extras.map((f) => f.file_sub || f.file_number).join(' ')).trim() : '';
    }
    if (key === 'legal_entity') {
      return formatLegalEntityLabel(c.legal_entity || '');
    }
    return normalizeDigits(c[key] || '').trim();
  }

  function cmpSortValues(va, vb, factor) {
    if (!va && !vb) return 0;
    if (!va) return 1;
    if (!vb) return -1;
    if (/^\d+$/.test(va) && /^\d+$/.test(vb)) {
      const na = Number(va);
      const nb = Number(vb);
      if (na !== nb) return (na - nb) * factor;
    }
    const cmp = CLIENT_COLLATOR.compare(va, vb);
    return cmp !== 0 ? cmp * factor : 0;
  }

  function compareClientsByKey(a, b, key, dir) {
    const factor = dir === 'desc' ? -1 : 1;
    if (key === 'file_combined') {
      const c1 = cmpSortValues(getClientSortValue(a, 'file_number'), getClientSortValue(b, 'file_number'), factor);
      if (c1 !== 0) return c1;
      return cmpSortValues(getClientSortValue(a, 'file_sub'), getClientSortValue(b, 'file_sub'), factor);
    }
    return cmpSortValues(getClientSortValue(a, key), getClientSortValue(b, key), factor);
  }

  function sortClientsList(rows, sortState, secondarySortState = null) {
    if (!sortState || !sortState.key) return rows;
    const { key, dir } = sortState;
    const secKey = secondarySortState && secondarySortState.key ? secondarySortState.key : null;
    const secDir = secondarySortState && secondarySortState.dir ? secondarySortState.dir : 'asc';
    return [...rows].sort((a, b) => {
      const primaryCmp = compareClientsByKey(a, b, key, dir);
      if (primaryCmp !== 0) return primaryCmp;
      if (secKey && secKey !== key) {
        const secCmp = compareClientsByKey(a, b, secKey, secDir);
        if (secCmp !== 0) return secCmp;
      }
      if (key === 'file_sub' && !secKey) {
        const c2 = compareClientsByKey(a, b, 'file_number', dir);
        if (c2 !== 0) return c2;
      }
      return Number(a.id || 0) - Number(b.id || 0);
    });
  }

  function getFilteredClients() {
    const fn = normalizeDigits(state.searchFilters.name).trim().toLowerCase();
    const ft = normalizeDigits(state.searchFilters.tax).trim().toLowerCase();
    const fa = normalizeDigits(state.searchFilters.activity).trim().toLowerCase();
    const ff = normalizeDigits(state.searchFilters.fileMain).trim().toLowerCase();

    const matched = state.clients.filter((c) => {
      if (fn && !normalizeDigits(c.client_name).toLowerCase().includes(fn)) return false;
      if (ft && canViewField('tax_number') && !normalizeDigits(c.tax_number).toLowerCase().includes(ft)) return false;
      if (fa && !normalizeDigits(c.activity).toLowerCase().includes(fa)) return false;
      if (ff) {
        const mainMatch = normalizeDigits(c.file_number).toLowerCase().includes(ff);
        const subMatch = (c.files || []).some((f) => normalizeDigits(f.file_number).toLowerCase().includes(ff));
        if (!mainMatch && !subMatch) return false;
      }
      return true;
    });
    return sortClientsList(matched, state.sort, state.secondarySort);
  }

  function visibleClientColumns() {
    const cols = BUILTIN_COLUMNS.filter((c) => !isColHidden(c.key) && canViewField(c.key));
    const customCols = state.customColumns
      .filter((f) => !isColHidden(f.field_key))
      .map((f) => ({ key: f.field_key, label: f.label, custom: true }));
    return { builtin: cols, custom: customCols };
  }

  function syncSelectedClientEditBtn() {
    const btn = document.getElementById('edit-selected-client-btn');
    if (!btn) return;
    const hasSel = Number(state.selectedClientId || 0) > 0 && state.clients.some((c) => Number(c.id) === Number(state.selectedClientId));
    btn.classList.toggle('hidden', !hasSel);
  }

  function renderClientTableBodyOnly() {
    const tbody = document.getElementById('clients-tbody');
    const subEl = document.getElementById('clients-subtotal-val');
    const totEl = document.getElementById('clients-total-val');
    const pagerEl = document.getElementById('clients-table-pager');
    if (!tbody) return;

    const filtered = getFilteredClients();
    if (subEl) subEl.textContent = String(filtered.length);
    if (totEl) totEl.textContent = String(state.clients.length);

    const limit = Math.max(CLIENT_PAGE_STEP, Number(state.clientsVisibleLimit || CLIENT_PAGE_STEP));
    const visibleRows = filtered.slice(0, limit);

    const showFile = !isColHidden('file');
    const showTax = !isColHidden('tax_number') && canViewField('tax_number');
    const showComm = !isColHidden('commercial_register') && canViewField('commercial_register');
    const showNat = !isColHidden('national_id') && canViewField('national_id');
    const showOffice = !isColHidden('tax_office') && canViewField('tax_office');
    const showLegal = !isColHidden('legal_entity');
    const showAct = !isColHidden('activity');
    const showPhone = !isColHidden('phone') && canViewField('phone');
    const showAddr = !isColHidden('address') && canViewField('address');
    const showContact = !isColHidden('contact_person');
    const visibleCustom = state.customColumns.filter((f) => !isColHidden(f.field_key));

    const totalColCount =
      3 + // م + اسم العميل + إجراءات
      (showFile ? 2 : 0) +
      (showTax ? 1 : 0) +
      (showComm ? 1 : 0) +
      (showNat ? 1 : 0) +
      (showOffice ? 1 : 0) +
      (showLegal ? 1 : 0) +
      (showAct ? 1 : 0) +
      (showPhone ? 1 : 0) +
      (showAddr ? 1 : 0) +
      (showContact ? 1 : 0) +
      visibleCustom.length;

    const isAdmin = state.user?.role === 'admin';
    tbody.innerHTML = visibleRows.length === 0
      ? `<tr><td colspan="${totalColCount}" style="text-align:center;padding:24px;color:var(--clx-ink-muted);">لا توجد سجلات مطابقة.</td></tr>`
      : visibleRows.map((c, i) => `
          <tr class="clx-client-row ${Number(state.selectedClientId) === Number(c.id) ? 'clx-row-selected' : ''}" data-client-id="${c.id}">
            <td>${i + 1}</td>
            <td class="clx-cell-name"><strong>${escapeHtml(c.client_name)}</strong></td>
            ${showFile ? `<td dir="ltr">${escapeHtml(c.file_number)}</td><td dir="ltr">${formatClientSubfilesCell(c)}</td>` : ''}
            ${showTax ? `<td dir="ltr">${escapeHtml(c.tax_number)}</td>` : ''}
            ${showComm ? `<td dir="ltr">${escapeHtml(c.commercial_register)}</td>` : ''}
            ${showNat ? `<td dir="ltr">${escapeHtml(c.national_id)}</td>` : ''}
            ${showOffice ? `<td>${escapeHtml(c.tax_office)}</td>` : ''}
            ${showLegal ? `<td>${escapeHtml(formatLegalEntityLabel(c.legal_entity))}</td>` : ''}
            ${showAct ? `<td>${escapeHtml(c.activity)}</td>` : ''}
            ${showPhone ? `<td dir="ltr">${escapeHtml(c.phone)}</td>` : ''}
            ${showAddr ? `<td>${escapeHtml(c.address)}</td>` : ''}
            ${showContact ? `<td>${escapeHtml(c.contact_person)}</td>` : ''}
            ${visibleCustom.map((f) => `<td>${escapeHtml((c.custom_fields && c.custom_fields[f.field_key]) || '')}</td>`).join('')}
            <td>
              <button type="button" class="clx-btn clx-btn-secondary open-client-btn" data-id="${c.id}">فتح الملف</button>
              ${isAdmin ? `<button type="button" class="clx-btn clx-btn-danger del-client-btn" data-id="${c.id}" data-name="${escapeHtml(c.client_name)}">حذف</button>` : ''}
            </td>
          </tr>
        `).join('');
    syncSelectedClientEditBtn();

    if (pagerEl) {
      if (filtered.length > visibleRows.length) {
        const remaining = filtered.length - visibleRows.length;
        const step = Math.min(CLIENT_PAGE_STEP, remaining);
        pagerEl.classList.remove('hidden');
        pagerEl.innerHTML = `
          <span>عرض <strong>${visibleRows.length}</strong> من أصل <strong>${filtered.length}</strong> عميل</span>
          <div class="clx-toolbar-group">
            <button type="button" class="clx-btn clx-btn-secondary" id="clients-load-more-btn">تحميل ${step} إضافي</button>
            <button type="button" class="clx-btn clx-btn-primary" id="clients-load-all-btn">عرض الكل (${filtered.length})</button>
          </div>`;
        document.getElementById('clients-load-more-btn').onclick = () => {
          state.clientsVisibleLimit += CLIENT_PAGE_STEP;
          renderClientTableBodyOnly();
        };
        document.getElementById('clients-load-all-btn').onclick = () => {
          state.clientsVisibleLimit = filtered.length;
          renderClientTableBodyOnly();
        };
      } else {
        pagerEl.classList.add('hidden');
        pagerEl.innerHTML = '';
      }
    }
  }

  function setupDraggableColumnHeaders() {
    const dropzone = document.getElementById('clx-col-dropzone');
    if (!dropzone) return;

    const hideColumnByKey = async (key, label) => {
      if (!key || isColHidden(key)) return;
      state.hiddenColumns.push(key);
      await persistHiddenColumns();
      showToast(`تم إخفاء عمود «${label || key}» — يمكنك إعادته من «إدارة الحقول».`);
      void renderWorkspace();
    };

    let activeKey = null;
    let activeLabel = '';

    document.querySelectorAll('.clx-th-draggable').forEach((th) => {
      const colKey = th.getAttribute('data-col-key');
      const colLabel = th.getAttribute('data-col-label') || th.textContent.trim();

      // 1. HTML5 Drag-and-Drop
      th.addEventListener('dragstart', (e) => {
        activeKey = colKey;
        activeLabel = colLabel;
        if (e.dataTransfer) {
          e.dataTransfer.setData('text/plain', colKey);
          e.dataTransfer.effectAllowed = 'move';
        }
        dropzone.classList.remove('hidden');
      });

      th.addEventListener('dragend', () => {
        dropzone.classList.add('hidden');
        dropzone.classList.remove('drop-hover');
        activeKey = null;
      });

      // 2. Pointer Drag-Up fallback (reliable across WebView2 & mouse gestures)
      th.addEventListener('pointerdown', (ev) => {
        if (ev.button !== 0) return;
        const startY = ev.clientY;
        const startX = ev.clientX;
        let dragging = false;
        let ghost = null;

        const cleanup = () => {
          window.removeEventListener('pointermove', onMove);
          window.removeEventListener('pointerup', onUp);
          window.removeEventListener('pointercancel', onUp);
          if (ghost) { ghost.remove(); ghost = null; }
          dropzone.classList.add('hidden');
          dropzone.classList.remove('drop-hover');
        };

        const isInsideDrop = (x, y) => {
          const r = dropzone.getBoundingClientRect();
          return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
        };

        const onMove = (mv) => {
          const dy = startY - mv.clientY;
          if (!dragging && dy > 14 && dy > Math.abs(mv.clientX - startX)) {
            dragging = true;
            dropzone.classList.remove('hidden');
            ghost = document.createElement('div');
            ghost.className = 'clx-floating-drag-ghost';
            ghost.textContent = `اسحب لأعلى لإخفاء: ${colLabel}`;
            document.body.appendChild(ghost);
          }
          if (dragging && ghost) {
            ghost.style.left = `${mv.clientX + 12}px`;
            ghost.style.top = `${mv.clientY - 18}px`;
            const hovered = isInsideDrop(mv.clientX, mv.clientY) || (startY - mv.clientY) > 45;
            dropzone.classList.toggle('drop-hover', hovered);
          }
        };

        const onUp = (up) => {
          const dy = startY - up.clientY;
          const wasDragging = dragging;
          const shouldHide = wasDragging && (isInsideDrop(up.clientX, up.clientY) || dy > 45);
          cleanup();
          if (wasDragging) {
            state._suppressSortClickUntil = Date.now() + 250;
          }
          if (shouldHide) {
            void hideColumnByKey(colKey, colLabel);
          }
        };

        window.addEventListener('pointermove', onMove);
        window.addEventListener('pointerup', onUp);
        window.addEventListener('pointercancel', onUp);
      });
    });

    dropzone.addEventListener('dragover', (e) => {
      e.preventDefault();
      dropzone.classList.add('drop-hover');
    });

    dropzone.addEventListener('dragleave', () => {
      dropzone.classList.remove('drop-hover');
    });

    dropzone.addEventListener('drop', (e) => {
      e.preventDefault();
      const key = (e.dataTransfer && e.dataTransfer.getData('text/plain')) || activeKey;
      const th = key ? document.querySelector(`.clx-th-draggable[data-col-key="${key}"]`) : null;
      const lbl = activeLabel || (th && th.getAttribute('data-col-label')) || key;
      dropzone.classList.add('hidden');
      dropzone.classList.remove('drop-hover');
      state._suppressSortClickUntil = Date.now() + 250;
      if (key) void hideColumnByKey(key, lbl);
    });
  }

  function updateSortHeaderIndicators() {
    const hasSecondary = Boolean(state.secondarySort && state.secondarySort.key);
    document.querySelectorAll('.clx-th-sortable[data-sort-key]').forEach((th) => {
      const key = th.getAttribute('data-sort-key');
      const isPrim = state.sort.key === key;
      const isSec = hasSecondary && state.secondarySort.key === key;
      th.classList.toggle('clx-th-sorted', isPrim);
      th.classList.toggle('clx-th-sorted-secondary', isSec);
      const ind = th.querySelector('.clx-sort-ind');
      if (ind) {
        if (isPrim) {
          const arrow = state.sort.dir === 'asc' ? '▲' : '▼';
          ind.innerHTML = hasSecondary ? `<span class="clx-sort-prio">1</span>${arrow}` : arrow;
        } else if (isSec) {
          const arrow = state.secondarySort.dir === 'asc' ? '▲' : '▼';
          ind.innerHTML = `<span class="clx-sort-prio">2</span>${arrow}`;
        } else {
          ind.textContent = '⇅';
        }
      }
    });
  }

  function setupSortableColumnHeaders() {
    updateSortHeaderIndicators();
    document.querySelectorAll('.clx-th-sortable[data-sort-key]').forEach((th) => {
      th.addEventListener('click', () => {
        if (Date.now() < (state._suppressSortClickUntil || 0)) return;
        const key = th.getAttribute('data-sort-key');
        if (!key) return;
        if (key === 'file_sub' && (state.sort.key === 'file_number' || state.sort.key === 'file_combined')) {
          // Group-preserving secondary sort inside main file groups
          state.sort = { key: 'file_number', dir: state.sort.dir || 'asc' };
          if (!state.secondarySort || state.secondarySort.key !== 'file_sub') {
            state.secondarySort = { key: 'file_sub', dir: 'asc' };
          } else if (state.secondarySort.dir === 'asc') {
            state.secondarySort = { key: 'file_sub', dir: 'desc' };
          } else {
            state.secondarySort = null;
          }
        } else if (state.sort.key !== key) {
          state.sort = { key, dir: 'asc' };
          state.secondarySort = null;
        } else if (state.sort.dir === 'asc') {
          state.sort = { key, dir: 'desc' };
        } else {
          state.sort = { key: null, dir: 'asc' };
          state.secondarySort = null;
        }
        updateSortHeaderIndicators();
        renderClientTableBodyOnly();
      });
    });
  }

  async function renderWorkspace(opts = {}) {
    const preserveView = Boolean(opts && opts.preserveView);
    const renderSeq = ++workspaceRenderSeq;
    const main = document.getElementById('workspace-main');
    document.querySelectorAll('.clx-nav-btn[data-nav]').forEach((b) => {
      b.classList.toggle('active', b.getAttribute('data-nav') === state.nav);
    });

    if (state.nav === 'clients' || state.nav === 'archive') {
      const archived = state.nav === 'archive';
      const mainScrollTop = preserveView && main ? main.scrollTop : 0;
      const mainScrollLeft = preserveView && main ? main.scrollLeft : 0;
      const prevWrap = preserveView && main ? main.querySelector('.clx-table-wrap') : null;
      const wrapScrollTop = prevWrap ? prevWrap.scrollTop : 0;
      const wrapScrollLeft = prevWrap ? prevWrap.scrollLeft : 0;
      const winScrollY = preserveView ? window.scrollY : 0;

      if (!preserveView && !document.getElementById('clients-tbody')) {
        main.innerHTML = '<div class="clx-panel clx-loading-state">جاري تحميل بيانات العملاء...</div>';
      }
      const r = await callBackend('list_clients', { archived });
      if (renderSeq !== workspaceRenderSeq) return;
      state.clients = r.clients || [];
      if (!preserveView) {
        state.clientsVisibleLimit = CLIENT_PAGE_STEP;
      }
      if (Array.isArray(r.custom_columns)) state.customColumns = r.custom_columns;

      const isAdmin = state.user?.role === 'admin';
      const showFile = !isColHidden('file');
      const showTax = !isColHidden('tax_number') && canViewField('tax_number');
      const showComm = !isColHidden('commercial_register') && canViewField('commercial_register');
      const showNat = !isColHidden('national_id') && canViewField('national_id');
      const showOffice = !isColHidden('tax_office') && canViewField('tax_office');
      const showLegal = !isColHidden('legal_entity');
      const showAct = !isColHidden('activity');
      const showPhone = !isColHidden('phone') && canViewField('phone');
      const showAddr = !isColHidden('address') && canViewField('address');
      const showContact = !isColHidden('contact_person');
      const visibleCustom = state.customColumns.filter((f) => !isColHidden(f.field_key));
      const rowSpanAttr = showFile ? 'rowspan="2"' : '';
      const filtered = getFilteredClients();

      main.innerHTML = `
        <div class="clx-kpi-grid">
          <div class="clx-kpi-card"><span class="clx-kpi-label">${archived ? 'العملاء في قائمة الحفظ' : 'العملاء النشطين'}</span><span class="clx-kpi-value">${state.clients.length}</span></div>
          <div class="clx-kpi-card"><span class="clx-kpi-label">${archived ? 'العملاء النشطين' : 'العملاء المحفوظون (الأرشيف)'}</span><span class="clx-kpi-value">${archived ? Number(r.active_total || 0) : Number(r.archived_total || 0)}</span></div>
          <div class="clx-kpi-card"><span class="clx-kpi-label">تنبيهات الاستحقاق المفتوحة</span><span class="clx-kpi-value">${state.clients.reduce((s, c) => s + Number(c.open_reminders || 0), 0)}</span></div>
        </div>
        <div class="clx-panel">
          <div class="clx-toolbar">
            <div class="clx-toolbar-group">
              <button type="button" class="clx-magnifier-btn ${state.searchOpen ? 'active' : ''}" id="toggle-client-search-btn" title="بحث متقدم في العملاء">
                <span class="clx-ico"><svg viewBox="0 0 24 24"><circle cx="11" cy="11" r="8"/><path d="m21 21-4.3-4.3"/></svg></span>
                <span>بحث</span>
              </button>
              <button type="button" class="clx-btn clx-btn-secondary" id="manage-fields-btn">إدارة وإضافة الحقول</button>
              <button type="button" class="clx-btn clx-btn-secondary" id="print-preview-clients-btn" title="معاينة وتنسيق للطباعة">عرض للطباعة</button>
            </div>
            <div class="clx-toolbar-group">
              ${perm('can_edit') ? `
                <button type="button" class="clx-btn clx-btn-secondary clx-btn-icon ${state.selectedClientId ? '' : 'hidden'}" id="edit-selected-client-btn" title="تعديل بيانات العميل المحدد">
                  <span class="clx-ico"><svg viewBox="0 0 24 24"><path d="M12 20h9"/><path d="M16.5 3.5a2.121 2.121 0 1 1 3 3L7 19l-4 1 1-4 12.5-12.5z"/></svg></span>
                  <span>تعديل</span>
                </button>
              ` : ''}
              ${isAdmin ? `
                <button type="button" class="clx-btn clx-btn-danger" id="delete-empty-clients-btn" title="حذف جميع العملاء الذين لا توجد لهم مستندات فقط">
                  <span class="clx-ico"><svg viewBox="0 0 24 24"><polyline points="3 6 5 6 21 6"/><path d="M19 6l-1 14a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2L5 6"/><path d="M10 11v6"/><path d="M14 11v6"/><path d="M9 6V4a1 1 0 0 1 1-1h4a1 1 0 0 1 1 1v2"/></svg></span>
                  <span>حذف الفارغين</span>
                </button>
              ` : ''}
              ${!archived && state.user?.can_add ? '<button type="button" class="clx-btn clx-btn-primary" id="add-client-btn">+ عميل جديد</button>' : ''}
            </div>
          </div>

          <div id="client-search-drawer" class="clx-search-drawer ${state.searchOpen ? '' : 'hidden'}">
            <div class="clx-search-grid">
              <div class="clx-field">
                <label for="cs-name">الاسم</label>
                <input id="cs-name" class="clx-input" placeholder="ابحث باسم العميل..." value="${escapeHtml(state.searchFilters.name)}" />
              </div>
              <div class="clx-field">
                <label for="cs-tax">رقم التسجيل</label>
                <input id="cs-tax" class="clx-input" dir="ltr" placeholder="التسجيل الضريبي..." value="${escapeHtml(state.searchFilters.tax)}" />
              </div>
              <div class="clx-field">
                <label for="cs-activity">النشاط</label>
                <input id="cs-activity" class="clx-input" placeholder="ابحث بالنشاط..." value="${escapeHtml(state.searchFilters.activity)}" />
              </div>
              <div class="clx-field">
                <label for="cs-file-main">رقم الفصل / الملف</label>
                <input id="cs-file-main" class="clx-input" dir="ltr" placeholder="رقم الفصل أو الملف..." value="${escapeHtml(state.searchFilters.fileMain)}" />
              </div>
            </div>
            <div style="display:flex;justify-content:flex-end;margin-top:8px;">
              <button type="button" class="clx-btn clx-btn-secondary" id="cs-clear-btn" style="padding:5px 12px;font-size:12px;">مسح خانات البحث</button>
            </div>
          </div>

          <div id="clx-col-dropzone" class="clx-col-dropzone hidden">
            <span>⬆ أفلت العمود هنا لإخفائه من الجدول</span>
          </div>

          <div class="clx-subtotal-bar" id="clients-subtotal-bar">
            <span>العملاء: <strong id="clients-subtotal-val">${filtered.length}</strong> من أصل <strong id="clients-total-val">${state.clients.length}</strong></span>
            <button type="button" class="clx-btn clx-btn-secondary" id="sort-file-combined-btn" style="padding:4px 10px;font-size:12px;">⇅ ترتيب بالملف الرئيسي والفرعي معًا</button>
          </div>

          <div class="clx-table-wrap">
            <table class="clx-table clx-table-grid">
              <thead>
                <tr>
                  <th ${rowSpanAttr}>م</th>
                  <th ${rowSpanAttr} class="clx-cell-name clx-th-sortable" data-sort-key="client_name">اسم العميل <span class="clx-sort-ind" aria-hidden="true"></span></th>
                  ${showFile ? '<th colspan="2" class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="file" data-col-label="رقم الملف" data-sort-key="file_combined" title="ترتيب برقم الملف الرئيسي والفرعي معًا">رقم الملف <span class="clx-sort-ind" aria-hidden="true"></span></th>' : ''}
                  ${showTax ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="tax_number" data-col-label="التسجيل الضريبي" data-sort-key="tax_number">التسجيل الضريبي <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showComm ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="commercial_register" data-col-label="السجل التجاري" data-sort-key="commercial_register">السجل التجاري <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showNat ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="national_id" data-col-label="الرقم القومي" data-sort-key="national_id">الرقم القومي <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showOffice ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="tax_office" data-col-label="المأمورية التابع لها" data-sort-key="tax_office">المأمورية التابع لها <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showLegal ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="legal_entity" data-col-label="الكيان القانوني" data-sort-key="legal_entity">الكيان القانوني <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showAct ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="activity" data-col-label="النشاط" data-sort-key="activity">النشاط <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showPhone ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="phone" data-col-label="رقم التليفون" data-sort-key="phone">رقم التليفون <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showAddr ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="address" data-col-label="العنوان" data-sort-key="address">العنوان <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${showContact ? `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="contact_person" data-col-label="جهة الاتصال" data-sort-key="contact_person">جهة الاتصال <span class="clx-sort-ind" aria-hidden="true"></span></th>` : ''}
                  ${visibleCustom.map((f) => `<th ${rowSpanAttr} class="clx-th-draggable clx-th-sortable" draggable="true" data-col-key="${escapeHtml(f.field_key)}" data-col-label="${escapeHtml(f.label)}" data-sort-key="cf:${escapeHtml(f.field_key)}">${escapeHtml(f.label)} <span class="clx-sort-ind" aria-hidden="true"></span></th>`).join('')}
                  <th ${rowSpanAttr}>إجراءات</th>
                </tr>
                ${showFile ? `<tr><th class="clx-th-sortable" data-sort-key="file_number">رقم الفصل <span class="clx-sort-ind" aria-hidden="true"></span></th><th class="clx-th-sortable" data-sort-key="file_sub">الرقم الفرعي <span class="clx-sort-ind" aria-hidden="true"></span></th></tr>` : ''}
              </thead>
              <tbody id="clients-tbody"></tbody>
            </table>
          </div>
          <div id="clients-table-pager" class="clx-table-pager hidden"></div>
        </div>`;

      const tbody = document.getElementById('clients-tbody');
      tbody.onclick = (e) => {
        const openBtn = e.target.closest('.open-client-btn');
        if (openBtn) {
          void openClientWorkspace(Number(openBtn.getAttribute('data-id')));
          return;
        }
        const delBtn = e.target.closest('.del-client-btn');
        if (delBtn) {
          const cid = Number(delBtn.getAttribute('data-id'));
          const cname = delBtn.getAttribute('data-name') || '';
          askConfirm('حذف العميل نهائيًا', `سيتم حذف العميل «${cname}» وجميع مجلداته ومستنداته ومواعيده نهائيًا. هل أنت متأكد؟`, 'حذف العميل', async () => {
            const res = await callBackend('delete_client', { client_id: cid });
            if (res && res.ok) {
              if (Number(state.selectedClientId) === cid) state.selectedClientId = null;
              showToast('تم حذف العميل.');
              void renderWorkspace();
            } else {
              showToast((res && res.error) || 'تعذر حذف العميل.');
            }
          });
          return;
        }
        const row = e.target.closest('tr.clx-client-row[data-client-id]');
        if (row) {
          const cid = Number(row.getAttribute('data-client-id'));
          state.selectedClientId = (Number(state.selectedClientId) === cid) ? cid : cid;
          tbody.querySelectorAll('tr.clx-client-row').forEach((tr) => {
            tr.classList.toggle('clx-row-selected', Number(tr.getAttribute('data-client-id')) === cid);
          });
          syncSelectedClientEditBtn();
        }
      };

      renderClientTableBodyOnly();
      setupDraggableColumnHeaders();
      setupSortableColumnHeaders();

      if (preserveView) {
        const restoreScroll = () => {
          if (main) {
            main.scrollTop = mainScrollTop;
            main.scrollLeft = mainScrollLeft;
          }
          const newWrap = main ? main.querySelector('.clx-table-wrap') : null;
          if (newWrap) {
            newWrap.scrollTop = wrapScrollTop;
            newWrap.scrollLeft = wrapScrollLeft;
          }
          if (winScrollY) window.scrollTo(window.scrollX, winScrollY);
        };
        restoreScroll();
        window.requestAnimationFrame(restoreScroll);
      }

      document.getElementById('sort-file-combined-btn').onclick = () => {
        if (state.sort.key !== 'file_number' || !state.secondarySort || state.secondarySort.key !== 'file_sub') {
          state.sort = { key: 'file_number', dir: 'asc' };
          state.secondarySort = { key: 'file_sub', dir: 'asc' };
        } else if (state.sort.dir === 'asc') {
          state.sort = { key: 'file_number', dir: 'desc' };
          state.secondarySort = { key: 'file_sub', dir: 'desc' };
        } else {
          state.sort = { key: null, dir: 'asc' };
          state.secondarySort = null;
        }
        updateSortHeaderIndicators();
        renderClientTableBodyOnly();
      };

      document.getElementById('print-preview-clients-btn').onclick = () => openClientsPrintPreview();

      const editSelBtn = document.getElementById('edit-selected-client-btn');
      if (editSelBtn) {
        editSelBtn.onclick = () => {
          const cid = Number(state.selectedClientId || 0);
          const target = state.clients.find((x) => Number(x.id) === cid);
          if (!target) {
            showToast('اضغط على صف العميل أولًا لتحديده ثم اضغط تعديل.');
            return;
          }
          openClientModal(target, { fromList: true });
        };
      }

      const delEmptyBtn = document.getElementById('delete-empty-clients-btn');
      if (delEmptyBtn) {
        delEmptyBtn.onclick = () => {
          askConfirm(
            'حذف العملاء بدون مستندات',
            `سيتم حذف جميع العملاء في قائمة «${archived ? 'الحفظ' : 'العملاء النشطين'}» الذين لا توجد لديهم أي مستندات دفعة واحدة، مع الإبقاء على كل عميل لديه مستند واحد على الأقل. هل أنت متأكد؟`,
            'حذف العملاء الفارغين',
            async () => {
              const res = await callBackend('delete_empty_clients', { archived });
              if (res && res.ok) {
                state.selectedClientId = null;
                showToast(`تم حذف ${Number(res.deleted || 0)} عميل بدون مستندات${res.kept_with_docs ? ` (تم الإبقاء على ${res.kept_with_docs} عميل لديهم مستندات)` : ''}.`);
                void renderWorkspace();
              } else {
                showToast((res && res.error) || 'تعذر حذف العملاء.');
              }
            }
          );
        };
      }

      document.getElementById('toggle-client-search-btn').onclick = () => {
        state.searchOpen = !state.searchOpen;
        document.getElementById('toggle-client-search-btn').classList.toggle('active', state.searchOpen);
        document.getElementById('client-search-drawer').classList.toggle('hidden', !state.searchOpen);
        if (state.searchOpen) document.getElementById('cs-name').focus();
      };

      const bindSearchField = (id, key) => {
        const inp = document.getElementById(id);
        if (!inp) return;
        inp.oninput = (e) => {
          state.searchFilters[key] = e.target.value;
          state.clientsVisibleLimit = CLIENT_PAGE_STEP;
          window.clearTimeout(searchDebounceTimer);
          searchDebounceTimer = window.setTimeout(() => {
            renderClientTableBodyOnly();
          }, 90);
        };
      };
      bindSearchField('cs-name', 'name');
      bindSearchField('cs-tax', 'tax');
      bindSearchField('cs-activity', 'activity');
      bindSearchField('cs-file-main', 'fileMain');

      document.getElementById('cs-clear-btn').onclick = () => {
        window.clearTimeout(searchDebounceTimer);
        state.searchFilters = { name: '', tax: '', activity: '', fileMain: '' };
        state.clientsVisibleLimit = CLIENT_PAGE_STEP;
        ['cs-name', 'cs-tax', 'cs-activity', 'cs-file-main'].forEach((id) => {
          const el = document.getElementById(id);
          if (el) el.value = '';
        });
        renderClientTableBodyOnly();
      };

      document.getElementById('manage-fields-btn').onclick = openManageFieldsModal;
      const addBtn = document.getElementById('add-client-btn');
      if (addBtn) addBtn.onclick = () => openClientModal(null);
      return;
    }

    if (state.nav === 'search') {
      main.innerHTML = `
        <div class="clx-panel">
          <div class="clx-toolbar">
            <input id="doc-global-search" class="clx-input clx-search-box" placeholder="ابحث بعنوان المستند أو اسم العميل أو المحتوى المفهرس..." />
            <button type="button" class="clx-btn clx-btn-primary" id="run-doc-search">بحث</button>
          </div>
          <div id="doc-search-results" style="color:var(--clx-ink-muted);">أدخل كلمة البحث لعرض المستندات المطابقة.</div>
        </div>`;
      const run = async () => {
        const q = document.getElementById('doc-global-search').value.trim();
        const r = await callBackend('search_documents', { query: q });
        const rows = r.results || [];
        document.getElementById('doc-search-results').innerHTML = rows.length === 0
          ? '<p>لا توجد مستندات مطابقة.</p>'
          : `<div class="clx-table-wrap"><table class="clx-table"><thead><tr><th>المستند</th><th>العميل</th><th>تاريخ المستند</th><th>تاريخ الرفع</th><th>إجراءات</th></tr></thead><tbody>
              ${rows.map((d) => `<tr>
                <td>${escapeHtml(d.doc_title)}</td>
                <td>${escapeHtml(d.client_name)}</td>
                <td dir="ltr">${escapeHtml(d.doc_date || d.doc_year)}</td>
                <td dir="ltr">${escapeHtml(d.uploaded_at || '')}</td>
                <td>
                  <button type="button" class="clx-btn clx-btn-secondary open-doc-row" data-id="${d.id}">عرض</button>
                  ${perm('can_edit') ? `<button type="button" class="clx-btn clx-btn-secondary edit-doc-row" data-id="${d.id}" data-cid="${d.client_id}">تعديل</button>` : ''}
                </td>
              </tr>`).join('')}
            </tbody></table></div>`;
        document.querySelectorAll('.open-doc-row').forEach((b) => {
          b.onclick = () => openDocument(Number(b.getAttribute('data-id')));
        });
        document.querySelectorAll('.edit-doc-row').forEach((b) => {
          b.onclick = async () => {
            const did = Number(b.getAttribute('data-id'));
            const cid = Number(b.getAttribute('data-cid'));
            const dObj = rows.find((x) => Number(x.id) === did);
            const fl = await callBackend('list_folders', { client_id: cid });
            if (dObj) openEditDocumentModal({ id: cid }, dObj, fl.folders || [], run);
          };
        });
      };
      document.getElementById('run-doc-search').onclick = run;
      return;
    }

    if (state.nav === 'reminders') {
      const r = await callBackend('list_upcoming_reminders', {});
      const rows = r.reminders || [];
      const today = new Date().toISOString().slice(0, 10);
      main.innerHTML = `
        <div class="clx-panel">
          <div class="clx-toolbar">
            <h2 style="margin:0;">التنبيهات والاستحقاقات القادمة</h2>
            <button type="button" class="clx-btn clx-btn-primary" id="add-rem-btn">+ تنبيه جديد</button>
          </div>
          <div class="clx-table-wrap">
            <table class="clx-table clx-table-grid">
              <thead><tr><th class="clx-cell-name">العميل</th><th class="clx-cell-name">التنبيه</th><th>تاريخ الاستحقاق</th><th>إجراء</th></tr></thead>
              <tbody>
                ${rows.length === 0 ? '<tr><td colspan="4" style="text-align:center;padding:20px;">لا توجد تنبيهات معلقة.</td></tr>' :
                  rows.map((rem) => `<tr>
                    <td class="clx-cell-name">${escapeHtml(rem.client_name)}</td>
                    <td class="clx-cell-name">${escapeHtml(rem.title)}</td>
                    <td dir="ltr" style="${rem.due_date && rem.due_date < today ? 'color:var(--clx-rose);font-weight:700;' : ''}">${escapeHtml(rem.due_date)}</td>
                    <td>
                      <button type="button" class="clx-btn clx-btn-emerald done-rem-btn" data-id="${rem.id}">تم التنفيذ</button>
                      <button type="button" class="clx-btn clx-btn-danger del-rem-btn" data-id="${rem.id}">حذف</button>
                    </td>
                  </tr>`).join('')}
              </tbody>
            </table>
          </div>
        </div>`;
      document.getElementById('add-rem-btn').onclick = () => openReminderModal(0, () => renderWorkspace());
      document.querySelectorAll('.done-rem-btn').forEach((b) => {
        b.onclick = async () => {
          await callBackend('toggle_reminder', { reminder_id: Number(b.getAttribute('data-id')), done: true });
          void renderWorkspace();
        };
      });
      document.querySelectorAll('.del-rem-btn').forEach((b) => {
        b.onclick = async () => {
          await callBackend('delete_reminder', { reminder_id: Number(b.getAttribute('data-id')) });
          void renderWorkspace();
        };
      });
      return;
    }

    if (state.nav === 'trash') {
      if (state.user?.role !== 'admin') {
        main.innerHTML = '<div class="clx-panel"><p style="margin:0;">سلة المهملات متاحة للمدير العام فقط.</p></div>';
        return;
      }
      const r = await callBackend('list_trash', {});
      const items = r.items || [];
      const isAdmin = true;
      main.innerHTML = `
        <div class="clx-panel">
          <div class="clx-toolbar">
            <div>
              <h2 style="margin:0;">سلة المهملات (احتفاظ لمدة 90 يومًا)</h2>
              <div style="font-size:12px;color:var(--clx-ink-muted);margin-top:4px;">
                المستندات المحذوفة تبقى هنا 90 يومًا قبل الحذف النهائي التلقائي، ويمكن للمدير العام فقط إفراغ السلة يدويًا.
              </div>
            </div>
            ${isAdmin && items.length > 0 ? '<button type="button" class="clx-btn clx-btn-danger" id="empty-trash-btn">إفراغ سلة المهملات</button>' : ''}
          </div>
          <div class="clx-table-wrap">
            <table class="clx-table clx-table-grid">
              <thead>
                <tr>
                  <th class="clx-cell-name">المستند</th>
                  <th class="clx-cell-name">العميل</th>
                  <th>المجلد</th>
                  <th>حُذف بواسطة</th>
                  <th>تاريخ الحذف</th>
                  <th>المدة المتبقية</th>
                  <th>إجراءات</th>
                </tr>
              </thead>
              <tbody>
                ${items.length === 0 ? '<tr><td colspan="7" style="text-align:center;padding:24px;color:var(--clx-ink-muted);">سلة المهملات فارغة حاليًا.</td></tr>' :
                  items.map((item) => `
                    <tr>
                      <td class="clx-cell-name"><strong>${escapeHtml(item.doc_title)}</strong></td>
                      <td class="clx-cell-name">${escapeHtml(item.client_name)} (${escapeHtml(item.file_number)})</td>
                      <td>${escapeHtml(item.folder_name)}</td>
                      <td>${escapeHtml(item.deleted_by || '—')}</td>
                      <td dir="ltr">${escapeHtml(item.deleted_at || '')}</td>
                      <td><span class="clx-badge ${Number(item.days_left) <= 10 ? 'clx-badge-rose' : 'clx-badge-amber'}">${Number(item.days_left)} يوم متبقي</span></td>
                      <td>
                        <button type="button" class="clx-btn clx-btn-emerald trash-restore-btn" data-id="${item.id}">استعادة</button>
                        ${isAdmin ? `<button type="button" class="clx-btn clx-btn-danger trash-purge-btn" data-id="${item.id}">حذف نهائي</button>` : ''}
                      </td>
                    </tr>
                  `).join('')}
              </tbody>
            </table>
          </div>
        </div>`;

      const emptyBtn = document.getElementById('empty-trash-btn');
      if (emptyBtn) {
        emptyBtn.onclick = () => askConfirm('إفراغ سلة المهملات', 'سيتم حذف جميع المستندات في سلة المهملات نهائيًا من القرص وقاعدة البيانات. هل أنت متأكد؟', 'إفراغ السلة', async () => {
          const res = await callBackend('empty_trash', {});
          if (res.ok) {
            showToast(`تم حذف ${Number(res.purged || 0)} مستند نهائيًا.`);
            void renderWorkspace();
          } else {
            showToast(res.error || 'تعذر إفراغ سلة المهملات.');
          }
        });
      }

      document.querySelectorAll('.trash-restore-btn').forEach((b) => {
        b.onclick = async () => {
          const res = await callBackend('restore_document', { doc_id: Number(b.getAttribute('data-id')) });
          if (res.ok) {
            showToast('تمت استعادة المستند إلى مجلده.');
            void renderWorkspace();
          } else {
            showToast(res.error || 'تعذرت الاستعادة.');
          }
        };
      });

      document.querySelectorAll('.trash-purge-btn').forEach((b) => {
        b.onclick = () => askConfirm('حذف مستند نهائيًا', 'سيتم حذف هذا المستند نهائيًا ولا يمكن استرجاعه. هل أنت متأكد؟', 'حذف نهائي', async () => {
          const res = await callBackend('purge_document', { doc_id: Number(b.getAttribute('data-id')) });
          if (res.ok) {
            showToast('تم الحذف النهائي للمستند.');
            void renderWorkspace();
          } else {
            showToast(res.error || 'تعذر الحذف.');
          }
        });
      });
      return;
    }

    if (state.nav === 'users') {
      if (state.user?.role !== 'admin') {
        main.innerHTML = '<div class="clx-panel"><p style="margin:0;">إدارة المستخدمين متاحة للمدير العام فقط.</p></div>';
        return;
      }
      const r = await callBackend('list_users', {});
      const users = r.users || [];
      main.innerHTML = `
        <div class="clx-panel">
          <div class="clx-toolbar">
            <h2 style="margin:0;">إدارة المستخدمين والصلاحيات</h2>
            <button type="button" class="clx-btn clx-btn-primary" id="add-user-btn">+ مستخدم جديد</button>
          </div>
          <div class="clx-users-grid">
            ${users.map((u) => {
              const isSelf = state.user && u.username === state.user.username;
              const isAct = Number(u.is_active) === 1 || u.is_active === true;
              const perms = [];
              if (u.role === 'admin' || Number(u.can_add) === 1) perms.push('إضافة');
              if (u.role === 'admin' || Number(u.can_edit) === 1) perms.push('تعديل');
              if (u.role === 'admin' || Number(u.can_delete) === 1) perms.push('حذف');
              if (u.role === 'admin' || Number(u.can_upload) === 1) perms.push('رفع');
              const scopeTxt = u.client_scope === 'selected'
                ? `عملاء محددون (${(u.allowed_client_ids || []).length})`
                : 'جميع العملاء';
              return `
                <div class="clx-user-card">
                  <div style="display:flex;align-items:center;gap:12px;">
                    <div class="clx-avatar">${escapeHtml((u.username || '?')[0].toUpperCase())}<span class="clx-presence-dot ${u.online_now ? 'online' : ''}"></span></div>
                    <div>
                      <div style="font-weight:700;">${escapeHtml(u.username)}</div>
                      <div style="font-size:12px;color:var(--clx-ink-muted);">${escapeHtml(u.role_label)} · ${u.online_now ? 'متصل الآن' : 'غير متصل'}</div>
                    </div>
                  </div>
                  <div style="display:flex;gap:6px;flex-wrap:wrap;">
                    <span class="clx-badge ${isAct ? 'clx-badge-emerald' : 'clx-badge-rose'}">${isAct ? 'نشط' : 'موقوف'}</span>
                    <span class="clx-badge clx-badge-cyan">${escapeHtml(scopeTxt)}</span>
                  </div>
                  <div style="font-size:12px;color:var(--clx-ink-muted);">الصلاحيات: ${escapeHtml(perms.join(' · ') || 'عرض فقط')}</div>
                  <div style="display:flex;gap:6px;flex-wrap:wrap;margin-top:auto;">
                    <button type="button" class="clx-btn clx-btn-secondary edit-user-btn" data-id="${u.id}" style="padding:6px 12px;font-size:12px;">تعديل</button>
                    ${!isSelf ? `<button type="button" class="clx-btn clx-btn-amber toggle-user-btn" data-id="${u.id}" data-active="${isAct ? 0 : 1}" style="padding:6px 12px;font-size:12px;">${isAct ? 'إيقاف' : 'تفعيل'}</button>` : ''}
                    ${!isSelf ? `<button type="button" class="clx-btn clx-btn-danger del-user-btn" data-id="${u.id}" data-name="${escapeHtml(u.username)}" style="padding:6px 12px;font-size:12px;">حذف</button>` : ''}
                  </div>
                </div>
              `;
            }).join('')}
          </div>
        </div>`;
      document.getElementById('add-user-btn').onclick = () => openUserModal(null);
      document.querySelectorAll('.edit-user-btn').forEach((b) => {
        b.onclick = () => {
          const target = users.find((x) => Number(x.id) === Number(b.getAttribute('data-id')));
          if (target) void openUserModal(target);
        };
      });
      document.querySelectorAll('.toggle-user-btn').forEach((b) => {
        b.onclick = async () => {
          await callBackend('set_user_active', {
            user_id: Number(b.getAttribute('data-id')),
            active: b.getAttribute('data-active') === '1',
          });
          void renderWorkspace();
        };
      });
      document.querySelectorAll('.del-user-btn').forEach((b) => {
        b.onclick = () => askConfirm('حذف مستخدم', `هل تريد حذف المستخدم «${b.getAttribute('data-name')}»؟`, 'حذف', async () => {
          await callBackend('delete_user', { user_id: Number(b.getAttribute('data-id')) });
          showToast('تم حذف المستخدم.');
          void renderWorkspace();
        });
      });
      return;
    }

    if (state.nav === 'audit') {
      if (state.user?.role !== 'admin') {
        main.innerHTML = '<div class="clx-panel"><p style="margin:0;">سجل النشاط متاح للمدير العام فقط.</p></div>';
        return;
      }
      const r = await callBackend('list_audit', { username: 'all', query: '' });
      const logs = r.logs || [];
      main.innerHTML = `
        <div class="clx-panel">
          <h2 style="margin-top:0;">سجل النشاط والمراجعة</h2>
          <div class="clx-table-wrap">
            <table class="clx-table">
              <thead><tr><th>التوقيت</th><th>المستخدم</th><th>الإجراء</th><th>التفاصيل</th></tr></thead>
              <tbody>
                ${logs.map((l) => `<tr><td dir="ltr">${escapeHtml(l.ts)}</td><td>${escapeHtml(l.username)}</td><td>${escapeHtml(l.action)}</td><td>${escapeHtml(l.details)}</td></tr>`).join('')}
              </tbody>
            </table>
          </div>
        </div>`;
    }
  }

  // ---- Share with the client (WhatsApp / e-mail) ---------------------------------------------
  // Egyptian local numbers (01xxxxxxxxx) get the +20 country code; numbers typed with + / 00 are kept.
  function normalizeWhatsAppNumber(raw) {
    let d = normalizeDigits(String(raw || '')).replace(/[^\d+]/g, '');
    if (d.startsWith('+')) d = d.slice(1);
    else if (d.startsWith('00')) d = d.slice(2);
    else if (d.startsWith('0')) d = `20${d.slice(1)}`;
    return d.replace(/\D/g, '');
  }

  // Share a document, a single report, or multiple selected reports.
  // Step 1: choose destination ("العميل" or "مشاركة خارجية").
  // Step 2: choose channel (WhatsApp or Gmail). In client mode, pre-fills client's contact info;
  // in external mode, opens without recipient so the user selects the contact themselves.
  function openShareModal({ client, doc = null, report = null, def = null, reports = null, numbers = null, totalCount = null }) {
    const reportList = reports && reports.length ? reports : (report ? [report] : []);
    const multi = reportList.length > 1;
    const itemTitle = doc
      ? (doc.doc_title || 'مستند')
      : (multi
        ? `${(def && def.label) || 'تقارير'} - ${client.client_name} (${reportList.length} تقارير)`
        : ((reportList[0] && (reportList[0].report_title || (def && def.label))) || 'تقرير'));
    const wa = normalizeWhatsAppNumber(client.whatsapp_number);
    const mail = String(client.contact_email || '').trim();
    const waOk = wa.length >= 8;
    const mailOk = /^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(mail);
    const senderEmail = (state.user && state.user.email) ? String(state.user.email).trim() : '';
    const kindLabel = doc ? 'المستند' : (multi ? 'التقارير' : 'التقرير');

    const icoClient = '<svg viewBox="0 0 24 24"><path d="M20 21v-2a4 4 0 0 0-4-4H8a4 4 0 0 0-4 4v2"/><circle cx="12" cy="7" r="4"/></svg>';
    const icoExternal = '<svg viewBox="0 0 24 24"><circle cx="18" cy="5" r="3"/><circle cx="6" cy="12" r="3"/><circle cx="18" cy="19" r="3"/><line x1="8.6" y1="13.5" x2="15.4" y2="17.5"/><line x1="15.4" y1="6.5" x2="8.6" y2="10.5"/></svg>';
    const icoWa = '<svg viewBox="0 0 24 24"><path d="M21 11.5a8.38 8.38 0 0 1-.9 3.8 8.5 8.5 0 0 1-7.6 4.7 8.38 8.38 0 0 1-3.8-.9L3 21l1.9-5.7a8.38 8.38 0 0 1-.9-3.8 8.5 8.5 0 0 1 4.7-7.6 8.38 8.38 0 0 1 3.8-.9h.5a8.48 8.48 0 0 1 8 8v.5z"/></svg>';
    const icoMail = '<svg viewBox="0 0 24 24"><rect width="20" height="16" x="2" y="4" rx="2"/><path d="m22 7-8.97 5.7a1.94 1.94 0 0 1-2.06 0L2 7"/></svg>';

    openModal(`مشاركة ${kindLabel}`, `
      <div class="clx-share-box">
        <div class="clx-share-client"><strong>${escapeHtml(client.client_name)}</strong><span>${kindLabel}: ${escapeHtml(itemTitle)}</span>${multi ? '<span>هتتبعت كلها في ملف PDF واحد.</span>' : ''}</div>

        <div id="share-step-dest">
          <div class="clx-share-options">
            <button type="button" class="clx-share-opt" id="share-dest-client">
              <span class="clx-share-opt-ico">${icoClient}</span>
              <strong>العميل</strong>
              <span>إرسال لبيانات اتصال العميل المسجلة</span>
            </button>
            <button type="button" class="clx-share-opt" id="share-dest-external">
              <span class="clx-share-opt-ico">${icoExternal}</span>
              <strong>مشاركة خارجية</strong>
              <span>اختر جهة الاتصال بنفسك من واتساب أو Gmail</span>
            </button>
          </div>
        </div>

        <div id="share-step-channel" class="hidden">
          <div class="clx-share-head-row" style="margin-bottom:10px;">
            <span class="clx-share-tag" id="share-mode-tag"></span>
            <button type="button" class="clx-btn clx-btn-secondary clx-share-back-btn" id="share-back-btn">رجوع</button>
          </div>
          <div class="clx-share-options">
            <button type="button" class="clx-share-opt" id="share-wa-btn">
              <span class="clx-share-opt-ico wa">${icoWa}</span>
              <strong>واتساب</strong>
              <span id="share-wa-sub"></span>
            </button>
            <button type="button" class="clx-share-opt" id="share-mail-btn">
              <span class="clx-share-opt-ico mail">${icoMail}</span>
              <strong>Gmail</strong>
              <span id="share-mail-sub"></span>
            </button>
          </div>
          <div class="clx-share-note" id="share-mailto-wrap" style="margin-top:10px;">
            <button type="button" class="clx-btn clx-btn-secondary" id="share-mailto-btn">أو الفتح ببرنامج البريد الافتراضي</button>
          </div>
        </div>

        <div class="clx-share-note" id="share-msg"></div>
      </div>`, () => {
      const stepDest = document.getElementById('share-step-dest');
      const stepChan = document.getElementById('share-step-channel');
      const modeTag = document.getElementById('share-mode-tag');
      const waBtn = document.getElementById('share-wa-btn');
      const waSub = document.getElementById('share-wa-sub');
      const mailBtn = document.getElementById('share-mail-btn');
      const mailSub = document.getElementById('share-mail-sub');
      const mailtoWrap = document.getElementById('share-mailto-wrap');
      const mailtoBtn = document.getElementById('share-mailto-btn');
      const msgEl = document.getElementById('share-msg');
      let shareMode = 'client';

      const syncChannelButtons = () => {
        const isExt = shareMode === 'external';
        waBtn.disabled = !isExt && !waOk;
        mailBtn.disabled = !isExt && !mailOk;
        waSub.setAttribute('dir', (!isExt && waOk) ? 'ltr' : 'rtl');
        mailSub.setAttribute('dir', (!isExt && mailOk) ? 'ltr' : 'rtl');
        waSub.textContent = isExt
          ? 'اختر جهة الاتصال من داخل واتساب'
          : (waOk ? `+${wa}` : 'لا يوجد رقم واتساب مسجل لهذا العميل');
        mailSub.textContent = isExt
          ? 'أدخل المستلم داخل Gmail'
          : (mailOk ? mail : 'لا يوجد بريد إلكتروني مسجل لهذا العميل');
        mailtoWrap.classList.toggle('hidden', !isExt && !mailOk);
        modeTag.textContent = isExt ? 'مشاركة خارجية (بدون مستلم محدد)' : 'إرسال إلى بيانات اتصال العميل';
      };

      const openChannelStep = (mode) => {
        shareMode = mode;
        msgEl.textContent = '';
        syncChannelButtons();
        stepDest.classList.add('hidden');
        stepChan.classList.remove('hidden');
      };

      document.getElementById('share-dest-client').onclick = () => openChannelStep('client');
      document.getElementById('share-dest-external').onclick = () => openChannelStep('external');
      document.getElementById('share-back-btn').onclick = () => {
        msgEl.textContent = '';
        stepChan.classList.add('hidden');
        stepDest.classList.remove('hidden');
      };

      const prepareFile = async () => {
        if (doc) return callBackend('copy_document_to_clipboard', { doc_id: Number(doc.id) });
        const html = buildReportsPrintableHtml(client, def, reportList, numbers, totalCount);
        applyDynamicPrintPageStyle({ paperSize: 'A4', orientation: 'portrait', margin: 'normal' });
        const sheet = document.getElementById('clx-pdf-export-sheet');
        sheet.classList.remove('clx-fullpage-mode');
        sheet.innerHTML = `<div>${html}</div>${buildPrintFooterStampHtml()}`;
        try {
          return await callBackend('export_clients_pdf', {
            share_to_clipboard: true,
            paper_size: 'a4',
            orientation: 'portrait',
            filename: `${itemTitle}.pdf`,
          });
        } finally {
          sheet.innerHTML = '';
        }
      };
      const run = async (buildUrl) => {
        const allBtns = [waBtn, mailBtn, mailtoBtn];
        allBtns.forEach((b) => { b.disabled = true; });
        msgEl.textContent = 'جارٍ تجهيز الملف...';
        try {
          const prep = await prepareFile();
          if (!prep || !prep.ok) {
            msgEl.textContent = (prep && prep.error) || 'تعذر تجهيز الملف للمشاركة.';
            return;
          }
          const opened = await callBackend('open_external_url', { url: buildUrl() });
          if (!opened || !opened.ok) {
            msgEl.textContent = (opened && opened.error) || 'تعذر فتح الرابط.';
            return;
          }
          msgEl.textContent = 'تم نسخ الملف. اضغط Ctrl+V داخل المحادثة أو الرسالة ليظهر الملف، ثم اضغط إرسال.';
        } finally {
          syncChannelButtons();
        }
      };

      waBtn.onclick = () => run(() => (
        shareMode === 'external'
          ? 'https://api.whatsapp.com/send'
          : `https://wa.me/${wa}`
      ));
      mailBtn.onclick = () => run(() => {
        const acct = senderEmail ? `authuser=${encodeURIComponent(senderEmail)}&` : '';
        const toPart = shareMode === 'external' ? '' : `to=${encodeURIComponent(mail)}&`;
        return `https://mail.google.com/mail/?${acct}view=cm&fs=1&${toPart}su=${encodeURIComponent(itemTitle)}`;
      });
      mailtoBtn.onclick = () => run(() => {
        const toAddr = shareMode === 'external' ? '' : encodeURIComponent(mail).replace(/%40/g, '@');
        return `mailto:${toAddr}?subject=${encodeURIComponent(itemTitle)}`;
      });
    });
  }

  function openClientModal(existing, opts = {}) {
    const c = existing || {};
    const customVals = c.custom_fields || {};
    const isArchived = Number(c.archived) === 1 || c.archived === true;
    const isEdit = Boolean(existing);
    const fileLocked = isEdit && Boolean(c.has_restricted_files);
    const vTax = !isEdit || canViewField('tax_number');
    const vComm = !isEdit || canViewField('commercial_register');
    const vNat = !isEdit || canViewField('national_id');
    const vOffice = !isEdit || canViewField('tax_office');
    const vPhone = !isEdit || canViewField('phone');
    const vAddr = !isEdit || canViewField('address');

    openModal(existing ? 'تعديل بيانات العميل' : 'إضافة عميل جديد', `
      <div class="clx-form-grid">
        <div class="clx-field clx-col-span-2"><label>اسم العميل</label><input id="cm-name" class="clx-input" value="${escapeHtml(c.client_name)}" /></div>
        <div class="clx-field"><label>رقم الفصل (رقم الملف)</label><input id="cm-file" class="clx-input" dir="ltr" placeholder="مثال: 571" value="${escapeHtml(c.file_number)}" ${fileLocked ? 'disabled title="غير متاح عند تقييد صلاحيات الملفات"' : ''} /></div>
        <div class="clx-field"><label>الرقم الفرعي (داخل الفصل)</label><input id="cm-sub" class="clx-input" dir="ltr" placeholder="مثال: 5" value="${escapeHtml(c.file_sub)}" ${fileLocked ? 'disabled title="غير متاح عند تقييد صلاحيات الملفات"' : ''} /></div>
        <div class="clx-field"><label>التسجيل الضريبي (9 أرقام)</label><input id="cm-tax" class="clx-input" dir="ltr" value="${escapeHtml(vTax ? c.tax_number : '')}" ${vTax ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label>السجل التجاري (اختياري)</label><input id="cm-comm" class="clx-input" dir="ltr" value="${escapeHtml(vComm ? c.commercial_register : '')}" ${vComm ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label>الرقم القومي</label><input id="cm-nat" class="clx-input" dir="ltr" value="${escapeHtml(vNat ? c.national_id : '')}" ${vNat ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label>المأمورية التابع لها</label><input id="cm-tax-office" class="clx-input" placeholder="مثال: مأمورية ضرائب..." value="${escapeHtml(vOffice ? c.tax_office : '')}" ${vOffice ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label for="cm-legal">الكيان القانوني</label>
          <select id="cm-legal" class="clx-select">
            <option value="">-- اختر الكيان القانوني --</option>
            ${LEGAL_ENTITIES.map((e) => `<option value="${escapeHtml(e.label)}" ${normalizeLegalEntity(c.legal_entity) === e.label ? 'selected' : ''}>${escapeHtml(e.code)}. ${escapeHtml(e.label)}</option>`).join('')}
          </select>
        </div>
        <div class="clx-field"><label>النشاط</label><input id="cm-act" class="clx-input" value="${escapeHtml(c.activity)}" /></div>
        <div class="clx-field"><label>رقم الهاتف</label><input id="cm-phone" class="clx-input" dir="ltr" value="${escapeHtml(vPhone ? c.phone : '')}" ${vPhone ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label>رقم الواتساب</label><input id="cm-wa" class="clx-input" dir="ltr" placeholder="مثال: 01012345678" value="${escapeHtml(vPhone ? (c.whatsapp_number || '') : '')}" ${vPhone ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label>البريد الإلكتروني للتواصل</label><input id="cm-email" class="clx-input" dir="ltr" type="email" placeholder="name@example.com" value="${escapeHtml(vPhone ? (c.contact_email || '') : '')}" ${vPhone ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field"><label>المسؤول / جهة الاتصال</label><input id="cm-contact" class="clx-input" value="${escapeHtml(c.contact_person)}" /></div>
        <div class="clx-field"><label>العنوان</label><input id="cm-address" class="clx-input" value="${escapeHtml(vAddr ? c.address : '')}" ${vAddr ? '' : 'disabled placeholder="محجوب حسب صلاحياتك"'} /></div>
        <div class="clx-field clx-col-span-2"><label>ملاحظات</label><input id="cm-notes" class="clx-input" value="${escapeHtml(c.notes)}" /></div>
        ${state.customColumns.map((f) => `
          <div class="clx-field">
            <label>${escapeHtml(f.label)}</label>
            <input class="clx-input cm-custom-inp" data-key="${escapeHtml(f.field_key)}" value="${escapeHtml(customVals[f.field_key] || '')}" />
          </div>
        `).join('')}
        <div class="clx-field clx-col-span-2">
          <label class="clx-check-label"><input type="checkbox" id="cm-vat" ${c.is_vat ? 'checked' : ''} /> <span>مسجّل ق. م (قيمة مضافة)</span></label>
          <label class="clx-check-label" style="margin-right:16px;"><input type="checkbox" id="cm-wh" ${c.is_withholding ? 'checked' : ''} /> <span>خاضع للخصم والتحصيل</span></label>
        </div>
      </div>
      <div class="clx-modal-footer">
        ${existing ? `
          <button type="button" class="clx-btn ${isArchived ? 'clx-btn-emerald' : 'clx-btn-amber'}" id="cm-archive-btn">
            <span class="clx-ico"><svg viewBox="0 0 24 24"><rect width="20" height="5" x="2" y="3" rx="1"/><path d="M4 8v11a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8"/><path d="M10 12h4"/></svg></span>
            <span>${isArchived ? 'استعادة للعملاء النشطين' : 'حفظ العميل (نقل لقائمة الحفظ)'}</span>
          </button>
        ` : ''}
        <button type="button" class="clx-btn clx-btn-primary" id="cm-save-btn">حفظ البيانات</button>
      </div>
    `, () => {
      const archBtn = document.getElementById('cm-archive-btn');
      if (archBtn) {
        archBtn.onclick = async () => {
          const nextArchived = !isArchived;
          const res = await callBackend('set_client_archived', { client_id: c.id, archived: nextArchived });
          if (res.ok) {
            closeModal();
            showToast(nextArchived ? 'تم نقل العميل إلى قائمة الحفظ (الأرشيف).' : 'تمت استعادة العميل إلى قائمة العملاء النشطين.');
            void renderWorkspace();
          } else {
            showToast(res.error || 'تعذر تغيير حالة حفظ العميل.');
          }
        };
      }

      document.getElementById('cm-save-btn').onclick = async () => {
        const customFieldsPayload = {};
        document.querySelectorAll('.cm-custom-inp').forEach((inp) => {
          customFieldsPayload[inp.getAttribute('data-key')] = inp.value;
        });
        const payload = {
          client_id: c.id,
          client_name: document.getElementById('cm-name').value,
          file_number: fileLocked ? c.file_number : document.getElementById('cm-file').value,
          file_sub: fileLocked ? c.file_sub : document.getElementById('cm-sub').value,
          tax_number: vTax ? document.getElementById('cm-tax').value : c.tax_number,
          commercial_register: vComm ? document.getElementById('cm-comm').value : c.commercial_register,
          national_id: vNat ? document.getElementById('cm-nat').value : c.national_id,
          tax_office: vOffice ? document.getElementById('cm-tax-office').value : c.tax_office,
          legal_entity: document.getElementById('cm-legal').value,
          activity: document.getElementById('cm-act').value,
          phone: vPhone ? document.getElementById('cm-phone').value : c.phone,
          whatsapp_number: vPhone ? document.getElementById('cm-wa').value : (c.whatsapp_number || ''),
          contact_email: vPhone ? document.getElementById('cm-email').value : (c.contact_email || ''),
          address: vAddr ? document.getElementById('cm-address').value : c.address,
          contact_person: document.getElementById('cm-contact').value,
          notes: document.getElementById('cm-notes').value,
          is_vat: document.getElementById('cm-vat').checked,
          is_withholding: document.getElementById('cm-wh').checked,
          custom_fields: customFieldsPayload,
        };
        const res = await callBackend(existing ? 'update_client' : 'add_client', payload);
        if (res.ok) {
          closeModal();
          if (res.merged_as_subfile) {
            showToast(res.message || 'الرقم الضريبي مسجّل مسبقًا — تمت إضافة الملف كملف فرعي ضمن ملفات العميل.');
            void renderWorkspace();
          } else {
            showToast('تم حفظ العميل بنجاح.');
            if (existing && !opts.fromList) void openClientWorkspace(c.id); else void renderWorkspace();
          }
        } else {
          showToast(res.error || 'تعذر الحفظ.');
        }
      };
    });
  }

  function perm(key) {
    const u = state.user;
    if (!u) return false;
    if (u.role === 'admin') return true;
    return u[key] === true || Number(u[key]) === 1;
  }

  function askConfirm(title, message, yesLabel, onYes) {
    openModal(title, `
      <p style="margin:0 0 6px;line-height:1.7;">${escapeHtml(message)}</p>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-secondary" id="cf-no">إلغاء</button>
        <button type="button" class="clx-btn clx-btn-danger" id="cf-yes">${escapeHtml(yesLabel)}</button>
      </div>
    `, () => {
      document.getElementById('cf-no').onclick = () => closeModal();
      document.getElementById('cf-yes').onclick = async () => { closeModal(); await onYes(); };
    });
  }

  function openNameModal(title, label, initial, saveLabel, onSave) {
    openModal(title, `
      <div class="clx-field"><label for="nm-input">${escapeHtml(label)}</label><input id="nm-input" class="clx-input" value="${escapeHtml(initial || '')}" /></div>
      <div class="clx-modal-footer"><button type="button" class="clx-btn clx-btn-primary" id="nm-save">${escapeHtml(saveLabel)}</button></div>
    `, () => {
      const inp = document.getElementById('nm-input');
      inp.focus();
      const go = async () => {
        const v = inp.value.trim();
        if (!v) { showToast('أدخل الاسم أولًا.'); return; }
        closeModal();
        await onSave(v);
      };
      document.getElementById('nm-save').onclick = go;
      inp.onkeydown = (e) => { if (e.key === 'Enter') void go(); };
    });
  }

  function infoItem(label, value, ltr) {
    const v = String(value == null ? '' : value).trim();
    return `<div class="clx-info-item"><span class="clx-info-label">${escapeHtml(label)}</span><span class="clx-info-value" ${ltr ? 'dir="ltr"' : ''}>${v ? escapeHtml(v) : '—'}</span></div>`;
  }

  function folderCardHtml(f, withDelete) {
    return `
      <div class="clx-folder-card" data-fid="${f.id}">
        <div class="clx-ico-folder"></div>
        <div style="font-weight:700;">${escapeHtml(f.folder_name)}</div>
        <div style="font-size:12px;color:var(--clx-ink-muted);">${f.docs_count} مستند · ${f.sub_count} مجلد فرعي</div>
        ${withDelete ? `<button type="button" class="clx-btn clx-btn-danger folder-del-btn" data-fid="${f.id}" data-name="${escapeHtml(f.folder_name)}" style="padding:4px 10px;font-size:12px;align-self:flex-start;">حذف</button>` : ''}
      </div>`;
  }

  function bindFolderDelete(onDone) {
    document.querySelectorAll('.folder-del-btn').forEach((b) => {
      b.onclick = (e) => {
        e.stopPropagation();
        const fid = Number(b.getAttribute('data-fid'));
        askConfirm('حذف مجلد', `سيتم حذف المجلد «${b.getAttribute('data-name')}» وكل مجلداته الفرعية الفارغة. هل أنت متأكد؟`, 'حذف', async () => {
          const res = await callBackend('delete_folder', { folder_id: fid });
          if (res && res.ok) { showToast('تم حذف المجلد.'); onDone(); }
          else showToast((res && res.error) || 'تعذر حذف المجلد.');
        });
      };
    });
  }

  async function openClientWorkspace(clientId) {
    const renderSeq = ++workspaceRenderSeq;
    const main = document.getElementById('workspace-main');
    main.innerHTML = '<div class="clx-panel clx-loading-state">جاري فتح ملف العميل...</div>';
    const [det, fl] = await Promise.all([
      callBackend('get_client_details', { client_id: clientId }),
      callBackend('list_folders', { client_id: clientId }),
    ]);
    if (renderSeq !== workspaceRenderSeq) return;
    if (!det || !det.ok) {
      void renderWorkspace();
      return;
    }
    const client = det.client;
    const folders = fl.folders || [];
    const roots = folders.filter((f) => !f.parent_id);
    const canDelete = perm('can_delete');
    const canEdit = perm('can_edit');
    const canAdd = perm('can_add');
    const canUpload = perm('can_upload');
    const isAdmin = state.user?.role === 'admin';

    const showFileActions = canEdit || canDelete;

    main.innerHTML = `
      <div class="clx-panel">
        <div class="clx-toolbar">
          <div>
            <h2 style="margin:0;">${escapeHtml(client.client_name)}</h2>
            <div style="font-size:12px;color:var(--clx-ink-muted);margin-top:4px;">فصل ${escapeHtml(client.file_number)}${client.file_sub ? ' / فرعي ' + escapeHtml(client.file_sub) : ''} · إجمالي المستندات ${Number(client.docs_total || 0)}</div>
          </div>
          <div class="clx-toolbar-group">
            <button type="button" class="clx-btn clx-btn-secondary" id="back-to-clients">رجوع للعملاء</button>
            ${canViewField('reports') ? `
              <button type="button" class="clx-btn clx-btn-secondary" id="open-reports-btn">
                <span class="clx-ico"><svg viewBox="0 0 24 24"><path d="M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8z"/><polyline points="14 2 14 8 20 8"/><line x1="16" y1="13" x2="8" y2="13"/><line x1="16" y1="17" x2="8" y2="17"/><line x1="10" y1="9" x2="8" y2="9"/></svg></span>
                <span>تقارير</span>
              </button>
            ` : ''}
            ${canViewField('portals') ? '<button type="button" class="clx-btn clx-btn-secondary" id="open-portals-btn">المنظومة الإلكترونية</button>' : ''}
            ${canUpload ? '<button type="button" class="clx-btn clx-btn-primary" id="client-upload-doc-btn">+ رفع مستند</button>' : ''}
            ${canEdit ? '<button type="button" class="clx-btn clx-btn-secondary" id="edit-client-btn">تعديل العميل</button>' : ''}
            ${isAdmin ? '<button type="button" class="clx-btn clx-btn-danger" id="delete-client-ws-btn">حذف العميل</button>' : ''}
          </div>
        </div>
        <div class="clx-info-grid">
          ${infoItem('اسم العميل', client.client_name)}
          ${infoItem('رقم الفصل (الملف)', client.file_number, true)}
          ${infoItem('الرقم الفرعي (داخل الفصل)', client.file_sub, true)}
          ${canViewField('tax_office') ? infoItem('المأمورية التابع لها', client.tax_office) : ''}
          ${infoItem('الكيان القانوني', formatLegalEntityLabel(client.legal_entity))}
          ${canViewField('address') ? infoItem('العنوان', client.address) : ''}
          ${canViewField('phone') ? infoItem('رقم الهاتف', client.phone, true) : ''}
          ${canViewField('phone') ? infoItem('رقم الواتساب', client.whatsapp_number, true) : ''}
          ${canViewField('phone') ? infoItem('البريد الإلكتروني للتواصل', client.contact_email, true) : ''}
          ${infoItem('المسؤول / جهة الاتصال', client.contact_person)}
          ${infoItem('النشاط', client.activity)}
          ${canViewField('tax_number') ? infoItem('التسجيل الضريبي', client.tax_number, true) : ''}
          ${canViewField('commercial_register') ? infoItem('السجل التجاري', client.commercial_register, true) : ''}
          ${canViewField('national_id') ? infoItem('الرقم القومي', client.national_id, true) : ''}
          ${infoItem('ملاحظات', client.notes)}
        </div>
      </div>
      <div class="clx-panel">
        <div class="clx-toolbar">
          <h3 style="margin:0;">ملفات العميل (${client.has_restricted_files ? 'المصرّح بها' : 'الرئيسي والفرعية'})</h3>
          <div class="clx-toolbar-group">
            ${(canAdd && !client.has_restricted_files) ? '<button type="button" class="clx-btn clx-btn-primary" id="add-subfile-btn">+ إضافة ملف فرعي</button>' : ''}
          </div>
        </div>
        <div class="clx-table-wrap">
          <table class="clx-table clx-table-grid">
            <thead><tr><th>النوع</th><th>رقم الفصل</th><th>الرقم الفرعي</th><th>الوصف</th><th>المستندات</th><th>الحالة</th>${(showFileActions && !client.has_restricted_files) ? '<th>إجراءات</th>' : ''}</tr></thead>
            <tbody>
              ${(client.files || []).length === 0 ? `<tr><td colspan="${(showFileActions && !client.has_restricted_files) ? 7 : 6}" style="text-align:center;padding:14px;">${client.has_restricted_files ? 'لا توجد ملفات مصرّح لك بالوصول إليها لهذا العميل.' : 'لا توجد ملفات مسجلة.'}</td></tr>` :
                (client.files || []).map((f) => {
                  const isPrim = Number(f.is_primary) === 1;
                  const isHid = Number(f.is_hidden) === 1;
                  const docsCount = Number(f.docs_count || 0);
                  const fileCode = `${f.file_number || ''}${f.file_sub ? '/' + f.file_sub : ''}`;
                  return `<tr>
                    <td><span class="clx-badge ${isPrim ? 'clx-badge-cyan' : 'clx-badge-amber'}">${isPrim ? 'رئيسي' : 'فرعي'}</span></td>
                    <td dir="ltr"><strong>${escapeHtml(f.file_number)}</strong></td>
                    <td dir="ltr">${escapeHtml(f.file_sub || '—')}</td>
                    <td>${escapeHtml(f.label || (isPrim ? 'الملف الأساسي' : 'ملف فرعي'))}</td>
                    <td><span class="clx-badge clx-badge-cyan">${docsCount} مستند</span></td>
                    <td>${isHid ? '<span class="clx-badge clx-badge-rose">مخفي</span>' : '<span class="clx-badge clx-badge-emerald">ظاهر</span>'}</td>
                    ${(showFileActions && !client.has_restricted_files) ? `<td>${isPrim ? '—' : `
                      <div class="clx-file-actions">
                        ${canEdit ? `<button type="button" class="clx-btn clx-btn-secondary toggle-sf-btn" data-fid="${f.id}" data-hid="${isHid ? 0 : 1}">${isHid ? 'إظهار' : 'إخفاء'}</button>` : ''}
                        ${canEdit ? `<button type="button" class="clx-btn clx-btn-primary promote-sf-btn" data-fid="${f.id}" data-code="${escapeHtml(fileCode)}">تحويل لرئيسي</button>` : ''}
                        ${canDelete ? `<button type="button" class="clx-btn clx-btn-danger delete-sf-btn" data-fid="${f.id}" data-docs="${docsCount}" data-code="${escapeHtml(fileCode)}" ${docsCount > 0 ? 'disabled title="لا يمكن حذف الملف الفرعي لوجود مستندات داخله"' : ''}>حذف</button>` : ''}
                      </div>
                    `}</td>` : ''}
                  </tr>`;
                }).join('')}
            </tbody>
          </table>
        </div>
      </div>
      ${(() => {
        const clientFiles = (client.files && client.files.length)
          ? client.files
          : (client.has_restricted_files ? [] : [{ id: 0, file_number: client.file_number, file_sub: client.file_sub, label: 'الملف الأساسي', is_primary: 1 }]);
        if (clientFiles.length === 0) {
          return '<div class="clx-panel" style="text-align:center;color:var(--clx-ink-muted);padding:18px;">لا توجد ملفات أو مجلدات مصرّح لك بالوصول إليها لهذا العميل.</div>';
        }
        const realPrimary = clientFiles.find((x) => Number(x.is_primary) === 1) || null;
        return clientFiles.map((f) => {
          const fid = Number(f.id || 0);
          const isPrim = Number(f.is_primary) === 1 || (realPrimary ? fid === Number(realPrimary.id) : fid === 0);
          const fileCode = `${f.file_number || ''}${f.file_sub ? '/' + f.file_sub : ''}`;
          const customSubLbl = (!isPrim && f.label && f.label !== 'ملف فرعي') ? ` (${f.label})` : '';
          const sectionTitle = isPrim
            ? `المجلدات الرئيسية للملف الرئيسي رقم ${fileCode}`
            : `المجلدات الرئيسية للملف الفرعي رقم ${fileCode}${customSubLbl}`;
          const sectionRoots = roots.filter((r) => {
            const rfid = Number(r.file_id || 0);
            return isPrim ? (rfid === fid || rfid === 0) : (rfid === fid);
          });
          return `
            <div class="clx-panel clx-file-folders-panel ${isPrim ? 'clx-file-panel-primary' : 'clx-file-panel-sub'}" data-file-id="${fid}">
              <div class="clx-toolbar">
                <div style="display:flex;align-items:center;gap:10px;flex-wrap:wrap;">
                  <span class="clx-badge ${isPrim ? 'clx-badge-cyan' : 'clx-badge-amber'}">${isPrim ? 'ملف رئيسي' : 'ملف فرعي'}</span>
                  <h3 style="margin:0;">${escapeHtml(sectionTitle)}</h3>
                </div>
                <div class="clx-toolbar-group">
                  ${canAdd ? `<button type="button" class="clx-btn clx-btn-primary new-file-folder-btn" data-file-id="${fid}">+ مجلد رئيسي</button>` : ''}
                  ${canAdd ? `<button type="button" class="clx-btn clx-btn-secondary restore-file-folders-btn" data-file-id="${fid}">استعادة المجلدات الافتراضية</button>` : ''}
                </div>
              </div>
              <div class="clx-folders-grid">
                ${sectionRoots.length === 0
                  ? '<div style="color:var(--clx-ink-muted);padding:10px;">لا توجد مجلدات لهذا الملف. استخدم «استعادة المجلدات الافتراضية» أو أضف مجلدًا.</div>'
                  : sectionRoots.map((fld) => folderCardHtml(fld, canDelete)).join('')}
              </div>
            </div>`;
        }).join('');
      })()}`;

    main.insertAdjacentHTML('beforeend', '<div class="clx-panel" id="client-reminders"></div>');
    void renderClientReminders(clientId);

    document.getElementById('back-to-clients').onclick = () => renderWorkspace();
    const repBtn = document.getElementById('open-reports-btn');
    if (repBtn) repBtn.onclick = () => openClientReportsView(client);
    const portBtn = document.getElementById('open-portals-btn');
    if (portBtn) portBtn.onclick = () => openPortalsView(client);
    const addSfBtn = document.getElementById('add-subfile-btn');
    if (addSfBtn) {
      addSfBtn.onclick = () => {
        openModal('إضافة ملف فرعي للعميل', `
          <div class="clx-form-grid">
            <div class="clx-field"><label>رقم الفصل (رقم الملف)</label><input id="sf-num" class="clx-input" dir="ltr" placeholder="مثال: 571" /></div>
            <div class="clx-field"><label>الرقم الفرعي (داخل الفصل)</label><input id="sf-sub" class="clx-input" dir="ltr" placeholder="مثال: 5" /></div>
            <div class="clx-field clx-col-span-2"><label>الوصف / التسمية</label><input id="sf-lbl" class="clx-input" placeholder="مثال: سيارة / فرع الإسكندرية / نشاط إضافي..." /></div>
          </div>
          <div class="clx-modal-footer"><button type="button" class="clx-btn clx-btn-primary" id="sf-save-btn">حفظ الملف الفرعي</button></div>
        `, () => {
          document.getElementById('sf-save-btn').onclick = async () => {
            const res = await callBackend('add_client_file', {
              client_id: clientId,
              file_number: document.getElementById('sf-num').value,
              file_sub: document.getElementById('sf-sub').value,
              label: document.getElementById('sf-lbl').value,
            });
            if (res && res.ok) {
              closeModal();
              showToast('تمت إضافة الملف الفرعي ومجلداته بنجاح.');
              void openClientWorkspace(clientId);
            } else {
              showToast((res && res.error) || 'تعذر إضافة الملف الفرعي.');
            }
          };
        });
      };
    }
    document.querySelectorAll('.toggle-sf-btn').forEach((b) => {
      b.onclick = async () => {
        await callBackend('toggle_file_hidden', { file_id: Number(b.getAttribute('data-fid')), hidden: b.getAttribute('data-hid') === '1' });
        void openClientWorkspace(clientId);
      };
    });
    document.querySelectorAll('.promote-sf-btn').forEach((b) => {
      b.onclick = () => {
        const fid = Number(b.getAttribute('data-fid'));
        const code = b.getAttribute('data-code') || '';
        askConfirm(
          'تحويل ملف فرعي إلى رئيسي',
          `سيتم تحويل الملف (${code}) ليصبح هو الملف الرئيسي للعميل، مع تحويل الملف الرئيسي الحالي إلى ملف فرعي والاحتفاظ بكافة المجلدات والمستندات. هل تريد المتابعة؟`,
          'تحويل لرئيسي',
          async () => {
            const res = await callBackend('promote_client_file', { client_id: clientId, file_id: fid });
            if (res && res.ok) {
              showToast(`تم تحويل الملف (${code}) إلى الملف الرئيسي بنجاح.`);
              void openClientWorkspace(clientId);
            } else {
              showToast((res && res.error) || 'تعذر تحويل الملف.');
            }
          }
        );
      };
    });
    document.querySelectorAll('.delete-sf-btn').forEach((b) => {
      b.onclick = () => {
        const fid = Number(b.getAttribute('data-fid'));
        const docs = Number(b.getAttribute('data-docs') || 0);
        const code = b.getAttribute('data-code') || '';
        if (docs > 0) {
          showToast(`لا يمكن حذف الملف الفرعي (${code}) لوجود ${docs} مستند داخله.`);
          return;
        }
        askConfirm(
          'حذف الملف الفرعي',
          `سيتم حذف الملف الفرعي (${code}) ومجلداته الفارغة نهائيًا. هل أنت متأكد؟`,
          'حذف الملف الفرعي',
          async () => {
            const res = await callBackend('delete_client_file', { client_id: clientId, file_id: fid });
            if (res && res.ok) {
              showToast(`تم حذف الملف الفرعي (${code}).`);
              void openClientWorkspace(clientId);
            } else {
              showToast((res && res.error) || 'تعذر حذف الملف الفرعي.');
            }
          }
        );
      };
    });
    const clUpBtn = document.getElementById('client-upload-doc-btn');
    if (clUpBtn) {
      clUpBtn.onclick = () => openUploadDocumentModal(client, folders, 0, () => openClientWorkspace(clientId));
    }
    const editBtn = document.getElementById('edit-client-btn');
    if (editBtn) editBtn.onclick = () => openClientModal(client);
    const delWsBtn = document.getElementById('delete-client-ws-btn');
    if (delWsBtn) {
      delWsBtn.onclick = () => askConfirm('حذف العميل نهائيًا', `سيتم حذف العميل «${client.client_name}» وجميع مجلداته ومستنداته ومواعيده نهائيًا. هل أنت متأكد؟`, 'حذف العميل', async () => {
        const res = await callBackend('delete_client', { client_id: clientId });
        if (res && res.ok) {
          showToast('تم حذف العميل.');
          void renderWorkspace();
        } else {
          showToast((res && res.error) || 'تعذر حذف العميل.');
        }
      });
    }
    document.querySelectorAll('.new-file-folder-btn').forEach((btn) => {
      btn.onclick = () => {
        const fid = Number(btn.getAttribute('data-file-id') || 0);
        openNameModal('مجلد رئيسي جديد', 'اسم المجلد', '', 'إنشاء', async (name) => {
          const res = await callBackend('add_folder', { client_id: clientId, parent_id: 0, file_id: fid, folder_name: name });
          if (!res.ok) showToast(res.error || 'تعذر إنشاء المجلد.');
          void openClientWorkspace(clientId);
        });
      };
    });
    document.querySelectorAll('.restore-file-folders-btn').forEach((btn) => {
      btn.onclick = async () => {
        const fid = Number(btn.getAttribute('data-file-id') || 0);
        await callBackend('restore_default_folders', { client_id: clientId, file_id: fid });
        showToast('تمت استعادة المجلدات الافتراضية لهذا الملف.');
        void openClientWorkspace(clientId);
      };
    });
    document.querySelectorAll('.clx-folder-card').forEach((card) => {
      card.onclick = () => openFolderView(client, Number(card.getAttribute('data-fid')));
    });
    bindFolderDelete(() => openClientWorkspace(clientId));
  }

  async function openFolderView(client, folderId) {
    const fl = await callBackend('list_folders', { client_id: client.id });
    const all = fl.folders || [];
    const folder = all.find((f) => Number(f.id) === folderId);
    if (!folder) { void openClientWorkspace(client.id); return; }

    const chain = [];
    let cur = folder;
    for (let guard = 0; cur && guard < 16; guard += 1) {
      chain.unshift(cur);
      cur = cur.parent_id ? all.find((f) => Number(f.id) === Number(cur.parent_id)) : null;
    }
    const ownerFileId = Number((chain[0] && chain[0].file_id) || folder.file_id || 0);
    const ownerFile = (client.files || []).find((f) => Number(f.id) === ownerFileId)
      || (client.files || []).find((f) => Number(f.is_primary) === 1)
      || null;
    const fileTag = (ownerFile && (client.files || []).length > 1)
      ? `${Number(ownerFile.is_primary) === 1 ? 'الملف الرئيسي' : 'الملف الفرعي'} ${ownerFile.file_number}${ownerFile.file_sub ? '/' + ownerFile.file_sub : ''}`
      : '';
    const subs = all.filter((f) => Number(f.parent_id) === folderId);
    const docsRes = await callBackend('list_documents', { client_id: client.id, folder_id: folderId });
    const docs = docsRes.documents || [];
    const main = document.getElementById('workspace-main');
    const canDelete = perm('can_delete');
    const canAdd = perm('can_add');
    const canUpload = perm('can_upload');
    const canEdit = perm('can_edit');
    const goBack = () => {
      if (folder.parent_id) void openFolderView(client, Number(folder.parent_id));
      else void openClientWorkspace(client.id);
    };

    main.innerHTML = `
      <div class="clx-panel">
        <div class="clx-toolbar">
          <div><h2 style="margin:0;">${escapeHtml(client.client_name)}${fileTag ? ` › ${escapeHtml(fileTag)}` : ''} › ${chain.map((f) => escapeHtml(f.folder_name)).join(' › ')}</h2></div>
          <div class="clx-toolbar-group">
            <button type="button" class="clx-btn clx-btn-secondary" id="back-client-btn">رجوع</button>
            ${canAdd ? '<button type="button" class="clx-btn clx-btn-secondary" id="new-sub-btn">+ مجلد فرعي</button>' : ''}
            ${canEdit ? '<button type="button" class="clx-btn clx-btn-secondary" id="rename-folder-btn">تغيير الاسم</button>' : ''}
            ${canDelete ? '<button type="button" class="clx-btn clx-btn-danger" id="delete-folder-btn">حذف المجلد</button>' : ''}
            ${canUpload ? '<button type="button" class="clx-btn clx-btn-primary" id="upload-docs-btn">+ رفع مستندات</button>' : ''}
          </div>
        </div>
        ${subs.length ? `<div class="clx-folders-grid" style="margin-bottom:18px;">${subs.map((f) => folderCardHtml(f, canDelete)).join('')}</div>` : ''}
        <div class="clx-table-wrap">
          <table class="clx-table clx-table-grid">
            <thead><tr><th class="clx-cell-name">اسم المستند</th><th>تاريخ المستند</th><th>تاريخ الرفع</th><th>إجراءات</th></tr></thead>
            <tbody>
              ${docs.length === 0 ? '<tr><td colspan="4" style="text-align:center;padding:24px;">لا توجد مستندات في هذا المجلد.</td></tr>' :
                docs.map((d) => `
                  <tr>
                    <td class="clx-cell-name"><strong>${escapeHtml(d.doc_title)}</strong></td>
                    <td dir="ltr">${escapeHtml(d.doc_date || d.doc_year)}</td>
                    <td dir="ltr">${escapeHtml(d.uploaded_at)}</td>
                    <td>
                      <button type="button" class="clx-btn clx-btn-secondary doc-open-btn" data-id="${d.id}">فتح</button>
                      <button type="button" class="clx-btn clx-btn-secondary doc-print-btn" data-id="${d.id}">طباعة</button>
                      <button type="button" class="clx-btn clx-btn-secondary doc-share-btn" data-id="${d.id}" title="مشاركة المستند مع العميل"><span class="clx-ico"><svg viewBox="0 0 24 24"><circle cx="18" cy="5" r="3"/><circle cx="6" cy="12" r="3"/><circle cx="18" cy="19" r="3"/><line x1="8.6" y1="13.5" x2="15.4" y2="17.5"/><line x1="15.4" y1="6.5" x2="8.6" y2="10.5"/></svg></span></button>
                      ${canEdit ? `<button type="button" class="clx-btn clx-btn-secondary doc-edit-btn" data-id="${d.id}">تعديل</button>` : ''}
                      ${canDelete ? `<button type="button" class="clx-btn clx-btn-danger doc-del-btn" data-id="${d.id}" data-title="${escapeHtml(d.doc_title)}">حذف</button>` : ''}
                    </td>
                  </tr>
                `).join('')}
            </tbody>
          </table>
        </div>
      </div>`;

    document.getElementById('back-client-btn').onclick = goBack;
    const refresh = () => openFolderView(client, folderId);
    const newSub = document.getElementById('new-sub-btn');
    if (newSub) {
      newSub.onclick = () => openNameModal('مجلد فرعي جديد', 'اسم المجلد الفرعي', '', 'إنشاء', async (name) => {
        const res = await callBackend('add_folder', { client_id: client.id, parent_id: folderId, file_id: ownerFileId, folder_name: name });
        if (!res.ok) showToast(res.error || 'تعذر إنشاء المجلد.');
        void refresh();
      });
    }
    const renameBtn = document.getElementById('rename-folder-btn');
    if (renameBtn) {
      renameBtn.onclick = () => openNameModal('تغيير اسم المجلد', 'الاسم الجديد', folder.folder_name, 'حفظ', async (name) => {
        await callBackend('rename_folder', { folder_id: folderId, folder_name: name });
        void refresh();
      });
    }
    const delFolder = document.getElementById('delete-folder-btn');
    if (delFolder) {
      delFolder.onclick = () => askConfirm('حذف مجلد', `سيتم حذف المجلد «${folder.folder_name}» وكل مجلداته الفرعية الفارغة. هل أنت متأكد؟`, 'حذف', async () => {
        const res = await callBackend('delete_folder', { folder_id: folderId });
        if (res && res.ok) { showToast('تم حذف المجلد.'); goBack(); }
        else showToast((res && res.error) || 'تعذر حذف المجلد.');
      });
    }
    const upBtn = document.getElementById('upload-docs-btn');
    if (upBtn) {
      upBtn.onclick = () => openUploadDocumentModal(client, all, folderId, refresh);
    }
    document.querySelectorAll('.clx-folder-card').forEach((card) => {
      card.onclick = () => openFolderView(client, Number(card.getAttribute('data-fid')));
    });
    bindFolderDelete(refresh);
    document.querySelectorAll('.doc-open-btn').forEach((b) => {
      b.onclick = () => openDocument(Number(b.getAttribute('data-id')));
    });
    document.querySelectorAll('.doc-share-btn').forEach((b) => {
      b.onclick = () => openShareModal({ client, doc: docs.find((d) => Number(d.id) === Number(b.getAttribute('data-id'))) || null });
    });
    document.querySelectorAll('.doc-print-btn').forEach((b) => {
      b.onclick = () => openPrintDialog(Number(b.getAttribute('data-id')));
    });
    document.querySelectorAll('.doc-edit-btn').forEach((b) => {
      b.onclick = () => {
        const docId = Number(b.getAttribute('data-id'));
        const docObj = docs.find((x) => Number(x.id) === docId);
        if (docObj) openEditDocumentModal(client, docObj, all, refresh);
      };
    });
    document.querySelectorAll('.doc-del-btn').forEach((b) => {
      b.onclick = () => {
        const docId = Number(b.getAttribute('data-id'));
        const docTitle = b.getAttribute('data-title') || '';
        askConfirm('نقل إلى سلة المهملات', `سيتم نقل المستند «${docTitle}» إلى سلة المهملات والاحتفاظ به لمدة 90 يومًا قبل الحذف التلقائي (أو إفراغ السلة من المدير العام). هل تريد المتابعة؟`, 'نقل للسلة', async () => {
          await callBackend('delete_document', { doc_id: docId });
          showToast('تم نقل المستند إلى سلة المهملات (يُحفظ 90 يومًا).');
          void refresh();
        });
      };
    });
  }

  const PORTAL_DEFS = [
    { key: 'tax', label: 'منظومة الضرائب العامة' },
    { key: 'sab', label: 'منظومة الساب' },
    { key: 'einvoice', label: 'منظومة الفاتورة الإلكترونية' },
  ];

  async function copyText(text) {
    try {
      await navigator.clipboard.writeText(text);
      showToast('تم النسخ.');
      return;
    } catch (e) { /* fall through */ }
    const ta = document.createElement('textarea');
    ta.value = text;
    document.body.appendChild(ta);
    ta.select();
    try { document.execCommand('copy'); showToast('تم النسخ.'); } catch (e) { showToast('تعذر النسخ.'); }
    ta.remove();
  }

  function portalField(id, label, value, secret, ltr) {
    return `
      <div class="clx-field clx-col-span-2">
        <label for="${id}">${escapeHtml(label)}</label>
        <div style="display:flex;gap:6px;">
          <input id="${id}" class="clx-input" ${ltr ? 'dir="ltr"' : ''} type="${secret ? 'password' : 'text'}" autocomplete="off" value="${escapeHtml(value)}" />
          ${secret ? `<button type="button" class="clx-btn clx-btn-secondary" data-toggle="${id}">إظهار</button>` : ''}
          <button type="button" class="clx-btn clx-btn-secondary" data-copy="${id}">نسخ</button>
        </div>
      </div>`;
  }

  function openPortalModal(client, def, existing, onSaved) {
    const e = existing || {};
    openModal(def.label, `
      <div class="clx-form-grid">
        ${portalField('pm-user', 'اسم المستخدم', e.portal_user || '', false, true)}
        ${portalField('pm-pass', 'كلمة السر', e.portal_password || '', true, true)}
        ${portalField('pm-mail', 'البريد الإلكتروني', e.gmail_email || '', false, true)}
        ${portalField('pm-mailpass', 'كلمة سر البريد الإلكتروني', e.gmail_password || '', true, true)}
      </div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="pm-save">حفظ البيانات</button>
      </div>
    `, () => {
      document.querySelectorAll('[data-toggle]').forEach((b) => {
        b.onclick = () => {
          const inp = document.getElementById(b.getAttribute('data-toggle'));
          const show = inp.type === 'password';
          inp.type = show ? 'text' : 'password';
          b.textContent = show ? 'إخفاء' : 'إظهار';
        };
      });
      document.querySelectorAll('[data-copy]').forEach((b) => {
        b.onclick = () => copyText(document.getElementById(b.getAttribute('data-copy')).value);
      });
      document.getElementById('pm-save').onclick = async () => {
        const res = await callBackend('save_portal', {
          client_id: client.id,
          portal_key: def.key,
          portal_user: document.getElementById('pm-user').value,
          portal_password: document.getElementById('pm-pass').value,
          gmail_email: document.getElementById('pm-mail').value,
          gmail_password: document.getElementById('pm-mailpass').value,
        });
        if (res && res.ok) {
          closeModal();
          showToast('تم حفظ بيانات المنظومة.');
          onSaved();
        } else {
          showToast((res && res.error) || 'تعذر الحفظ.');
        }
      };
    });
  }

  const REPORT_CATEGORIES = [
    {
      key: 'tax',
      label: 'تقارير الضرائب',
      desc: 'متابعة المأمورية والفحص الضريبي والإقرارات وما تم من إجراءات',
      badge: 'clx-badge-cyan',
      icon: '<svg viewBox="0 0 24 24"><path d="M12 2v20"/><path d="M17 5H9.5a3.5 3.5 0 0 0 0 7h5a3.5 3.5 0 0 1 0 7H6"/></svg>',
    },
    {
      key: 'register',
      label: 'تقارير السجل',
      desc: 'تسجيل وتجديد وتعديل بيانات السجل التجاري والمتابعة',
      badge: 'clx-badge-emerald',
      icon: '<svg viewBox="0 0 24 24"><rect x="3" y="4" width="18" height="16" rx="2"/><path d="M7 8h10"/><path d="M7 12h10"/><path d="M7 16h6"/></svg>',
    },
    {
      key: 'chamber',
      label: 'تقارير الغرفة',
      desc: 'شهادات واشتراكات الغرفة التجارية والمزاولة',
      badge: 'clx-badge-amber',
      icon: '<svg viewBox="0 0 24 24"><path d="M3 21h18"/><path d="M5 21V7l8-4v18"/><path d="M19 21V11l-6-4"/><path d="M9 9v.01"/><path d="M9 12v.01"/><path d="M9 15v.01"/></svg>',
    },
    {
      key: 'insurance',
      label: 'تقارير التأمينات',
      desc: 'استمارات التأمينات الاجتماعية والمعاينات والموقف التأميني',
      badge: 'clx-badge-cyan',
      icon: '<svg viewBox="0 0 24 24"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/></svg>',
    },
    {
      key: 'inventory',
      label: 'تقارير الحصر',
      desc: 'محاضر الحصر والمعاينة الميدانية وملاحظات المندوب',
      badge: 'clx-badge-rose',
      icon: '<svg viewBox="0 0 24 24"><path d="M9 5H7a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V7a2 2 0 0 0-2-2h-2"/><rect x="9" y="3" width="6" height="4" rx="1"/><path d="m9 14 2 2 4-4"/></svg>',
    },
  ];

  async function openClientReportsView(client) {
    const r = await callBackend('list_client_reports', { client_id: client.id, category: '' });
    const summary = (r && r.summary) || {};
    const main = document.getElementById('workspace-main');
    main.innerHTML = `
      <div class="clx-panel">
        <div class="clx-toolbar">
          <div>
            <h2 style="margin:0;">تقارير العميل › ${escapeHtml(client.client_name)}</h2>
            <div style="font-size:12px;color:var(--clx-ink-muted);margin-top:4px;">اختر نوع التقرير لفتح صفحته وتسجيل ما تم، ويظهر اسم المستخدم وتاريخ الإضافة تلقائيًا على كل قسم.</div>
          </div>
          <button type="button" class="clx-btn clx-btn-secondary" id="reports-back-client">رجوع لملف العميل</button>
        </div>
        <div class="clx-reports-grid">
          ${REPORT_CATEGORIES.map((cat) => {
            const s = summary[cat.key] || { count: 0 };
            const count = Number(s.count || 0);
            const hasAny = count > 0;
            return `
              <div class="clx-report-card" data-cat="${cat.key}">
                <div class="clx-report-card-head">
                  <div class="clx-report-ico">${cat.icon}</div>
                  <div>
                    <div style="font-weight:800;font-size:15px;">${escapeHtml(cat.label)}</div>
                    <span class="clx-badge ${hasAny ? cat.badge : 'clx-badge-amber'}">${hasAny ? `${count} تقرير مسجّل` : 'لا توجد تقارير بعد'}</span>
                  </div>
                </div>
                <div style="font-size:12px;color:var(--clx-ink-muted);line-height:1.6;">${escapeHtml(cat.desc)}</div>
                ${hasAny ? `
                  <div class="clx-report-meta-box">
                    <div class="clx-report-meta-row">
                      <span>المسجّل:</span>
                      <strong dir="ltr">${escapeHtml(s.latest_created_by || '—')}</strong>
                    </div>
                    <div class="clx-report-meta-row">
                      <span>تاريخ الإضافة:</span>
                      <strong dir="ltr">${escapeHtml(s.latest_created_at || '—')}</strong>
                    </div>
                    ${s.latest_title || s.latest_preview ? `<div class="clx-report-meta-preview">${escapeHtml(s.latest_title || s.latest_preview)}</div>` : ''}
                  </div>
                ` : '<div class="clx-report-meta-empty">اضغط هنا لكتابة وحفظ أول تقرير</div>'}
              </div>`;
          }).join('')}
        </div>
      </div>`;

    document.getElementById('reports-back-client').onclick = () => openClientWorkspace(client.id);
    document.querySelectorAll('.clx-report-card').forEach((card) => {
      card.onclick = () => {
        const def = REPORT_CATEGORIES.find((c) => c.key === card.getAttribute('data-cat'));
        if (def) void openReportCategoryPage(client, def);
      };
    });
  }

  function buildReportsPrintableHtml(client, def, reportsList, numbers = null, totalCount = null) {
    return `
      <div class="clx-pdf-header">
        <div>
          <h2 style="margin:0 0 4px;">${escapeHtml(def.label)} — ${escapeHtml(client.client_name)}</h2>
          <div style="font-size:12px;color:#475569;">رقم الملف: ${escapeHtml(client.file_number || '')}${client.file_sub ? '/' + escapeHtml(client.file_sub) : ''} · ${totalCount && totalCount !== reportsList.length ? `التقارير المطبوعة: ${reportsList.length} من ${totalCount}` : `إجمالي التقارير: ${reportsList.length}`}</div>
        </div>
        <div style="font-size:12px;color:#475569;" dir="ltr">${escapeHtml(new Date().toISOString().slice(0, 10))}</div>
      </div>
      <div style="display:flex;flex-direction:column;gap:14px;">
        ${reportsList.map((rep, idx) => `
          <div style="border:1px solid #cbd5e1;border-right:4px solid #0284c7;border-radius:8px;padding:12px 14px;background:#ffffff;page-break-inside:avoid;">
            <div style="display:flex;justify-content:space-between;align-items:center;gap:10px;border-bottom:1px solid #e2e8f0;padding-bottom:6px;margin-bottom:8px;">
              <strong style="font-size:13.5px;color:#0b2247;">${numbers ? numbers[idx] : idx + 1}. ${escapeHtml(rep.report_title || def.label)}</strong>
              <span style="font-size:11px;color:#475569;" dir="ltr">${escapeHtml(rep.created_by || '')} · ${escapeHtml(rep.created_at || '')}</span>
            </div>
            <div style="font-size:12.5px;line-height:1.75;white-space:pre-wrap;color:#0f172a;">${escapeHtml(rep.report_body || '')}</div>
          </div>
        `).join('')}
      </div>`;
  }

  async function openReportCategoryPage(client, def, editingReport = null) {
    const r = await callBackend('list_client_reports', { client_id: client.id, category: def.key });
    const reports = (r && r.reports) || [];
    const canDelete = perm('can_delete');
    const isAdmin = state.user?.role === 'admin';
    const main = document.getElementById('workspace-main');
    const isEdit = Boolean(editingReport);

    main.innerHTML = `
      <div class="clx-panel">
        <div class="clx-toolbar">
          <div>
            <h2 style="margin:0;">${escapeHtml(client.client_name)} › تقارير › ${escapeHtml(def.label)}</h2>
            <div style="font-size:12px;color:var(--clx-ink-muted);margin-top:4px;">${escapeHtml(def.desc)}</div>
          </div>
          <div class="clx-toolbar-group">
            ${reports.length > 0 ? '<button type="button" class="clx-btn clx-btn-primary" id="print-all-reports-btn">طباعة كل التقارير</button>' : ''}
            ${reports.length > 0 ? '<button type="button" class="clx-btn clx-btn-emerald" id="print-selected-reports-btn" disabled>طباعة المحدد (0)</button>' : ''}
            ${reports.length > 1 ? '<button type="button" class="clx-btn clx-btn-secondary hidden" id="share-selected-reports-btn" title="مشاركة التقارير المحددة مع العميل"><span class="clx-ico"><svg viewBox="0 0 24 24"><circle cx="18" cy="5" r="3"/><circle cx="6" cy="12" r="3"/><circle cx="18" cy="19" r="3"/><line x1="8.6" y1="13.5" x2="15.4" y2="17.5"/><line x1="15.4" y1="6.5" x2="8.6" y2="10.5"/></svg></span><span id="share-selected-label">مشاركة المحدد (0)</span></button>' : ''}
            <button type="button" class="clx-btn clx-btn-secondary" id="cat-back-reports">رجوع لأقسام التقارير</button>
            <button type="button" class="clx-btn clx-btn-secondary" id="cat-back-client">رجوع لملف العميل</button>
          </div>
        </div>

        <div class="clx-report-editor">
          <div style="display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:8px;margin-bottom:10px;">
            <h3 style="margin:0;">${isEdit ? 'تعديل التقرير' : 'تسجيل تقرير جديد — اكتب ما حدث'}</h3>
            <span class="clx-badge clx-badge-cyan">المستخدم المسجّل: <strong dir="ltr">${escapeHtml(state.user?.username || '')}</strong></span>
          </div>
          <div class="clx-field">
            <label for="cr-title">عنوان / موضوع مختصر (اختياري)</label>
            <input id="cr-title" class="clx-input" placeholder="مثال: حضور جلسة فحص / تجديد السجل / معاينة الحصر..." value="${escapeHtml(editingReport?.report_title || '')}" />
          </div>
          <div class="clx-field">
            <label for="cr-body">تفاصيل ما حدث</label>
            <textarea id="cr-body" class="clx-textarea" rows="6" placeholder="اكتب هنا كل التفاصيل والخطوات التي تمت وما تم الاتفاق عليه...">${escapeHtml(editingReport?.report_body || '')}</textarea>
          </div>
          <div id="cr-err" class="clx-error-banner hidden"></div>
          <div style="display:flex;align-items:center;justify-content:flex-end;gap:10px;">
            ${isEdit ? '<button type="button" class="clx-btn clx-btn-secondary" id="cr-cancel-edit">إلغاء التعديل</button>' : ''}
            <button type="button" class="clx-btn clx-btn-primary" id="cr-save-btn">${isEdit ? 'حفظ التعديلات' : 'حفظ التقرير'}</button>
          </div>
        </div>
      </div>

      <div class="clx-panel">
        <div class="clx-toolbar">
          <h3 style="margin:0;">التقارير المحفوظة (${reports.length})</h3>
          ${reports.length > 1 ? '<label class="clx-check-label" style="font-size:12.5px;"><input type="checkbox" id="cr-sel-all" /> <span>تحديد الكل للطباعة</span></label>' : ''}
        </div>
        ${reports.length === 0
          ? '<div style="padding:18px;text-align:center;color:var(--clx-ink-muted);">لا توجد تقارير مسجّلة في هذا القسم حتى الآن.</div>'
          : `<div class="clx-report-entries">
              ${reports.map((rep, repIdx) => {
                const mayEditThis = isAdmin || (state.user && rep.created_by === state.user.username);
                return `
                  <div class="clx-report-entry">
                    <div class="clx-report-entry-head">
                      <div style="display:flex;gap:10px;align-items:flex-start;">
                        <label class="clx-report-sel" title="تحديد هذا التقرير للطباعة"><input type="checkbox" class="cr-sel-chk" value="${rep.id}" /></label>
                        <div>
                        <strong style="font-size:14px;"><span class="clx-report-no" dir="ltr">${repIdx + 1}</span> ${escapeHtml(rep.report_title || def.label)}</strong>
                        <div class="clx-report-entry-meta">
                          <span>بواسطة: <strong dir="ltr">${escapeHtml(rep.created_by || '—')}</strong></span>
                          <span>·</span>
                          <span>تاريخ الإضافة: <strong dir="ltr">${escapeHtml(rep.created_at || '—')}</strong></span>
                          ${rep.updated_at ? `<span>· تعديل (<span dir="ltr">${escapeHtml(rep.updated_by)}</span> في <span dir="ltr">${escapeHtml(rep.updated_at)}</span>)</span>` : ''}
                        </div>
                        </div>
                      </div>
                      <div class="clx-toolbar-group">
                        <button type="button" class="clx-btn clx-btn-secondary cr-print-btn" data-id="${rep.id}" style="padding:5px 11px;font-size:12px;">طباعة</button>
                        <button type="button" class="clx-btn clx-btn-secondary cr-share-btn" data-id="${rep.id}" title="مشاركة التقرير مع العميل" style="padding:5px 11px;font-size:12px;"><span class="clx-ico"><svg viewBox="0 0 24 24"><circle cx="18" cy="5" r="3"/><circle cx="6" cy="12" r="3"/><circle cx="18" cy="19" r="3"/><line x1="8.6" y1="13.5" x2="15.4" y2="17.5"/><line x1="15.4" y1="6.5" x2="8.6" y2="10.5"/></svg></span></button>
                        ${mayEditThis
                          ? `<button type="button" class="clx-btn clx-btn-secondary cr-edit-btn" data-id="${rep.id}" style="padding:5px 11px;font-size:12px;">تعديل</button>`
                          : '<span class="clx-badge clx-badge-amber" title="التعديل مسموح فقط لكاتب التقرير أو المدير العام">للكاتب أو المدير العام فقط</span>'}
                        ${canDelete ? `<button type="button" class="clx-btn clx-btn-danger cr-del-btn" data-id="${rep.id}" style="padding:5px 11px;font-size:12px;">حذف</button>` : ''}
                      </div>
                    </div>
                    <div class="clx-report-entry-body">${escapeHtml(rep.report_body || '')}</div>
                  </div>`;
              }).join('')}
            </div>`}
      </div>`;

    document.getElementById('cat-back-reports').onclick = () => openClientReportsView(client);
    document.getElementById('cat-back-client').onclick = () => openClientWorkspace(client.id);

    const printAllBtn = document.getElementById('print-all-reports-btn');
    if (printAllBtn) {
      printAllBtn.onclick = () => openPrintPreviewModal({
        title: `عرض للطباعة — ${def.label}`,
        defaultOrientation: 'portrait',
        htmlBuilder: () => buildReportsPrintableHtml(client, def, reports),
      });
    }

    const printSelBtn = document.getElementById('print-selected-reports-btn');
    const shareSelBtn = document.getElementById('share-selected-reports-btn');
    const selAllChk = document.getElementById('cr-sel-all');
    const selChks = () => Array.from(document.querySelectorAll('.cr-sel-chk'));
    const syncReportSelection = () => {
      const n = selChks().filter((c) => c.checked).length;
      if (printSelBtn) {
        printSelBtn.disabled = n === 0;
        printSelBtn.textContent = `طباعة المحدد (${n})`;
      }
      if (shareSelBtn) {
        // The share icon appears once more than one report is ticked (a single report has its own icon).
        shareSelBtn.classList.toggle('hidden', n < 2);
        const lbl = document.getElementById('share-selected-label');
        if (lbl) lbl.textContent = `مشاركة المحدد (${n})`;
      }
      if (selAllChk) {
        const all = selChks();
        selAllChk.checked = all.length > 0 && all.every((c) => c.checked);
      }
    };
    selChks().forEach((c) => { c.onchange = syncReportSelection; });
    if (selAllChk) {
      selAllChk.onchange = () => {
        selChks().forEach((c) => { c.checked = selAllChk.checked; });
        syncReportSelection();
      };
    }
    if (shareSelBtn) {
      shareSelBtn.onclick = () => {
        const picked = new Set(selChks().filter((c) => c.checked).map((c) => Number(c.value)));
        const chosen = [];
        const numbers = [];
        reports.forEach((rep, i) => {
          if (picked.has(Number(rep.id))) { chosen.push(rep); numbers.push(i + 1); }
        });
        if (chosen.length < 2) return;
        openShareModal({ client, def, reports: chosen, numbers, totalCount: reports.length });
      };
    }
    if (printSelBtn) {
      printSelBtn.onclick = () => {
        const picked = new Set(selChks().filter((c) => c.checked).map((c) => Number(c.value)));
        const chosen = [];
        const numbers = [];
        reports.forEach((rep, i) => {
          if (picked.has(Number(rep.id))) { chosen.push(rep); numbers.push(i + 1); }
        });
        if (!chosen.length) return;
        openPrintPreviewModal({
          title: `عرض للطباعة — ${def.label} (المحدد: ${numbers.join('، ')})`,
          defaultOrientation: 'portrait',
          htmlBuilder: () => buildReportsPrintableHtml(client, def, chosen, numbers, reports.length),
        });
      };
    }

    document.querySelectorAll('.cr-share-btn').forEach((btn) => {
      btn.onclick = () => {
        const target = reports.find((x) => Number(x.id) === Number(btn.getAttribute('data-id')));
        if (target) openShareModal({ client, report: target, def });
      };
    });

    document.querySelectorAll('.cr-print-btn').forEach((btn) => {
      btn.onclick = () => {
        const rid = Number(btn.getAttribute('data-id'));
        const target = reports.find((x) => Number(x.id) === rid);
        if (target) {
          openPrintPreviewModal({
            title: `طباعة التقرير — ${target.report_title || def.label}`,
            defaultOrientation: 'portrait',
            htmlBuilder: () => buildReportsPrintableHtml(client, def, [target]),
          });
        }
      };
    });

    const cancelEditBtn = document.getElementById('cr-cancel-edit');
    if (cancelEditBtn) {
      cancelEditBtn.onclick = () => openReportCategoryPage(client, def, null);
    }

    document.getElementById('cr-save-btn').onclick = async () => {
      const errBox = document.getElementById('cr-err');
      errBox.classList.add('hidden');
      const title = document.getElementById('cr-title').value.trim();
      const body = document.getElementById('cr-body').value.trim();
      if (!body) {
        errBox.textContent = 'اكتب تفاصيل ما حدث في التقرير قبل الحفظ.';
        errBox.classList.remove('hidden');
        return;
      }
      const res = isEdit
        ? await callBackend('update_client_report', { report_id: editingReport.id, report_title: title, report_body: body })
        : await callBackend('add_client_report', { client_id: client.id, category: def.key, report_title: title, report_body: body });

      if (res && res.ok) {
        showToast(isEdit ? 'تم حفظ تعديلات التقرير.' : 'تم حفظ التقرير بنجاح.');
        void openReportCategoryPage(client, def, null);
      } else {
        errBox.textContent = (res && res.error) || 'تعذر حفظ التقرير.';
        errBox.classList.remove('hidden');
      }
    };

    document.querySelectorAll('.cr-edit-btn').forEach((btn) => {
      btn.onclick = () => {
        const rid = Number(btn.getAttribute('data-id'));
        const target = reports.find((x) => Number(x.id) === rid);
        if (target) void openReportCategoryPage(client, def, target);
      };
    });

    document.querySelectorAll('.cr-del-btn').forEach((btn) => {
      btn.onclick = () => {
        const rid = Number(btn.getAttribute('data-id'));
        askConfirm('حذف التقرير', 'هل تريد حذف هذا التقرير نهائيًا؟', 'حذف التقرير', async () => {
          const res = await callBackend('delete_client_report', { report_id: rid });
          if (res && res.ok) {
            showToast('تم حذف التقرير.');
            void openReportCategoryPage(client, def, null);
          } else {
            showToast((res && res.error) || 'تعذر حذف التقرير.');
          }
        });
      };
    });
  }

  async function openPortalsView(client) {
    const r = await callBackend('list_portals', { client_id: client.id });
    const saved = {};
    (r.portals || []).forEach((x) => { saved[x.portal_key] = x; });
    const main = document.getElementById('workspace-main');
    main.innerHTML = `
      <div class="clx-panel">
        <div class="clx-toolbar">
          <h2 style="margin:0;">المنظومة الإلكترونية › ${escapeHtml(client.client_name)}</h2>
          <button type="button" class="clx-btn clx-btn-secondary" id="portals-back">رجوع</button>
        </div>
        <div class="clx-folders-grid">
          ${PORTAL_DEFS.map((d) => {
            const x = saved[d.key];
            const filled = x && (x.portal_user || x.portal_password || x.gmail_email || x.gmail_password);
            return `
              <div class="clx-folder-card portal-card" data-key="${d.key}">
                <div class="clx-ico-license" style="width:44px;height:44px;">
                  <span class="clx-ico" style="width:22px;height:22px;"><svg viewBox="0 0 24 24"><rect x="3" y="11" width="18" height="11" rx="2"/><path d="M7 11V7a5 5 0 0 1 10 0v4"/></svg></span>
                </div>
                <div style="font-weight:700;">${escapeHtml(d.label)}</div>
                <span class="clx-badge ${filled ? 'clx-badge-emerald' : 'clx-badge-amber'}" style="align-self:flex-start;">${filled ? 'البيانات محفوظة' : 'لم تُسجَّل بيانات'}</span>
              </div>`;
          }).join('')}
        </div>
      </div>`;
    document.getElementById('portals-back').onclick = () => openClientWorkspace(client.id);
    document.querySelectorAll('.portal-card').forEach((card) => {
      card.onclick = () => {
        const def = PORTAL_DEFS.find((d) => d.key === card.getAttribute('data-key'));
        openPortalModal(client, def, saved[def.key], () => openPortalsView(client));
      };
    });
  }

  function renderNotifDrawer() {
    const badge = document.getElementById('notif-badge');
    const listEl = document.getElementById('clx-notif-list');
    if (badge) {
      if (state.unreadNotifications > 0) {
        badge.textContent = state.unreadNotifications > 99 ? '99+' : String(state.unreadNotifications);
        badge.classList.remove('hidden');
      } else {
        badge.classList.add('hidden');
      }
    }
    if (!listEl) return;
    if (state.notifications.length === 0) {
      listEl.innerHTML = '<div class="clx-notif-empty">لا توجد إشعارات تعديلات أو ملفات مرفوعة حتى الآن.</div>';
      return;
    }
    listEl.innerHTML = state.notifications.map((n) => `
      <div class="clx-notif-item ${n.unread ? 'clx-notif-item-unread' : ''}">
        <div class="clx-notif-item-head">
          <strong>${escapeHtml(n.action || 'تحديث')}</strong>
          <span style="color:var(--clx-ink-muted);" dir="ltr">${escapeHtml(n.username || '')} · ${escapeHtml((n.ts || '').slice(11, 16) || n.ts || '')}</span>
        </div>
        <div class="clx-notif-item-body">${escapeHtml(n.details || '')}</div>
      </div>
    `).join('');
  }

  function setNotifDrawerOpen(open) {
    state.notifDrawerOpen = Boolean(open);
    const drawer = document.getElementById('clx-notif-drawer');
    if (drawer) drawer.classList.toggle('hidden', !state.notifDrawerOpen);
    if (state.notifDrawerOpen) {
      state.unreadNotifications = 0;
      state.notifications.forEach((x) => { x.unread = false; });
      renderNotifDrawer();
    }
  }

  function pushLiveNotifPopup(item) {
    const stack = document.getElementById('clx-live-notif-stack');
    if (!stack) return;
    const card = document.createElement('div');
    card.className = 'clx-live-notif-card';
    card.innerHTML = `
      <div style="display:flex;justify-content:space-between;align-items:center;gap:8px;font-size:12px;margin-bottom:3px;">
        <strong style="color:var(--clx-cyan-strong);">${escapeHtml(item.action || 'تحديث جديد')}</strong>
        <span dir="ltr" style="color:var(--clx-ink-muted);">${escapeHtml(item.username || '')}</span>
      </div>
      <div style="font-size:12.5px;line-height:1.5;">${escapeHtml(item.details || '')}</div>`;
    card.onclick = () => {
      card.remove();
      setNotifDrawerOpen(true);
    };
    stack.prepend(card);
    while (stack.children.length > 4) {
      stack.lastElementChild.remove();
    }
    window.setTimeout(() => {
      if (card.parentElement) card.remove();
    }, 6500);
  }

  function stopLiveSyncLoop() {
    if (liveSyncTimer) {
      window.clearInterval(liveSyncTimer);
      liveSyncTimer = 0;
    }
    const stack = document.getElementById('clx-live-notif-stack');
    if (stack) stack.innerHTML = '';
    setNotifDrawerOpen(false);
  }

  async function runLiveSyncTick() {
    if (!state.user) return;
    const hb = await callBackend('heartbeat', {});
    if (!hb || !hb.ok) return;
    if (hb.exists === false || hb.active === false) {
      stopLiveSyncLoop();
      state.user = null;
      document.getElementById('app-shell').classList.add('hidden');
      document.getElementById('login-view').classList.remove('hidden');
      showToast('تم إيقاف الحساب من قِبل المدير العام.');
      return;
    }
    const srvAud = Number(hb.latest_audit_id || 0);
    if (srvAud > state.latestAuditId) {
      const pr = await callBackend('poll_notifications', { since_id: state.latestAuditId });
      if (pr && pr.ok) {
        const items = pr.notifications || [];
        state.latestAuditId = Math.max(state.latestAuditId, Number(pr.latest_id || srvAud));
        if (items.length > 0) {
          const existingIds = new Set(state.notifications.map((x) => Number(x.id)));
          let added = 0;
          items.forEach((n) => {
            if (existingIds.has(Number(n.id))) return;
            const entry = { ...n, unread: !state.notifDrawerOpen };
            state.notifications.unshift(entry);
            if (!state.notifDrawerOpen) state.unreadNotifications += 1;
            added += 1;
            pushLiveNotifPopup(entry);
            if (document.hidden) {
              void callBackend('show_tray_balloon', {
                title: n.action || 'تحديث CLIENIX',
                message: `${n.username || ''}: ${n.details || ''}`,
              });
            }
          });
          if (state.notifications.length > 80) state.notifications.length = 80;
          if (added > 0) renderNotifDrawer();
        }
      }
    }
    const nextSync = (hb.sync_version !== undefined && hb.sync_version !== null) ? String(hb.sync_version) : '';
    if (nextSync && nextSync !== String(state.syncVersion || '')) {
      state.syncVersion = nextSync;
      if ((state.nav === 'clients' || state.nav === 'archive') && !document.getElementById('clx-backdrop') && document.getElementById('clients-tbody')) {
        void renderWorkspace({ preserveView: true });
      }
    }
  }

  function startLiveSyncLoop() {
    stopLiveSyncLoop();
    renderNotifDrawer();
    liveSyncTimer = window.setInterval(() => {
      void runLiveSyncTick();
    }, 4500);
  }

  // Event bindings
  document.getElementById('login-theme-toggle').onclick = () => applyTheme(state.theme === 'dark' ? 'light' : 'dark', true);
  document.getElementById('app-theme-toggle').onclick = () => applyTheme(state.theme === 'dark' ? 'light' : 'dark', true);
  document.getElementById('open-network-login-btn').onclick = openNetworkDialog;
  document.getElementById('nav-import-clients-btn').onclick = openImportClientsModal;
  document.getElementById('nav-settings-btn').onclick = openSettingsModal;
  document.getElementById('notif-bell-btn').onclick = () => setNotifDrawerOpen(!state.notifDrawerOpen);
  document.getElementById('notif-close-btn').onclick = () => setNotifDrawerOpen(false);
  document.getElementById('notif-clear-btn').onclick = () => {
    state.notifications = [];
    state.unreadNotifications = 0;
    renderNotifDrawer();
  };

  document.getElementById('toggle-pw-vis').onclick = () => {
    const inp = document.getElementById('login-password');
    inp.type = inp.type === 'password' ? 'text' : 'password';
  };

  const loginUserInp = document.getElementById('login-username');
  const loginPassInp = document.getElementById('login-password');
  const loginRemChk = document.getElementById('login-remember');
  if (loginUserInp) loginUserInp.addEventListener('input', () => { loginUserInp.dataset.userEdited = '1'; });
  if (loginPassInp) loginPassInp.addEventListener('input', () => { loginPassInp.dataset.userEdited = '1'; });

  document.getElementById('login-form').onsubmit = async (e) => {
    e.preventDefault();
    const errBox = document.getElementById('login-error');
    const submitBtn = document.getElementById('login-submit-btn');
    errBox.classList.add('hidden');
    if (submitBtn.disabled) return;
    submitBtn.disabled = true;
    submitBtn.textContent = 'جاري التحقق والدخول...';
    try {
      const remembered = Boolean(loginRemChk && loginRemChk.checked);
      const res = await callBackend('login', {
        username: (loginUserInp ? loginUserInp.value : '').trim(),
        password: loginPassInp ? loginPassInp.value : '',
        remember: remembered,
      });
      if (res.license_required) {
        openLicenseModal(state.runtime.licensing);
        return;
      }
      if (!res.ok) {
        errBox.textContent = res.error || 'بيانات الدخول غير صحيحة.';
        errBox.classList.remove('hidden');
        return;
      }
      if (!remembered) {
        if (loginUserInp) {
          loginUserInp.value = '';
          delete loginUserInp.dataset.userEdited;
        }
        if (loginPassInp) {
          loginPassInp.value = '';
          loginPassInp.type = 'password';
          delete loginPassInp.dataset.userEdited;
        }
      }
      state.user = res.user;
      state.nav = 'clients';
      state.selectedClientId = null;
      state.latestAuditId = Number(res.latest_audit_id || 0);
      state.syncVersion = (res.sync_version !== undefined && res.sync_version !== null) ? String(res.sync_version) : '';
      state.notifications = [];
      state.unreadNotifications = 0;
      const isAdmin = state.user.role === 'admin';
      document.getElementById('nav-trash-btn').classList.toggle('hidden', !isAdmin);
      document.getElementById('nav-users-btn').classList.toggle('hidden', !isAdmin);
      document.getElementById('nav-audit-btn').classList.toggle('hidden', !isAdmin);
      const roleFallback = state.user.role === 'admin' ? 'المدير العام' : (state.user.role === 'manager' ? 'مدير' : 'مستخدم');
      document.getElementById('active-user-pill').textContent = `${state.user.username} · ${state.user.role_label || roleFallback}`;
      document.getElementById('login-view').classList.add('hidden');
      document.getElementById('app-shell').classList.remove('hidden');
      startLiveSyncLoop();
      await renderWorkspace();
      const upd = res.update_info || state.updateInfo;
      if (upd) handleIncomingUpdateInfo(upd, true);
    } finally {
      submitBtn.disabled = false;
      submitBtn.textContent = 'تسجيل الدخول';
    }
  };

  document.getElementById('logout-btn').onclick = async () => {
    stopLiveSyncLoop();
    await callBackend('logout', {});
    state.user = null;
    state.selectedClientId = null;
    if (!loginRemChk || !loginRemChk.checked) {
      if (loginUserInp) {
        loginUserInp.value = '';
        delete loginUserInp.dataset.userEdited;
      }
      if (loginPassInp) {
        loginPassInp.value = '';
        delete loginPassInp.dataset.userEdited;
      }
    }
    if (loginPassInp) loginPassInp.type = 'password';
    document.getElementById('app-shell').classList.add('hidden');
    document.getElementById('login-view').classList.remove('hidden');
  };

  document.querySelectorAll('.clx-nav-btn[data-nav]').forEach((btn) => {
    btn.onclick = () => {
      state.nav = btn.getAttribute('data-nav');
      void renderWorkspace();
    };
  });

  document.getElementById('update-available-btn').onclick = () => openUpdateModal(state.updateInfo);

  // Bootstrap runtime
  void callBackend('bootstrap', {}).then((res) => {
    if (!res || !res.ok) return;
    state.runtime = res.runtime || state.runtime;
    if (Array.isArray(res.ui_prefs?.hidden_columns)) {
      state.hiddenColumns = res.ui_prefs.hidden_columns;
    }
    state.runInBackground = res.ui_prefs?.run_in_background !== undefined ? Boolean(res.ui_prefs.run_in_background) : true;
    applyTheme(res.ui_prefs?.theme || 'light', false);
    document.getElementById('login-version').textContent = state.runtime.version;
    const showcaseVer = document.getElementById('login-version-showcase');
    if (showcaseVer) showcaseVer.textContent = state.runtime.version;
    document.getElementById('header-version').textContent = `v${state.runtime.version}`;
    document.getElementById('login-backend-badge').textContent =
      state.runtime.backend === 'postgres' ? 'PostgreSQL متصل' : 'SQLite محلي';

    if (res.login_prefs && res.login_prefs.remember) {
      if (loginUserInp) loginUserInp.value = res.login_prefs.username || '';
      if (loginPassInp) loginPassInp.value = res.login_prefs.password || '';
      if (loginRemChk) loginRemChk.checked = true;
    } else {
      if (loginUserInp) loginUserInp.value = '';
      if (loginPassInp) loginPassInp.value = '';
      if (loginRemChk) loginRemChk.checked = false;
      window.setTimeout(() => {
        const loginView = document.getElementById('login-view');
        if (loginView && !loginView.classList.contains('hidden') && loginRemChk && !loginRemChk.checked) {
          if (loginUserInp && !loginUserInp.dataset.userEdited) loginUserInp.value = '';
          if (loginPassInp && !loginPassInp.dataset.userEdited) loginPassInp.value = '';
        }
      }, 80);
    }

    if (res.update_info) {
      handleIncomingUpdateInfo(res.update_info, false);
    }

    // Dormant paid licensing hook: strictly inactive unless compiled with CLIENIX_LICENSING_ENABLED=1
    if (res.licensing && res.licensing.enabled && !res.licensing.valid) {
      openLicenseModal(res.licensing);
    }
  });
})();
