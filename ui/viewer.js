/* CLIENIX document viewer
 * Renders PDF (pdf.js), Word .docx (docx-preview), Excel .xlsx/.xls (SheetJS),
 * text files (auto-detected encoding) and images inside the app, keeping the
 * original look, and builds printable HTML (with optional PDF page ranges).
 * All libraries are bundled in ./vendor (no internet needed).
 */
(function () {
  'use strict';

  const MM_TO_PX = 96 / 25.4;
  const scriptPromises = {};

  function loadScript(src) {
    if (!scriptPromises[src]) {
      scriptPromises[src] = new Promise((resolve, reject) => {
        const el = document.createElement('script');
        el.src = src;
        el.onload = () => resolve();
        el.onerror = () => reject(new Error('تعذر تحميل مكتبة العرض: ' + src));
        document.head.appendChild(el);
      });
    }
    return scriptPromises[src];
  }

  async function ensureLibs(kind) {
    if (kind === 'pdf') {
      await loadScript('vendor/pdfjs/pdf.min.js');
      if (window.pdfjsLib) {
        window.pdfjsLib.GlobalWorkerOptions.workerSrc = 'vendor/pdfjs/pdf.worker.min.js';
      }
    } else if (kind === 'docx') {
      await loadScript('vendor/jszip.min.js');
      await loadScript('vendor/docx-preview.min.js');
    } else if (kind === 'xlsx') {
      await loadScript('vendor/xlsx.full.min.js');
    }
  }

  function b64ToBytes(b64) {
    const bin = atob(b64 || '');
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i += 1) bytes[i] = bin.charCodeAt(i);
    return bytes;
  }

  function esc(s) {
    return String(s ?? '').replace(/[&<>"']/g, (ch) => (
      { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]
    ));
  }

  function hasArabic(text) {
    return /[\u0600-\u06FF]/.test(text || '');
  }

  // Decode text files: BOM, UTF-8, then Windows-1256 (common for Arabic .txt files).
  function decodeTextBytes(bytes) {
    if (bytes.length >= 3 && bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf) {
      return new TextDecoder('utf-8').decode(bytes.subarray(3));
    }
    if (bytes.length >= 2 && bytes[0] === 0xff && bytes[1] === 0xfe) {
      return new TextDecoder('utf-16le').decode(bytes.subarray(2));
    }
    if (bytes.length >= 2 && bytes[0] === 0xfe && bytes[1] === 0xff) {
      return new TextDecoder('utf-16be').decode(bytes.subarray(2));
    }
    try {
      return new TextDecoder('utf-8', { fatal: true }).decode(bytes);
    } catch (e) {
      try { return new TextDecoder('windows-1256').decode(bytes); } catch (e2) { /* fall through */ }
    }
    return new TextDecoder('utf-8').decode(bytes);
  }

  function clearEl(el) { while (el.firstChild) el.removeChild(el.firstChild); }

  // ---------------------------------------------------------------- PDF
  async function loadPdf(container, prev) {
    await ensureLibs('pdf');
    const pdfjsLib = window.pdfjsLib;
    if (!pdfjsLib) throw new Error('مكتبة PDF غير متاحة.');
    const data = b64ToBytes(prev.data_b64);
    const pdf = await pdfjsLib.getDocument({
      data,
      cMapUrl: 'vendor/pdfjs/cmaps/',
      cMapPacked: true,
      standardFontDataUrl: 'vendor/pdfjs/standard_fonts/',
    }).promise;
    const total = pdf.numPages;
    clearEl(container);
    container.classList.add('clx-vw-pdf');

    const firstPage = await pdf.getPage(1);
    const baseVp = firstPage.getViewport({ scale: 1 });
    const availW = Math.max(300, container.clientWidth || 640);
    const cssScale = Math.min(2.2, Math.max(0.4, (availW - 4) / baseVp.width));
    const dpr = Math.min(2, window.devicePixelRatio || 1);

    const holders = [];
    for (let i = 1; i <= total; i += 1) {
      const holder = document.createElement('div');
      holder.className = 'clx-vw-page';
      holder.setAttribute('data-page', String(i));
      holder.style.width = Math.floor(baseVp.width * cssScale) + 'px';
      holder.style.height = Math.floor(baseVp.height * cssScale) + 'px';
      const lbl = document.createElement('span');
      lbl.className = 'clx-vw-page-no';
      lbl.textContent = total > 1 ? `صفحة ${i} / ${total}` : '';
      holder.appendChild(lbl);
      container.appendChild(holder);
      holders.push(holder);
    }

    const rendered = new Set();
    async function renderPageInto(holder, pageNo) {
      if (rendered.has(pageNo)) return;
      rendered.add(pageNo);
      try {
        const page = await pdf.getPage(pageNo);
        const vp = page.getViewport({ scale: cssScale * dpr });
        const canvas = document.createElement('canvas');
        canvas.width = Math.floor(vp.width);
        canvas.height = Math.floor(vp.height);
        canvas.style.width = Math.floor(vp.width / dpr) + 'px';
        canvas.style.height = Math.floor(vp.height / dpr) + 'px';
        await page.render({ canvasContext: canvas.getContext('2d'), viewport: vp }).promise;
        holder.style.width = canvas.style.width;
        holder.style.height = canvas.style.height;
        holder.insertBefore(canvas, holder.firstChild);
      } catch (e) {
        rendered.delete(pageNo);
      }
    }

    if ('IntersectionObserver' in window) {
      const io = new IntersectionObserver((entries) => {
        entries.forEach((en) => {
          if (en.isIntersecting) {
            const no = Number(en.target.getAttribute('data-page'));
            void renderPageInto(en.target, no);
            io.unobserve(en.target);
          }
        });
      }, { rootMargin: '600px 0px' });
      holders.forEach((h) => io.observe(h));
    } else {
      for (let i = 0; i < holders.length; i += 1) await renderPageInto(holders[i], i + 1);
    }

    return {
      kind: 'pdf',
      pageCount: total,
      supportsRange: true,
      async getPrintHtml({ from = 1, to = total, contentWmm = 190, contentHmm = 270, onProgress = null } = {}) {
        const a = Math.max(1, Math.min(total, Math.floor(from)));
        const b = Math.max(a, Math.min(total, Math.floor(to)));
        const parts = [];
        for (let n = a; n <= b; n += 1) {
          const page = await pdf.getPage(n);
          const base = page.getViewport({ scale: 1 });
          // ~200 DPI relative to the printable box
          const targetPxW = Math.min(2000, Math.max(900, Math.round(contentWmm * MM_TO_PX * 2)));
          const scale = Math.min(4, targetPxW / base.width);
          const vp = page.getViewport({ scale });
          const canvas = document.createElement('canvas');
          canvas.width = Math.floor(vp.width);
          canvas.height = Math.floor(vp.height);
          const ctx = canvas.getContext('2d');
          ctx.fillStyle = '#ffffff';
          ctx.fillRect(0, 0, canvas.width, canvas.height);
          await page.render({ canvasContext: ctx, viewport: vp }).promise;
          const url = canvas.toDataURL('image/jpeg', 0.92);
          parts.push(
            `<div class="clx-pdfpage-print"><img src="${url}" style="max-width:${contentWmm}mm;max-height:${contentHmm}mm;" alt="" /></div>`,
          );
          canvas.width = 0; canvas.height = 0;
          if (onProgress) onProgress(n - a + 1, b - a + 1);
        }
        return parts.join('');
      },
      destroy() { try { pdf.destroy(); } catch (e) { /* ignore */ } },
    };
  }

  // --------------------------------------------------------------- DOCX
  async function loadDocx(container, prev) {
    await ensureLibs('docx');
    if (!window.docx || !window.JSZip) throw new Error('مكتبة Word غير متاحة.');
    clearEl(container);
    container.classList.add('clx-vw-docx');
    const bytes = b64ToBytes(prev.data_b64);
    await window.docx.renderAsync(bytes.buffer, container, null, {
      className: 'docx',
      inWrapper: true,
      ignoreWidth: false,
      ignoreHeight: false,
      breakPages: true,
      useBase64URL: true,
      renderHeaders: true,
      renderFooters: true,
      renderFootnotes: true,
      renderEndnotes: true,
    });

    const sections = () => Array.from(container.querySelectorAll('section.docx'));
    const firstSection = sections()[0];
    const pageW = firstSection ? firstSection.getBoundingClientRect().width : 794;

    // Fit to the available width on screen.
    const availW = Math.max(300, container.clientWidth || 700);
    if (pageW > availW) {
      container.style.zoom = String(Math.max(0.35, (availW - 8) / pageW));
    }

    return {
      kind: 'docx',
      pageCount: sections().length || 1,
      supportsRange: false,
      async getPrintHtml({ contentWmm = 190 } = {}) {
        const zoom = Math.min(1, (contentWmm * MM_TO_PX) / Math.max(1, pageW));
        return `<div class="clx-print-docx" style="zoom:${zoom.toFixed(4)};">${container.innerHTML}</div>`;
      },
    };
  }

  // --------------------------------------------------------------- XLSX
  function sheetHtml(XLSX, ws, maxRows) {
    let note = '';
    try {
      const ref = ws['!ref'];
      if (ref) {
        const rng = XLSX.utils.decode_range(ref);
        if (rng.e.r - rng.s.r + 1 > maxRows) {
          const total = rng.e.r - rng.s.r + 1;
          rng.e.r = rng.s.r + maxRows - 1;
          ws = Object.assign({}, ws, { '!ref': XLSX.utils.encode_range(rng) });
          note = `<div class="clx-vw-note">يتم عرض أول ${maxRows} صف من ${total} صف.</div>`;
        }
      }
    } catch (e) { /* ignore */ }
    const html = XLSX.utils.sheet_to_html(ws, { header: '', footer: '' });
    return note + html;
  }

  function sheetLooksRtl(XLSX, wb, ws) {
    try {
      const views = wb.Workbook && wb.Workbook.Views;
      if (views && views[0] && views[0].RTL) return true;
    } catch (e) { /* ignore */ }
    try {
      const ref = ws['!ref'];
      if (!ref) return false;
      const rng = XLSX.utils.decode_range(ref);
      let ar = 0; let tot = 0;
      for (let r = rng.s.r; r <= Math.min(rng.e.r, rng.s.r + 30); r += 1) {
        for (let c = rng.s.c; c <= Math.min(rng.e.c, rng.s.c + 12); c += 1) {
          const cell = ws[XLSX.utils.encode_cell({ r, c })];
          if (cell && typeof cell.v === 'string') { tot += 1; if (hasArabic(cell.v)) ar += 1; }
        }
      }
      return tot > 0 && ar / tot > 0.3;
    } catch (e) { return false; }
  }

  async function loadXlsx(container, prev) {
    await ensureLibs('xlsx');
    const XLSX = window.XLSX;
    if (!XLSX) throw new Error('مكتبة Excel غير متاحة.');
    const bytes = b64ToBytes(prev.data_b64);
    const wb = XLSX.read(bytes, { type: 'array', cellDates: true });
    const names = wb.SheetNames || [];
    if (!names.length) throw new Error('الملف لا يحتوي على أوراق.');
    clearEl(container);
    container.classList.add('clx-vw-xlsx');

    const tabs = document.createElement('div');
    tabs.className = 'clx-vw-tabs';
    const body = document.createElement('div');
    body.className = 'clx-vw-sheet';
    container.appendChild(tabs);
    container.appendChild(body);

    const htmlCache = {};
    function showSheet(idx) {
      const name = names[idx];
      const ws = wb.Sheets[name];
      if (!(name in htmlCache)) htmlCache[name] = sheetHtml(XLSX, ws, 3000);
      body.setAttribute('dir', sheetLooksRtl(XLSX, wb, ws) ? 'rtl' : 'ltr');
      body.innerHTML = htmlCache[name];
      Array.from(tabs.children).forEach((b, i) => b.classList.toggle('active', i === idx));
    }
    if (names.length > 1) {
      names.forEach((n, i) => {
        const b = document.createElement('button');
        b.type = 'button';
        b.className = 'clx-vw-tab';
        b.textContent = n;
        b.onclick = () => showSheet(i);
        tabs.appendChild(b);
      });
    } else {
      tabs.style.display = 'none';
    }
    showSheet(0);

    return {
      kind: 'xlsx',
      pageCount: names.length,
      supportsRange: false,
      async getPrintHtml({ contentWmm = 190 } = {}) {
        const availPx = contentWmm * MM_TO_PX;
        const probe = document.createElement('div');
        probe.style.cssText = 'position:absolute;left:-99999px;top:0;width:max-content;visibility:hidden;';
        document.body.appendChild(probe);
        const parts = [];
        try {
          names.forEach((name, i) => {
            const ws = wb.Sheets[name];
            const html = htmlCache[name] || (htmlCache[name] = sheetHtml(XLSX, ws, 3000));
            probe.innerHTML = html;
            const tbl = probe.querySelector('table');
            const w = tbl ? tbl.getBoundingClientRect().width : availPx;
            const zoom = w > availPx ? (availPx / w) : 1;
            const dir = sheetLooksRtl(XLSX, wb, ws) ? 'rtl' : 'ltr';
            parts.push(
              `<div class="clx-print-sheet" dir="${dir}" style="${i > 0 ? 'break-before:page;' : ''}zoom:${zoom.toFixed(4)};">` +
              (names.length > 1 ? `<div class="clx-print-sheet-title">${esc(name)}</div>` : '') +
              html + '</div>',
            );
          });
        } finally {
          document.body.removeChild(probe);
        }
        return parts.join('');
      },
    };
  }

  // --------------------------------------------------------------- TEXT / IMAGE
  function loadText(container, prev) {
    let text = prev.text || '';
    if (prev.data_b64) {
      try { text = decodeTextBytes(b64ToBytes(prev.data_b64)); } catch (e) { /* keep server text */ }
    }
    clearEl(container);
    container.classList.add('clx-vw-text');
    const pre = document.createElement('pre');
    pre.setAttribute('dir', 'auto');
    pre.textContent = text;
    container.appendChild(pre);
    return {
      kind: 'text',
      pageCount: 1,
      supportsRange: false,
      async getPrintHtml() {
        return `<pre class="clx-print-text" dir="auto">${esc(text)}</pre>`;
      },
    };
  }

  function loadImage(container, prev) {
    const src = `data:${prev.mime || 'image/png'};base64,${prev.data_b64 || ''}`;
    clearEl(container);
    const img = document.createElement('img');
    img.className = 'clx-print-img-preview';
    img.src = src;
    img.alt = prev.filename || '';
    container.appendChild(img);
    return {
      kind: 'image',
      pageCount: 1,
      supportsRange: false,
      async getPrintHtml({ contentWmm = 190, contentHmm = 270 } = {}) {
        return `<div class="clx-pdfpage-print"><img src="${src}" style="max-width:${contentWmm}mm;max-height:${contentHmm}mm;" alt="" /></div>`;
      },
    };
  }

  // Old-style fallback when a library fails (keeps the previous plain rendering).
  function fallbackView(container, prev, reason) {
    clearEl(container);
    const wrap = document.createElement('div');
    if (reason) {
      const warn = document.createElement('div');
      warn.className = 'clx-vw-note';
      warn.textContent = reason;
      wrap.appendChild(warn);
    }
    let html = '';
    if (Array.isArray(prev.rows)) {
      const rows = prev.rows;
      const head = rows[0] || [];
      html = `<table class="clx-xlsx-preview-table"><thead><tr>${head.map((c) => `<th>${esc(c)}</th>`).join('')}</tr></thead><tbody>` +
        rows.slice(1).map((rw) => `<tr>${head.map((_, ci) => `<td>${esc((rw && rw[ci]) || '')}</td>`).join('')}</tr>`).join('') +
        '</tbody></table>';
    } else if (prev.text) {
      html = `<pre class="clx-print-text" dir="auto">${esc(prev.text)}</pre>`;
    }
    const body = document.createElement('div');
    body.innerHTML = html;
    wrap.appendChild(body);
    container.appendChild(wrap);
    return {
      kind: 'fallback',
      pageCount: 1,
      supportsRange: false,
      async getPrintHtml() { return html; },
    };
  }

  // Public API --------------------------------------------------------------
  // Returns a controller { kind, pageCount, supportsRange, getPrintHtml(opts) } or throws.
  async function render(container, prev) {
    const kind = prev && prev.kind;
    try {
      if (kind === 'pdf' && prev.data_b64) return await loadPdf(container, prev);
      if (kind === 'docx' && prev.data_b64) return await loadDocx(container, prev);
      if ((kind === 'xlsx' || kind === 'table') && prev.data_b64) return await loadXlsx(container, prev);
      if (kind === 'image') return loadImage(container, prev);
      if (kind === 'text') return loadText(container, prev);
    } catch (e) {
      if (prev.text || Array.isArray(prev.rows)) {
        return fallbackView(container, prev, 'تعذر عرض الملف بتنسيقه الأصلي، يتم عرض محتواه كنص فقط.');
      }
      throw e;
    }
    if (kind === 'table' && Array.isArray(prev.rows)) return fallbackView(container, prev, '');
    return null;
  }

  window.ClxViewer = { render, decodeTextBytes };
})();
