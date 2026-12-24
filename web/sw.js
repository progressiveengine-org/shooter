// SPDX-License-Identifier: AGPL-3.0-only
/*
 * Selective COI/COEP Service Worker for the Shooter WebAssembly build.
 *
 * SharedArrayBuffer (required by Emscripten pthreads and Web Workers) is available
 * only in cross-origin isolated documents. Static hosts such as GitHub Pages cannot
 * send COOP/COEP headers directly, so this worker injects them on navigations and
 * attaches COEP/CORP selectively to same-origin sub-resources (WASM, JS, workers).
 */

self.addEventListener('install', () => {
  self.skipWaiting();
});

self.addEventListener('activate', (event) => {
  event.waitUntil(self.clients.claim());
});

self.addEventListener('fetch', (event) => {
  const req = event.request;
  if (req.method !== 'GET') return;
  if (req.cache === 'only-if-cached' && req.mode !== 'same-origin') return;

  const sameOrigin = new URL(req.url).origin === self.location.origin;
  const isDocument = req.mode === 'navigate' || req.destination === 'document';

  event.respondWith(
    fetch(req)
      .then((res) => {
        if (res.status === 0 || res.type === 'opaque') return res;

        const headers = new Headers(res.headers);
        if (isDocument) {
          headers.set('Cross-Origin-Opener-Policy', 'same-origin');
          headers.set('Cross-Origin-Embedder-Policy', 'require-corp');
        } else if (sameOrigin) {
          headers.set('Cross-Origin-Embedder-Policy', 'require-corp');
          headers.set('Cross-Origin-Resource-Policy', 'same-origin');
        }

        return new Response(res.body, {
          status: res.status,
          statusText: res.statusText,
          headers,
        });
      })
      .catch(() => fetch(req)),
  );
});
