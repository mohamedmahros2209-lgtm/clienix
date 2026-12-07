(() => {
  const state = {
    theme: 'light',
    runtime: { version: '1.0.1', backend: 'sqlite', licensing: { enabled: false, valid: true, free_mode: true } },
    user: null,
    nav: 'clients',
    clients: [],
    searchClient: '',
    selectedClient: null,
    selectedFolder: null,
    updateInfo: null,
  };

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
      if (msg.event === 'update_status' && msg.data && msg.data.update_available) {
        state.updateInfo = msg.data;
        renderUpdateAlertBanner();
      }
    });
  }

  function showToast(text) {
    const el = document.getElementById('toast-root');
    el.textContent = text;
    el.classList.remove('hidden');
    window.clearTimeout(showToast._timer);
    showToast._timer = window.setTimeout(() => el.classList.add('hidden'), 3200);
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

  function closeModal() {
    document.getElementById('modal-root').innerHTML = '';
  }

  function openModal(title, bodyHtml, onMount) {
    const root = document.getElementById('modal-root');
    root.innerHTML = `
      <div class="clx-modal-backdrop" id="clx-backdrop">
        <div class="clx-modal" role="dialog" aria-modal="true">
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
      openModal('التحديثات', `
        <p style="margin:0 0 14px;line-height:1.8;">أنت تستخدم أحدث إصدار من برنامج CLIENIX (<strong dir="ltr">v${escapeHtml(state.runtime.version)}</strong>).</p>
        <div class="clx-modal-footer">
          <button type="button" class="clx-btn clx-btn-primary" id="upd-ok-btn">موافق</button>
        </div>
      `, () => {
        document.getElementById('upd-ok-btn').onclick = closeModal;
      });
      return;
    }

    openModal(`تحديث جديد متاح (v${info.latest_version})`, `
      <p style="margin:0 0 12px;line-height:1.7;">
        يتوفر إصدار جديد من البرنامج (<strong dir="ltr">v${escapeHtml(info.latest_version)}</strong>). سيتم تنزيل التحديث وتثبيته مباشرة وإعادة تشغيل البرنامج تلقائيًا.
      </p>
      ${info.release_notes ? `<pre style="white-space:pre-wrap;background:var(--clx-surface-elevated);padding:12px;border-radius:10px;border:1px solid var(--clx-border);font-size:12px;max-height:180px;overflow:auto;">${escapeHtml(info.release_notes)}</pre>` : ''}
      <div id="upd-progress" class="hidden" style="margin-top:10px;color:var(--clx-cyan);font-weight:700;">جاري تنزيل وتجهيز التحديث... يرجى الانتظار</div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-secondary" id="upd-later-btn">لاحقًا</button>
        <button type="button" class="clx-btn clx-btn-emerald" id="upd-install-btn">تحديث وتثبيت الآن</button>
      </div>
    `, () => {
      document.getElementById('upd-later-btn').onclick = closeModal;
      document.getElementById('upd-install-btn').onclick = async () => {
        const btn = document.getElementById('upd-install-btn');
        const prog = document.getElementById('upd-progress');
        btn.disabled = true;
        prog.classList.remove('hidden');
        const res = await callBackend('install_update', {});
        if (!res.ok) {
          btn.disabled = false;
          prog.textContent = res.error || 'تعذر بدء التحديث.';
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

  async function openDocument(docId) {
    const r = await callBackend('open_document', { doc_id: docId });
    if (!r || !r.ok) showToast((r && r.error) || 'تعذر فتح الملف.');
  }

  async function openPrintDialog(docId) {
    const r = await callBackend('list_printers', {});
    const printers = (r && r.printers) || [];
    const def = (r && r.default) || '';
    openModal('طباعة المستند', `
      ${printers.length === 0
        ? '<p style="margin:0 0 10px;">لا توجد طابعات معرّفة على هذا الجهاز. يمكنك فتح الملف وطباعته من البرنامج المخصص له.</p>'
        : `<div class="clx-field"><label for="pr-sel">اختر الطابعة</label>
            <select id="pr-sel" class="clx-select">
              ${printers.map((n) => `<option value="${escapeHtml(n)}" ${n === def ? 'selected' : ''}>${escapeHtml(n)}${n === def ? ' (الافتراضية)' : ''}</option>`).join('')}
            </select></div>`}
      <div id="pr-msg" style="margin-top:8px;font-size:13px;font-weight:600;color:var(--clx-rose);"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-secondary" id="pr-open-btn">فتح الملف</button>
        ${printers.length ? '<button type="button" class="clx-btn clx-btn-primary" id="pr-print-btn">طباعة</button>' : ''}
      </div>
    `, () => {
      document.getElementById('pr-open-btn').onclick = () => { closeModal(); void openDocument(docId); };
      const pb = document.getElementById('pr-print-btn');
      if (pb) {
        pb.onclick = async () => {
          const printer = document.getElementById('pr-sel').value;
          const res = await callBackend('print_document', { doc_id: docId, printer });
          if (res && res.ok) {
            closeModal();
            showToast('تم إرسال المستند إلى الطابعة.');
          } else {
            document.getElementById('pr-msg').textContent = (res && res.error) || 'تعذرت الطباعة.';
          }
        };
      }
    });
  }

  async function openUserModal() {
    const cr = await callBackend('list_clients', { archived: false });
    const clients = cr.clients || [];
    openModal('إضافة مستخدم جديد', `
      <div class="clx-form-grid">
        <div class="clx-field"><label for="um-name">اسم المستخدم</label><input id="um-name" class="clx-input" dir="ltr" autocomplete="off" /></div>
        <div class="clx-field"><label for="um-pass">كلمة المرور</label><input id="um-pass" class="clx-input" dir="ltr" type="password" autocomplete="new-password" /></div>
        <div class="clx-field"><label for="um-role">الدور</label>
          <select id="um-role" class="clx-select">
            <option value="user">مستخدم</option>
            <option value="manager">مدير</option>
            <option value="admin">مدير عام</option>
          </select>
        </div>
        <div class="clx-field" id="um-scope-wrap"><label for="um-scope">العملاء الظاهرون له</label>
          <select id="um-scope" class="clx-select">
            <option value="all">جميع العملاء</option>
            <option value="selected">عملاء محددون فقط</option>
          </select>
        </div>
        <div class="clx-field clx-col-span-2 hidden" id="um-perms">
          <label>صلاحيات المدير</label>
          <div style="display:flex;gap:16px;flex-wrap:wrap;">
            <label class="clx-check-label"><input type="checkbox" id="um-add" checked /> <span>إضافة</span></label>
            <label class="clx-check-label"><input type="checkbox" id="um-edit" checked /> <span>تعديل</span></label>
            <label class="clx-check-label"><input type="checkbox" id="um-del" /> <span>حذف</span></label>
            <label class="clx-check-label"><input type="checkbox" id="um-upload" checked /> <span>رفع مستندات</span></label>
          </div>
        </div>
        <div class="clx-field clx-col-span-2 hidden" id="um-clients-box">
          <label>اختر العملاء المسموح بهم</label>
          <input id="um-client-q" class="clx-input" placeholder="ابحث بالاسم أو برقم الملف الرئيسي..." />
          <div class="clx-pick-list" id="um-client-list">
            ${clients.length === 0 ? '<div style="padding:10px;color:var(--clx-ink-muted);">لا يوجد عملاء بعد.</div>' : clients.map((c) => `
              <label class="clx-pick-row" data-q="${escapeHtml((c.client_name + ' ' + c.file_number).toLowerCase())}">
                <input type="checkbox" class="um-client-chk" value="${c.id}" />
                <span>${escapeHtml(c.client_name)}</span>
                <span dir="ltr" style="color:var(--clx-ink-muted);">${escapeHtml(c.file_number)}${c.file_sub ? '/' + escapeHtml(c.file_sub) : ''}</span>
              </label>`).join('')}
          </div>
        </div>
      </div>
      <div id="um-err" class="clx-error-banner hidden" style="margin-top:10px;"></div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="um-save-btn">إضافة المستخدم</button>
      </div>
    `, () => {
      const roleSel = document.getElementById('um-role');
      const scopeSel = document.getElementById('um-scope');
      const syncUi = () => {
        const role = roleSel.value;
        document.getElementById('um-perms').classList.toggle('hidden', role !== 'manager');
        document.getElementById('um-scope-wrap').classList.toggle('hidden', role === 'admin');
        document.getElementById('um-clients-box').classList.toggle('hidden', role === 'admin' || scopeSel.value !== 'selected');
      };
      roleSel.onchange = syncUi;
      scopeSel.onchange = syncUi;
      syncUi();
      document.getElementById('um-client-q').oninput = (e) => {
        const q = e.target.value.trim().toLowerCase();
        document.querySelectorAll('#um-client-list .clx-pick-row').forEach((row) => {
          row.classList.toggle('hidden', !!q && !row.getAttribute('data-q').includes(q));
        });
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
        const res = await callBackend('add_user', {
          username: document.getElementById('um-name').value,
          password: document.getElementById('um-pass').value,
          role,
          client_scope: scope,
          allowed_client_ids: ids,
          can_add: document.getElementById('um-add').checked,
          can_edit: document.getElementById('um-edit').checked,
          can_delete: document.getElementById('um-del').checked,
          can_upload: document.getElementById('um-upload').checked,
        });
        if (res && res.ok) {
          closeModal();
          showToast('تمت إضافة المستخدم.');
          void renderWorkspace();
        } else {
          err.textContent = (res && res.error) || 'تعذرت إضافة المستخدم.';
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

  async function renderWorkspace() {
    const main = document.getElementById('workspace-main');
    document.querySelectorAll('.clx-nav-btn[data-nav]').forEach((b) => {
      b.classList.toggle('active', b.getAttribute('data-nav') === state.nav);
    });

    if (state.nav === 'clients' || state.nav === 'archive') {
      const archived = state.nav === 'archive';
      const r = await callBackend('list_clients', { archived });
      state.clients = r.clients || [];
      const q = state.searchClient.trim().toLowerCase();
      const filtered = state.clients.filter((c) =>
        !q || [c.client_name, c.file_number, c.tax_number, c.commercial_register, c.phone].some((v) => String(v || '').toLowerCase().includes(q))
      );

      main.innerHTML = `
        <div class="clx-kpi-grid">
          <div class="clx-kpi-card"><span class="clx-kpi-label">${archived ? 'العملاء المؤرشفون' : 'العملاء النشطين'}</span><span class="clx-kpi-value">${state.clients.length}</span></div>
          <div class="clx-kpi-card"><span class="clx-kpi-label">${archived ? 'العملاء النشطين' : 'العملاء المحفوظون (المؤرشفون)'}</span><span class="clx-kpi-value">${archived ? Number(r.active_total || 0) : Number(r.archived_total || 0)}</span></div>
          <div class="clx-kpi-card"><span class="clx-kpi-label">تنبيهات الاستحقاق المفتوحة</span><span class="clx-kpi-value">${state.clients.reduce((s, c) => s + Number(c.open_reminders || 0), 0)}</span></div>
        </div>
        <div class="clx-panel">
          <div class="clx-toolbar">
            <div class="clx-toolbar-group">
              <input id="client-search-input" class="clx-input clx-search-box" placeholder="ابحث بالاسم أو رقم الملف أو التسجيل الضريبي..." value="${escapeHtml(state.searchClient)}" />
            </div>
            <div class="clx-toolbar-group">
              ${!archived && state.user?.can_add ? '<button type="button" class="clx-btn clx-btn-primary" id="add-client-btn">+ عميل جديد</button>' : ''}
              <button type="button" class="clx-btn clx-btn-secondary" id="import-csv-btn">استيراد CSV</button>
              <button type="button" class="clx-btn clx-btn-secondary" id="export-csv-btn">تصدير CSV</button>
              <button type="button" class="clx-btn clx-btn-secondary" id="backup-btn">نسخ احتياطي</button>
            </div>
          </div>
          <div class="clx-table-wrap">
            <table class="clx-table clx-table-grid">
              <thead>
                <tr>
                  <th rowspan="2">م</th>
                  <th rowspan="2" class="clx-cell-name">اسم العميل</th>
                  <th colspan="2">رقم الملف</th>
                  <th rowspan="2">التسجيل الضريبي</th>
                  <th rowspan="2">السجل التجاري</th>
                  <th rowspan="2">إجراءات</th>
                </tr>
                <tr>
                  <th>الرئيسي</th>
                  <th>الفرعي</th>
                </tr>
              </thead>
              <tbody>
                ${filtered.length === 0 ? '<tr><td colspan="7" style="text-align:center;padding:24px;color:var(--clx-ink-muted);">لا توجد سجلات مطابقة.</td></tr>' :
                  filtered.map((c, i) => `
                    <tr>
                      <td>${i + 1}</td>
                      <td class="clx-cell-name"><strong>${escapeHtml(c.client_name)}</strong></td>
                      <td dir="ltr">${escapeHtml(c.file_number)}</td>
                      <td dir="ltr">${escapeHtml(c.file_sub)}</td>
                      <td dir="ltr">${escapeHtml(c.tax_number)}</td>
                      <td dir="ltr">${escapeHtml(c.commercial_register)}</td>
                      <td>
                        <button type="button" class="clx-btn clx-btn-secondary open-client-btn" data-id="${c.id}">فتح الملف</button>
                      </td>
                    </tr>
                  `).join('')}
              </tbody>
            </table>
          </div>
        </div>`;

      document.getElementById('client-search-input').oninput = (e) => {
        state.searchClient = e.target.value;
        void renderWorkspace();
      };
      const addBtn = document.getElementById('add-client-btn');
      if (addBtn) addBtn.onclick = () => openClientModal(null);
      document.getElementById('export-csv-btn').onclick = async () => {
        const res = await callBackend('export_clients_csv', {});
        if (!res.cancelled) showToast(res.ok ? 'تم تصدير ملف العملاء.' : (res.error || 'تعذر التصدير'));
      };
      document.getElementById('import-csv-btn').onclick = async () => {
        const res = await callBackend('import_clients_csv', {});
        if (!res.cancelled) {
          showToast(res.ok ? `تمت إضافة ${res.added} عميل.` : (res.error || 'تعذر الاستيراد'));
          void renderWorkspace();
        }
      };
      document.getElementById('backup-btn').onclick = async () => {
        const res = await callBackend('create_backup', {});
        if (!res.cancelled) showToast(res.ok ? 'تم حفظ النسخة الاحتياطية.' : (res.error || 'تعذر الحفظ'));
      };
      document.querySelectorAll('.open-client-btn').forEach((b) => {
        b.onclick = () => openClientWorkspace(Number(b.getAttribute('data-id')));
      });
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
          : `<div class="clx-table-wrap"><table class="clx-table"><thead><tr><th>المستند</th><th>العميل</th><th>السنة</th><th>فتح</th></tr></thead><tbody>
              ${rows.map((d) => `<tr><td>${escapeHtml(d.doc_title)}</td><td>${escapeHtml(d.client_name)}</td><td>${escapeHtml(d.doc_year)}</td><td><button type="button" class="clx-btn clx-btn-secondary open-doc-row" data-id="${d.id}">عرض</button></td></tr>`).join('')}
            </tbody></table></div>`;
        document.querySelectorAll('.open-doc-row').forEach((b) => {
          b.onclick = () => openDocument(Number(b.getAttribute('data-id')));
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

    if (state.nav === 'users') {
      const r = await callBackend('list_users', {});
      const users = r.users || [];
      main.innerHTML = `
        <div class="clx-panel">
          <div class="clx-toolbar">
            <h2 style="margin:0;">إدارة المستخدمين والصلاحيات</h2>
            <button type="button" class="clx-btn clx-btn-primary" id="add-user-btn">+ مستخدم جديد</button>
          </div>
          <div class="clx-users-grid">
            ${users.map((u) => `
              <div class="clx-user-card">
                <div style="display:flex;align-items:center;gap:12px;">
                  <div class="clx-avatar">${escapeHtml((u.username || '?')[0].toUpperCase())}<span class="clx-presence-dot ${u.online_now ? 'online' : ''}"></span></div>
                  <div>
                    <div style="font-weight:700;">${escapeHtml(u.username)}</div>
                    <div style="font-size:12px;color:var(--clx-ink-muted);">${escapeHtml(u.role_label)} · ${u.online_now ? 'متصل الآن' : 'غير متصل'}</div>
                  </div>
                </div>
                <div style="display:flex;gap:8px;flex-wrap:wrap;">
                  <span class="clx-badge ${u.is_active ? 'clx-badge-emerald' : 'clx-badge-rose'}">${u.is_active ? 'نشط' : 'موقوف'}</span>
                  <span class="clx-badge clx-badge-cyan">${u.client_scope === 'selected' ? 'عملاء محددون' : 'جميع العملاء'}</span>
                </div>
              </div>
            `).join('')}
          </div>
        </div>`;
      document.getElementById('add-user-btn').onclick = () => openUserModal();
      return;
    }

    if (state.nav === 'audit') {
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

  function openClientModal(existing) {
    const c = existing || {};
    openModal(existing ? 'تعديل بيانات العميل' : 'إضافة عميل جديد', `
      <div class="clx-form-grid">
        <div class="clx-field clx-col-span-2"><label>اسم العميل</label><input id="cm-name" class="clx-input" value="${escapeHtml(c.client_name)}" /></div>
        <div class="clx-field"><label>رقم الملف (الرئيسي)</label><input id="cm-file" class="clx-input" dir="ltr" value="${escapeHtml(c.file_number)}" /></div>
        <div class="clx-field"><label>الفرعي</label><input id="cm-sub" class="clx-input" dir="ltr" value="${escapeHtml(c.file_sub)}" /></div>
        <div class="clx-field"><label>التسجيل الضريبي (9 أرقام)</label><input id="cm-tax" class="clx-input" dir="ltr" value="${escapeHtml(c.tax_number)}" /></div>
        <div class="clx-field"><label>السجل التجاري</label><input id="cm-comm" class="clx-input" dir="ltr" value="${escapeHtml(c.commercial_register)}" /></div>
        <div class="clx-field"><label>النشاط</label><input id="cm-act" class="clx-input" value="${escapeHtml(c.activity)}" /></div>
        <div class="clx-field"><label>رقم الهاتف</label><input id="cm-phone" class="clx-input" dir="ltr" value="${escapeHtml(c.phone)}" /></div>
        <div class="clx-field clx-col-span-2"><label>العنوان</label><input id="cm-address" class="clx-input" value="${escapeHtml(c.address)}" /></div>
        <div class="clx-field"><label>المسؤول / جهة الاتصال</label><input id="cm-contact" class="clx-input" value="${escapeHtml(c.contact_person)}" /></div>
        <div class="clx-field"><label>ملاحظات</label><input id="cm-notes" class="clx-input" value="${escapeHtml(c.notes)}" /></div>
        <div class="clx-field clx-col-span-2">
          <label class="clx-check-label"><input type="checkbox" id="cm-vat" ${c.is_vat ? 'checked' : ''} /> <span>مسجّل قيمة مضافة</span></label>
          <label class="clx-check-label" style="margin-right:16px;"><input type="checkbox" id="cm-wh" ${c.is_withholding ? 'checked' : ''} /> <span>خاضع للخصم والتحصيل</span></label>
        </div>
      </div>
      <div class="clx-modal-footer">
        <button type="button" class="clx-btn clx-btn-primary" id="cm-save-btn">حفظ البيانات</button>
      </div>
    `, () => {
      document.getElementById('cm-save-btn').onclick = async () => {
        const payload = {
          client_id: c.id,
          client_name: document.getElementById('cm-name').value,
          file_number: document.getElementById('cm-file').value,
          file_sub: document.getElementById('cm-sub').value,
          tax_number: document.getElementById('cm-tax').value,
          commercial_register: document.getElementById('cm-comm').value,
          activity: document.getElementById('cm-act').value,
          phone: document.getElementById('cm-phone').value,
          address: document.getElementById('cm-address').value,
          contact_person: document.getElementById('cm-contact').value,
          notes: document.getElementById('cm-notes').value,
          is_vat: document.getElementById('cm-vat').checked,
          is_withholding: document.getElementById('cm-wh').checked,
        };
        const res = await callBackend(existing ? 'update_client' : 'add_client', payload);
        if (res.ok) {
          closeModal();
          showToast('تم حفظ العميل بنجاح.');
          if (existing) void openClientWorkspace(c.id); else void renderWorkspace();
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
    const det = await callBackend('get_client_details', { client_id: clientId });
    if (!det.ok) return;
    const client = det.client;
    const fl = await callBackend('list_folders', { client_id: clientId });
    const folders = fl.folders || [];
    const roots = folders.filter((f) => !f.parent_id);
    const main = document.getElementById('workspace-main');
    const canDelete = perm('can_delete');
    const canEdit = perm('can_edit');
    const canAdd = perm('can_add');

    main.innerHTML = `
      <div class="clx-panel">
        <div class="clx-toolbar">
          <div>
            <h2 style="margin:0;">${escapeHtml(client.client_name)}</h2>
            <div style="font-size:12px;color:var(--clx-ink-muted);margin-top:4px;">ملف ${escapeHtml(client.file_number)}${client.file_sub ? ' / ' + escapeHtml(client.file_sub) : ''} · إجمالي المستندات ${Number(client.docs_total || 0)}</div>
          </div>
          <div class="clx-toolbar-group">
            <button type="button" class="clx-btn clx-btn-secondary" id="back-to-clients">رجوع للعملاء</button>
            <button type="button" class="clx-btn clx-btn-secondary" id="open-portals-btn">المنظومة الإلكترونية</button>
            ${canEdit ? '<button type="button" class="clx-btn clx-btn-secondary" id="edit-client-btn">تعديل العميل</button>' : ''}
          </div>
        </div>
        <div class="clx-info-grid">
          ${infoItem('اسم العميل', client.client_name)}
          ${infoItem('العنوان', client.address)}
          ${infoItem('رقم الهاتف', client.phone, true)}
          ${infoItem('المسؤول / جهة الاتصال', client.contact_person)}
          ${infoItem('النشاط', client.activity)}
          ${infoItem('التسجيل الضريبي', client.tax_number, true)}
          ${infoItem('السجل التجاري', client.commercial_register, true)}
          ${infoItem('ملاحظات', client.notes)}
        </div>
      </div>
      <div class="clx-panel">
        <div class="clx-toolbar">
          <h3 style="margin:0;">المجلدات الرئيسية</h3>
          <div class="clx-toolbar-group">
            ${canAdd ? '<button type="button" class="clx-btn clx-btn-primary" id="new-folder-btn">+ مجلد رئيسي</button>' : ''}
            ${canAdd ? '<button type="button" class="clx-btn clx-btn-secondary" id="restore-folders-btn">استعادة المجلدات الافتراضية</button>' : ''}
          </div>
        </div>
        <div class="clx-folders-grid">
          ${roots.length === 0 ? '<div style="color:var(--clx-ink-muted);padding:10px;">لا توجد مجلدات. استخدم «استعادة المجلدات الافتراضية» أو أضف مجلدًا.</div>' : roots.map((f) => folderCardHtml(f, canDelete)).join('')}
        </div>
      </div>`;

    main.insertAdjacentHTML('beforeend', '<div class="clx-panel" id="client-reminders"></div>');
    void renderClientReminders(clientId);

    document.getElementById('back-to-clients').onclick = () => renderWorkspace();
    document.getElementById('open-portals-btn').onclick = () => openPortalsView(client);
    const editBtn = document.getElementById('edit-client-btn');
    if (editBtn) editBtn.onclick = () => openClientModal(client);
    const newBtn = document.getElementById('new-folder-btn');
    if (newBtn) {
      newBtn.onclick = () => openNameModal('مجلد رئيسي جديد', 'اسم المجلد', '', 'إنشاء', async (name) => {
        const res = await callBackend('add_folder', { client_id: clientId, parent_id: 0, folder_name: name });
        if (!res.ok) showToast(res.error || 'تعذر إنشاء المجلد.');
        void openClientWorkspace(clientId);
      });
    }
    const restoreBtn = document.getElementById('restore-folders-btn');
    if (restoreBtn) {
      restoreBtn.onclick = async () => {
        await callBackend('restore_default_folders', { client_id: clientId });
        showToast('تمت استعادة المجلدات الافتراضية.');
        void openClientWorkspace(clientId);
      };
    }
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
          <div><h2 style="margin:0;">${escapeHtml(client.client_name)} › ${chain.map((f) => escapeHtml(f.folder_name)).join(' › ')}</h2></div>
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
            <thead><tr><th class="clx-cell-name">العنوان</th><th>السنة</th><th>تاريخ الرفع</th><th>إجراءات</th></tr></thead>
            <tbody>
              ${docs.length === 0 ? '<tr><td colspan="4" style="text-align:center;padding:24px;">لا توجد مستندات في هذا المجلد.</td></tr>' :
                docs.map((d) => `
                  <tr>
                    <td class="clx-cell-name"><strong>${escapeHtml(d.doc_title)}</strong></td>
                    <td>${escapeHtml(d.doc_year)}</td>
                    <td dir="ltr">${escapeHtml(d.uploaded_at)}</td>
                    <td>
                      <button type="button" class="clx-btn clx-btn-secondary doc-open-btn" data-id="${d.id}">فتح</button>
                      <button type="button" class="clx-btn clx-btn-secondary doc-print-btn" data-id="${d.id}">طباعة</button>
                      ${canDelete ? `<button type="button" class="clx-btn clx-btn-danger doc-del-btn" data-id="${d.id}">حذف</button>` : ''}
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
        const res = await callBackend('add_folder', { client_id: client.id, parent_id: folderId, folder_name: name });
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
      upBtn.onclick = async () => {
        const r = await callBackend('pick_and_add_documents', { client_id: client.id, folder_id: folderId, doc_title: '', doc_year: String(new Date().getFullYear()) });
        if (!r.cancelled) {
          showToast(r.ok ? `تمت إضافة ${r.added} مستند.` : (r.error || 'تعذر الرفع'));
          void refresh();
        }
      };
    }
    document.querySelectorAll('.clx-folder-card').forEach((card) => {
      card.onclick = () => openFolderView(client, Number(card.getAttribute('data-fid')));
    });
    bindFolderDelete(refresh);
    document.querySelectorAll('.doc-open-btn').forEach((b) => {
      b.onclick = () => openDocument(Number(b.getAttribute('data-id')));
    });
    document.querySelectorAll('.doc-print-btn').forEach((b) => {
      b.onclick = () => openPrintDialog(Number(b.getAttribute('data-id')));
    });
    document.querySelectorAll('.doc-del-btn').forEach((b) => {
      b.onclick = async () => {
        await callBackend('delete_document', { doc_id: Number(b.getAttribute('data-id')) });
        void refresh();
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

  // Event bindings
  document.getElementById('login-theme-toggle').onclick = () => applyTheme(state.theme === 'dark' ? 'light' : 'dark', true);
  document.getElementById('app-theme-toggle').onclick = () => applyTheme(state.theme === 'dark' ? 'light' : 'dark', true);
  document.getElementById('open-network-login-btn').onclick = openNetworkDialog;
  document.getElementById('open-network-app-btn').onclick = openNetworkDialog;

  document.getElementById('toggle-pw-vis').onclick = () => {
    const inp = document.getElementById('login-password');
    inp.type = inp.type === 'password' ? 'text' : 'password';
  };

  document.getElementById('login-form').onsubmit = async (e) => {
    e.preventDefault();
    const errBox = document.getElementById('login-error');
    errBox.classList.add('hidden');
    const res = await callBackend('login', {
      username: document.getElementById('login-username').value.trim(),
      password: document.getElementById('login-password').value,
      remember: document.getElementById('login-remember').checked,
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
    state.user = res.user;
    document.getElementById('active-user-pill').textContent = `${state.user.username} · ${state.user.role_label}`;
    document.getElementById('login-view').classList.add('hidden');
    document.getElementById('app-shell').classList.remove('hidden');
    void renderWorkspace();
  };

  document.getElementById('logout-btn').onclick = async () => {
    await callBackend('logout', {});
    state.user = null;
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
  document.getElementById('check-updates-manual-btn').onclick = async () => {
    const info = await callBackend('check_updates', {});
    state.updateInfo = info;
    renderUpdateAlertBanner();
    openUpdateModal(info);
  };

  // Bootstrap runtime
  void callBackend('bootstrap', {}).then((res) => {
    if (!res || !res.ok) return;
    state.runtime = res.runtime || state.runtime;
    applyTheme(res.ui_prefs?.theme || 'light', false);
    document.getElementById('login-version').textContent = state.runtime.version;
    document.getElementById('header-version').textContent = `v${state.runtime.version}`;
    document.getElementById('login-backend-badge').textContent =
      state.runtime.backend === 'postgres' ? 'PostgreSQL متصل' : 'SQLite محلي';

    if (res.login_prefs && res.login_prefs.remember) {
      document.getElementById('login-username').value = res.login_prefs.username || '';
      document.getElementById('login-password').value = res.login_prefs.password || '';
      document.getElementById('login-remember').checked = true;
    }

    // Dormant paid licensing hook: strictly inactive unless compiled with CLIENIX_LICENSING_ENABLED=1
    if (res.licensing && res.licensing.enabled && !res.licensing.valid) {
      openLicenseModal(res.licensing);
    }
  });
})();
