/* CLIENIX document viewer
 * Renders PDF (pdf.js, bundled in ./vendor), text files (auto-detected encoding)
 * and images inside the app, and prepares pages for printing.
 * Word / Excel files are NOT rendered here: they open in their original program.
 */
(function () {
  'use strict';

  const scriptPromises = {};

  function loadScript(src) {
    if (!scriptPromises[src]) {
      scriptPromises[src] = new Promise((resolve, reject) => {
        const el = document.createElement('script');
        el.src = src;
        el.onload = () => resolve();
        el.onerror = () => reject(new Error('تعذر تحميل مكتبة عرض PDF.'));
        document.head.appendChild(el);
      });
    }
    return scriptPromises[src];
  }

  async function ensurePdfLib() {
    await loadScript('vendor/pdfjs/pdf.min.js');
    if (!window.pdfjsLib) throw new Error('مكتبة PDF غير متاحة.');
    window.pdfjsLib.GlobalWorkerOptions.workerSrc = 'vendor/pdfjs/pdf.worker.min.js';
    return window.pdfjsLib;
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
  // Returns JPEG data URLs for pages from..to (1-based, inclusive).
  async function pdfPrintImages(pdf, total, { from = 1, to = total, targetPxW = 1600, onProgress = null } = {}) {
    const a = Math.max(1, Math.min(total, Math.floor(from)));
    const b = Math.max(a, Math.min(total, Math.floor(to)));
    const urls = [];
    for (let n = a; n <= b; n += 1) {
      const page = await pdf.getPage(n);
      const base = page.getViewport({ scale: 1 });
      const scale = Math.min(4, Math.max(0.5, targetPxW / base.width));
      const vp = page.getViewport({ scale });
      const canvas = document.createElement('canvas');
      canvas.width = Math.floor(vp.width);
      canvas.height = Math.floor(vp.height);
      const ctx = canvas.getContext('2d');
      ctx.fillStyle = '#ffffff';
      ctx.fillRect(0, 0, canvas.width, canvas.height);
      await page.render({ canvasContext: ctx, viewport: vp }).promise;
      urls.push(canvas.toDataURL('image/jpeg', 0.92));
      canvas.width = 0; canvas.height = 0;
      if (onProgress) onProgress(n - a + 1, b - a + 1);
    }
    return urls;
  }

  async function loadPdf(container, prev, opts = {}) {
    const pdfjsLib = await ensurePdfLib();
    const pdf = await pdfjsLib.getDocument({
      data: b64ToBytes(prev.data_b64),
      standardFontDataUrl: 'vendor/pdfjs/standard_fonts/',
    }).promise;
    const total = pdf.numPages;
    if (opts.headless) {
      // The caller draws its own page sheets (print preview): only the document is needed here.
      const fp = await pdf.getPage(1);
      const vp0 = fp.getViewport({ scale: 1 });
      return {
        kind: 'pdf',
        pageBased: true,
        pageCount: total,
        supportsRange: true,
        firstPageSize: { width: vp0.width, height: vp0.height },
        getPrintImages: (o) => pdfPrintImages(pdf, total, o),
      };
    }
    clearEl(container);
    container.classList.add('clx-vw-pdf');

    // Every page box takes the full width of the viewer and keeps the page's own aspect
    // ratio, so the layout never depends on pixel sizes measured before the modal is laid out.
    const firstPage = await pdf.getPage(1);
    const firstVp = firstPage.getViewport({ scale: 1 });
    const holders = [];
    for (let i = 1; i <= total; i += 1) {
      const holder = document.createElement('div');
      holder.className = 'clx-vw-page';
      holder.setAttribute('data-page', String(i));
      holder.style.aspectRatio = `${firstVp.width} / ${firstVp.height}`;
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
        const base = page.getViewport({ scale: 1 });
        const cssW = Math.max(200, holder.clientWidth || 600);
        const dpr = Math.min(2, window.devicePixelRatio || 1);
        const scale = Math.min(3, (cssW / base.width) * dpr);
        const vp = page.getViewport({ scale });
        const canvas = document.createElement('canvas');
        canvas.width = Math.floor(vp.width);
        canvas.height = Math.floor(vp.height);
        await page.render({ canvasContext: canvas.getContext('2d'), viewport: vp }).promise;
        holder.style.aspectRatio = `${base.width} / ${base.height}`;
        holder.insertBefore(canvas, holder.firstChild);
      } catch (e) {
        rendered.delete(pageNo);
      }
    }

    if ('IntersectionObserver' in window) {
      const io = new IntersectionObserver((entries) => {
        entries.forEach((en) => {
          if (en.isIntersecting) {
            void renderPageInto(en.target, Number(en.target.getAttribute('data-page')));
            io.unobserve(en.target);
          }
        });
      }, { rootMargin: '400px 0px' });
      holders.forEach((h) => io.observe(h));
    } else {
      for (let i = 0; i < holders.length; i += 1) await renderPageInto(holders[i], i + 1);
    }

    return {
      kind: 'pdf',
      pageBased: true,
      pageCount: total,
      supportsRange: true,
      getPrintImages: (o) => pdfPrintImages(pdf, total, o),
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
      pageBased: false,
      pageCount: 1,
      supportsRange: false,
      async getPrintHtml() {
        return `<pre class="clx-print-text" dir="auto">${esc(text)}</pre>`;
      },
    };
  }

  async function loadImage(container, prev, opts = {}) {
    const src = `data:${prev.mime || 'image/png'};base64,${prev.data_b64 || ''}`;
    if (opts.headless) {
      const size = await new Promise((resolve) => {
        const probe = new Image();
        probe.onload = () => resolve({ width: probe.naturalWidth, height: probe.naturalHeight });
        probe.onerror = () => resolve(null);
        probe.src = src;
      });
      return {
        kind: 'image',
        pageBased: true,
        pageCount: 1,
        supportsRange: false,
        firstPageSize: size,
        async getPrintImages() { return [src]; },
      };
    }
    clearEl(container);
    const img = document.createElement('img');
    img.className = 'clx-print-img-preview';
    img.src = src;
    img.alt = prev.filename || '';
    container.appendChild(img);
    return {
      kind: 'image',
      pageBased: true,
      pageCount: 1,
      supportsRange: false,
      async getPrintImages() { return [src]; },
    };
  }

  // Returns a controller or null when the type is not shown inside the app.
  async function render(container, prev, opts = {}) {
    const kind = prev && prev.kind;
    if (kind === 'pdf' && prev.data_b64) return loadPdf(container, prev, opts);
    if (kind === 'image') return loadImage(container, prev, opts);
    if (kind === 'text') return loadText(container, prev);
    return null;
  }

  window.ClxViewer = { render, decodeTextBytes };
})();
