#include "store_install_scripts.h"

namespace orion::gtk {

std::string
get_store_install_script()
{
    return R"CIRRUS_STORE_JS(
(() => {
  'use strict';

  if (window !== window.top || window.__cirrusStoreInstallInit) return;

  const host = (location.hostname || '').toLowerCase();
  const initialPath = location.pathname || '';
  const isChromeWebStore =
    host === 'chromewebstore.google.com' ||
    (host === 'chrome.google.com' &&
      (initialPath.startsWith('/webstore/') || initialPath.startsWith('/detail/')));
  const isFirefoxAmo = host === 'addons.mozilla.org';

  if (!isChromeWebStore && !isFirefoxAmo) return;

  window.__cirrusStoreInstallInit = true;

  const HOST_ID = 'cirrus-store-install-host';
  const HIDDEN_ATTR = 'data-cirrus-hidden-cta';
  const CHROME_ID_RE = /^[a-p]{32}$/;
  const AMO_SLUG_RE = /^[A-Za-z0-9._-]+$/;
  const AMO_ALLOWED_HOSTS = new Set([
    'addons.mozilla.org',
    'addons.cdn.mozilla.net',
    'cdn.mozilla.net',
  ]);

  let currentPageKey = '';
  let currentDescriptor = null;
  let currentStatus = 'idle';
  let currentStatusMessage = '';
  let lastHref = location.href;
  let syncTimer = null;
  let errorResetTimer = null;
  let hostEl = null;
  let buttonEl = null;
  let labelEl = null;
  let iconWrapEl = null;

  const ICON_PLUS =
    '<svg viewBox="0 0 16 16" width="15" height="15" fill="none" aria-hidden="true">' +
    '<path d="M8 3.25v9.5M3.25 8h9.5" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/>' +
    '</svg>';

  const ICON_CHECK =
    '<svg viewBox="0 0 16 16" width="15" height="15" fill="none" aria-hidden="true">' +
    '<path d="M3.25 8.5l3.1 3.1 6.4-6.8" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>' +
    '</svg>';

  const ICON_SPINNER =
    '<svg viewBox="0 0 16 16" width="15" height="15" fill="none" class="cirrus-spin" aria-hidden="true">' +
    '<circle cx="8" cy="8" r="5.5" stroke="currentColor" stroke-opacity="0.3" stroke-width="1.8"/>' +
    '<path d="M13.5 8a5.5 5.5 0 0 0-5.5-5.5" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/>' +
    '</svg>';

  const ICON_ALERT =
    '<svg viewBox="0 0 16 16" width="15" height="15" fill="none" aria-hidden="true">' +
    '<circle cx="8" cy="8" r="6" stroke="currentColor" stroke-width="1.6"/>' +
    '<path d="M8 4.8v3.7M8 11.1v.3" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/>' +
    '</svg>';

  function isSafeHttpsUrl(raw) {
    if (!raw || typeof raw !== 'string') return '';
    try {
      const parsed = new URL(raw, location.href);
      if (parsed.protocol === 'https:') {
        return parsed.href;
      }
    } catch (_) {}
    return '';
  }

  function isSafeAmoXpiUrl(raw) {
    if (!raw || typeof raw !== 'string') return '';
    try {
      const parsed = new URL(raw, location.href);
      if (parsed.protocol !== 'https:') return '';
      if (!AMO_ALLOWED_HOSTS.has(parsed.hostname.toLowerCase())) return '';
      const p = parsed.pathname || '';
      if (!p.toLowerCase().endsWith('.xpi')) return '';
      if (p.includes('..') || p.includes('\\')) return '';
      return parsed.href;
    } catch (_) {}
    return '';
  }

  function getMetaContent(selector) {
    const el = document.querySelector(selector);
    if (!el) return '';
    return (el.getAttribute('content') || '').trim();
  }

  function normalizeText(str) {
    return String(str || '').replace(/\s+/g, ' ').trim();
  }

  function isElementVisible(el) {
    if (!el || !el.isConnected) return false;
    const style = window.getComputedStyle(el);
    if (style.display === 'none' || style.visibility === 'hidden' || style.opacity === '0') {
      return false;
    }
    const rect = el.getBoundingClientRect();
    return rect.width > 0 && rect.height > 0;
  }

  function extractChromeDescriptor() {
    const pathname = location.pathname || '';
    if (host === 'chrome.google.com' && !pathname.startsWith('/webstore/') && !pathname.startsWith('/detail/')) {
      return null;
    }
    if (!pathname.includes('/detail/')) {
      return null;
    }
    const segments = pathname.split('/').filter(Boolean);
    let extId = '';
    for (let i = segments.length - 1; i >= 0; i--) {
      if (CHROME_ID_RE.test(segments[i])) {
        extId = segments[i];
        break;
      }
    }
    if (!extId) return null;

    let name = '';
    const h1 = document.querySelector('h1');
    if (h1) {
      name = normalizeText(h1.textContent);
    }
    if (!name) {
      name = normalizeText(getMetaContent('meta[property="og:title"]'));
    }
    if (!name) {
      name = normalizeText(document.title).replace(/\s*[-–—]\s*Chrome Web Store$/i, '').trim();
    }

    let iconUrl = '';
    const imgCandidates = document.querySelectorAll(
      'header img[src*="googleusercontent.com"], main img[src*="googleusercontent.com"], img[src*="lh3.googleusercontent.com"]'
    );
    for (const img of imgCandidates) {
      const w = img.naturalWidth || img.width || 0;
      const h = img.naturalHeight || img.height || 0;
      if ((w >= 32 && h >= 32 && Math.abs(w - h) <= 16) || (w === 0 && img.getAttribute('src'))) {
        const safe = isSafeHttpsUrl(img.src || img.getAttribute('src'));
        if (safe) {
          iconUrl = safe;
          break;
        }
      }
    }
    if (!iconUrl) {
      iconUrl = isSafeHttpsUrl(getMetaContent('meta[property="og:image"]'));
    }

    return {
      key: 'chrome:' + extId,
      source: 'chrome',
      id: extId,
      name: name || extId,
      iconUrl: iconUrl,
      pageUrl: location.href,
    };
  }

  function extractFirefoxDescriptor() {
    const pathname = location.pathname || '';
    const match = pathname.match(/\/firefox\/addon\/([^/]+)/);
    if (!match) return null;

    let slug = '';
    try {
      slug = decodeURIComponent(match[1]);
    } catch (_) {
      slug = match[1];
    }
    if (!slug || !AMO_SLUG_RE.test(slug) || slug === '.' || slug === '..' || slug.includes('..')) {
      return null;
    }

    let name = '';
    const h1 = document.querySelector('h1.AddonTitle') || document.querySelector('h1');
    if (h1) {
      const clone = h1.cloneNode(true);
      const authorNodes = clone.querySelectorAll('.AddonTitle-author, span a, small');
      for (const n of authorNodes) {
        n.remove();
      }
      name = normalizeText(clone.textContent).replace(/\s+by\s+.*$/i, '').trim();
      if (!name) {
        name = normalizeText(h1.textContent);
      }
    }
    if (!name) {
      name = normalizeText(getMetaContent('meta[property="og:title"]'));
    }
    if (!name) {
      name = normalizeText(document.title)
        .replace(/\s*[–—-]\s*(Get this Extension for|Add-ons for).*$/i, '')
        .trim();
    }

    let iconUrl = '';
    const iconImg = document.querySelector('img.Addon-icon-image, .Addon-icon img');
    if (iconImg) {
      iconUrl = isSafeHttpsUrl(iconImg.src || iconImg.getAttribute('src'));
    }
    if (!iconUrl) {
      iconUrl = isSafeHttpsUrl(getMetaContent('meta[property="og:image"]'));
    }

    let xpiUrl = '';
    const priorityLinks = document.querySelectorAll(
      'a.InstallButtonWrapper-download-link[href], a.AMInstallButton-button[href], a[href*="/firefox/downloads/file/"]'
    );
    for (const a of priorityLinks) {
      const safe = isSafeAmoXpiUrl(a.href || a.getAttribute('href'));
      if (safe) {
        xpiUrl = safe;
        break;
      }
    }
    if (!xpiUrl) {
      const allLinks = document.querySelectorAll('a[href*=".xpi"]');
      for (const a of allLinks) {
        const safe = isSafeAmoXpiUrl(a.href || a.getAttribute('href'));
        if (safe) {
          xpiUrl = safe;
          break;
        }
      }
    }

    return {
      key: 'firefox:' + slug,
      source: 'firefox',
      slug: slug,
      xpiUrl: xpiUrl,
      name: name || slug,
      iconUrl: iconUrl,
      pageUrl: location.href,
    };
  }

  function findChromeNativeButton() {
    const CTA_RE = /^(add to chrome|switch to chrome|available on chrome|get chrome|remove from chrome|added to chrome)$/i;
    const candidates = document.querySelectorAll('button, a[role="button"], div[role="button"], a[href*="google.com/chrome"]');
    for (const el of candidates) {
      if (el.id === HOST_ID || el.closest('#' + HOST_ID)) continue;
      if (el.getAttribute(HIDDEN_ATTR) === '1') return el;
      if (!isElementVisible(el)) continue;
      const rect = el.getBoundingClientRect();
      if (rect.top > 760) continue;
      const text = normalizeText(el.textContent);
      const aria = normalizeText(el.getAttribute('aria-label'));
      if (CTA_RE.test(text) || CTA_RE.test(aria)) {
        return el;
      }
    }
    return null;
  }

  function findFirefoxNativeButton() {
    const selectors = [
      '.InstallButtonWrapper .AMInstallButton-button',
      '.InstallButtonWrapper .GetFirefoxButton-button',
      '.InstallButtonWrapper a.Button--action',
      '.InstallButtonWrapper button',
      '.GetFirefoxButton-button',
      '.AMInstallButton-button',
    ];
    for (const sel of selectors) {
      const el = document.querySelector(sel);
      if (!el || el.closest('#' + HOST_ID)) continue;
      if (el.getAttribute(HIDDEN_ATTR) === '1' || isElementVisible(el)) {
        return el;
      }
    }

    const CTA_RE = /^(add to firefox|download firefox|get firefox|install anyway|download file)$/i;
    const candidates = document.querySelectorAll('header a, header button, main a, main button');
    for (const el of candidates) {
      if (el.closest('#' + HOST_ID)) continue;
      if (el.getAttribute(HIDDEN_ATTR) === '1') return el;
      if (!isElementVisible(el)) continue;
      const rect = el.getBoundingClientRect();
      if (rect.top > 760) continue;
      const text = normalizeText(el.textContent);
      if (CTA_RE.test(text)) {
        return el;
      }
    }
    return null;
  }

  function restoreHiddenNativeButtons() {
    const hidden = document.querySelectorAll('[' + HIDDEN_ATTR + '="1"]');
    for (const el of hidden) {
      el.removeAttribute(HIDDEN_ATTR);
      el.style.removeProperty('display');
    }
  }

  function ensureHostElement() {
    if (hostEl && hostEl.isConnected && buttonEl) {
      return hostEl;
    }

    const existing = document.getElementById(HOST_ID);
    if (existing) {
      existing.remove();
    }

    hostEl = document.createElement('div');
    hostEl.id = HOST_ID;
    hostEl.setAttribute('data-cirrus-ui', 'store-install');

    const shadow = hostEl.attachShadow({ mode: 'open' });
    const style = document.createElement('style');
    style.textContent = `
      :host {
        all: initial;
        display: inline-flex;
        align-items: center;
        font-family: -apple-system, BlinkMacSystemFont, "SF Pro Text", "Inter", system-ui, sans-serif;
        -webkit-font-smoothing: antialiased;
      }
      :host([data-mode="floating"]) {
        position: fixed;
        top: 16px;
        right: 16px;
        z-index: 2147483647;
        padding: 4px;
        border-radius: 9999px;
        background-color: #ffffff;
        border: 1px solid rgba(0, 0, 0, 0.1);
        box-shadow: 0 4px 16px rgba(0, 0, 0, 0.14);
      }
      @media (prefers-color-scheme: dark) {
        :host([data-mode="floating"]) {
          background-color: #1c1c1e;
          border-color: rgba(255, 255, 255, 0.14);
          box-shadow: 0 4px 18px rgba(0, 0, 0, 0.45);
        }
      }
      button {
        appearance: none;
        -webkit-appearance: none;
        display: inline-flex;
        align-items: center;
        justify-content: center;
        gap: 7px;
        min-height: 38px;
        padding: 0 20px;
        border: none;
        border-radius: 9999px;
        background-color: #007aff;
        color: #ffffff;
        font-family: inherit;
        font-size: 14px;
        font-weight: 600;
        letter-spacing: -0.01em;
        line-height: 1;
        white-space: nowrap;
        cursor: pointer;
        user-select: none;
        transition: background-color 140ms ease, opacity 140ms ease, transform 100ms ease;
      }
      button:hover:not(:disabled) {
        background-color: #0066d6;
      }
      button:active:not(:disabled) {
        background-color: #0055b3;
        transform: scale(0.98);
      }
      button:focus-visible {
        outline: 2px solid #007aff;
        outline-offset: 2px;
      }
      button:disabled {
        cursor: default;
      }
      button[data-status="downloading"],
      button[data-status="ready"] {
        background-color: #007aff;
        opacity: 0.78;
        cursor: wait;
      }
      button[data-status="installed"] {
        background-color: #34c759;
        color: #ffffff;
        opacity: 1;
      }
      button[data-status="error"] {
        background-color: #ff3b30;
        color: #ffffff;
      }
      button[data-status="error"]:hover:not(:disabled) {
        background-color: #d92d20;
      }
      @media (prefers-color-scheme: dark) {
        button[data-status="installed"] {
          background-color: #30d158;
        }
        button[data-status="error"] {
          background-color: #ff453a;
        }
        button[data-status="error"]:hover:not(:disabled) {
          background-color: #e0342a;
        }
      }
      .cirrus-icon {
        display: inline-flex;
        align-items: center;
        justify-content: center;
        flex-shrink: 0;
      }
      .cirrus-spin {
        animation: cirrus-rotate 900ms linear infinite;
      }
      @keyframes cirrus-rotate {
        from { transform: rotate(0deg); }
        to { transform: rotate(360deg); }
      }
    `;

    buttonEl = document.createElement('button');
    buttonEl.type = 'button';
    buttonEl.setAttribute('data-status', 'idle');

    iconWrapEl = document.createElement('span');
    iconWrapEl.className = 'cirrus-icon';

    labelEl = document.createElement('span');
    labelEl.className = 'cirrus-label';

    buttonEl.appendChild(iconWrapEl);
    buttonEl.appendChild(labelEl);
    buttonEl.addEventListener('click', onInstallButtonClicked);

    shadow.appendChild(style);
    shadow.appendChild(buttonEl);

    applyButtonState(currentStatus, currentStatusMessage);
    return hostEl;
  }

  function applyButtonState(status, message) {
    currentStatus = status || 'idle';
    currentStatusMessage = message || '';

    if (errorResetTimer) {
      clearTimeout(errorResetTimer);
      errorResetTimer = null;
    }

    if (!buttonEl || !labelEl || !iconWrapEl) return;

    const normalized = currentStatus.toLowerCase();
    if (normalized === 'downloading') {
      buttonEl.setAttribute('data-status', 'downloading');
      buttonEl.disabled = true;
      iconWrapEl.innerHTML = ICON_SPINNER;
      labelEl.textContent = 'Downloading\u2026';
      buttonEl.title = 'Downloading extension package\u2026';
    } else if (normalized === 'ready') {
      buttonEl.setAttribute('data-status', 'ready');
      buttonEl.disabled = true;
      iconWrapEl.innerHTML = ICON_SPINNER;
      labelEl.textContent = 'Review in Cirrus\u2026';
      buttonEl.title = 'Confirm installation in the Cirrus dialog';
    } else if (normalized === 'installed') {
      buttonEl.setAttribute('data-status', 'installed');
      buttonEl.disabled = true;
      iconWrapEl.innerHTML = ICON_CHECK;
      labelEl.textContent = 'Installed';
      buttonEl.title = 'Extension installed in Cirrus';
    } else if (normalized === 'error' || normalized === 'failed') {
      buttonEl.setAttribute('data-status', 'error');
      buttonEl.disabled = false;
      iconWrapEl.innerHTML = ICON_ALERT;
      labelEl.textContent = 'Failed \u2014 Retry';
      buttonEl.title = currentStatusMessage || 'Extension installation failed. Click to retry.';
      errorResetTimer = setTimeout(() => {
        if (currentStatus === 'error' || currentStatus === 'failed') {
          applyButtonState('idle', '');
        }
      }, 6000);
    } else {
      buttonEl.setAttribute('data-status', 'idle');
      buttonEl.disabled = false;
      iconWrapEl.innerHTML = ICON_PLUS;
      labelEl.textContent = 'Add to Cirrus';
      buttonEl.title = 'Install this extension in Cirrus';
    }
  }

  function onInstallButtonClicked(ev) {
    ev.preventDefault();
    ev.stopPropagation();

    if (currentStatus === 'downloading' || currentStatus === 'ready' || currentStatus === 'installed') {
      return;
    }

    // Re-extract right before posting so SPA metadata (title/icon/xpiUrl) is fresh.
    const fresh = isChromeWebStore ? extractChromeDescriptor() : extractFirefoxDescriptor();
    const desc = fresh || currentDescriptor;
    if (!desc) {
      applyButtonState('error', 'Unable to identify extension on this page.');
      return;
    }
    currentDescriptor = desc;

    const handler =
      window.webkit &&
      window.webkit.messageHandlers &&
      window.webkit.messageHandlers.orionStoreInstall;
    if (!handler || typeof handler.postMessage !== 'function') {
      applyButtonState('error', 'Cirrus installer bridge is unavailable.');
      return;
    }

    let payload;
    if (desc.source === 'chrome') {
      payload = {
        source: 'chrome',
        id: desc.id,
        name: desc.name,
        iconUrl: desc.iconUrl || '',
        pageUrl: location.href,
      };
    } else {
      payload = {
        source: 'firefox',
        slug: desc.slug,
        xpiUrl: desc.xpiUrl || '',
        name: desc.name,
        iconUrl: desc.iconUrl || '',
        pageUrl: location.href,
      };
    }

    applyButtonState('downloading', '');
    try {
      handler.postMessage(JSON.stringify(payload));
    } catch (_) {
      applyButtonState('error', 'Failed to send install request to Cirrus.');
    }
  }

  function unmountButton() {
    restoreHiddenNativeButtons();
    if (hostEl && hostEl.parentNode) {
      hostEl.parentNode.removeChild(hostEl);
    }
    hostEl = null;
    buttonEl = null;
    labelEl = null;
    iconWrapEl = null;
    currentPageKey = '';
    currentDescriptor = null;
    currentStatus = 'idle';
    currentStatusMessage = '';
  }

  function mountButtonForDescriptor(desc) {
    const isNewPage = desc.key !== currentPageKey;
    currentDescriptor = desc;
    if (isNewPage) {
      currentPageKey = desc.key;
      currentStatus = 'idle';
      currentStatusMessage = '';
      restoreHiddenNativeButtons();
    }

    const hostNode = ensureHostElement();
    const nativeBtn = isChromeWebStore ? findChromeNativeButton() : findFirefoxNativeButton();

    if (nativeBtn && nativeBtn.parentNode) {
      if (nativeBtn.getAttribute(HIDDEN_ATTR) !== '1') {
        nativeBtn.setAttribute(HIDDEN_ATTR, '1');
        nativeBtn.style.setProperty('display', 'none', 'important');
      }
      hostNode.setAttribute('data-mode', 'inline');
      if (hostNode.parentNode !== nativeBtn.parentNode || hostNode.nextSibling !== nativeBtn) {
        nativeBtn.parentNode.insertBefore(hostNode, nativeBtn);
      }
    } else {
      hostNode.setAttribute('data-mode', 'floating');
      const mountTarget = document.body || document.documentElement;
      if (mountTarget && hostNode.parentNode !== mountTarget) {
        mountTarget.appendChild(hostNode);
      }
    }

    if (isNewPage) {
      applyButtonState('idle', '');
    }
  }

  function syncStoreButton() {
    syncTimer = null;
    lastHref = location.href;

    const desc = isChromeWebStore ? extractChromeDescriptor() : extractFirefoxDescriptor();
    if (!desc) {
      if (hostEl || currentPageKey) {
        unmountButton();
      }
      return;
    }

    mountButtonForDescriptor(desc);
  }

  function scheduleSync(delayMs) {
    if (syncTimer !== null) return;
    syncTimer = setTimeout(syncStoreButton, delayMs);
  }

  // Listen for native status updates dispatched from Cirrus C++ backend.
  window.addEventListener('cirrus-store-install-status', (event) => {
    const detail = (event && event.detail) || {};
    const status = typeof detail.status === 'string' ? detail.status : 'idle';
    const message = typeof detail.message === 'string' ? detail.message : '';
    applyButtonState(status, message);
  });

  // Track SPA navigation via history hooks + popstate + throttled DOM observer + href poll.
  function wrapHistoryMethod(methodName) {
    const orig = history[methodName];
    if (typeof orig !== 'function') return;
    try {
      history[methodName] = function () {
        const res = orig.apply(this, arguments);
        scheduleSync(120);
        return res;
      };
    } catch (_) {}
  }

  wrapHistoryMethod('pushState');
  wrapHistoryMethod('replaceState');
  window.addEventListener('popstate', () => scheduleSync(120));
  window.addEventListener('hashchange', () => scheduleSync(120));

  const observer = new MutationObserver(() => {
    if (location.href !== lastHref) {
      scheduleSync(80);
      return;
    }
    if (currentDescriptor) {
      const needsRemount =
        !hostEl ||
        !hostEl.isConnected ||
        (hostEl.getAttribute('data-mode') === 'floating' &&
          (isChromeWebStore ? findChromeNativeButton() : findFirefoxNativeButton()));
      if (needsRemount) {
        scheduleSync(220);
      }
    } else if (
      (isChromeWebStore && (location.pathname || '').includes('/detail/')) ||
      (isFirefoxAmo && (location.pathname || '').includes('/firefox/addon/'))
    ) {
      scheduleSync(220);
    }
  });

  if (document.documentElement) {
    observer.observe(document.documentElement, { childList: true, subtree: true });
  }

  // Cross-world SPA fallback: main-world pushState does not trigger isolated-world wraps.
  setInterval(() => {
    if (location.href !== lastHref) {
      scheduleSync(80);
    }
  }, 600);

  syncStoreButton();
})();
)CIRRUS_STORE_JS";
}

} // namespace orion::gtk
