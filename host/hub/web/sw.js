'use strict';

// Network only: it exists so the app can be installed. Nothing is cached.
self.addEventListener('install', () => self.skipWaiting());
self.addEventListener('activate', (event) => event.waitUntil(self.clients.claim()));
self.addEventListener('fetch', (event) => {
  if (event.request.mode !== 'navigate' || new URL(event.request.url).origin !== self.location.origin) return;
  event.respondWith(fetch(event.request).catch(() => new Response(
    '<!doctype html><html lang="ca"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><title>iotpp hub · Sense connexió</title><body style="background:#03060b;color:#dbe2ff;font-family:monospace;padding:2em"><h1>Sense connexió</h1><p>Comproveu la connexió i que Tailscale estigui actiu.</p><p><a style="color:inherit" href="/">Torna-ho a provar</a></p></body></html>',
    { status: 503, headers: { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' } }
  )));
});
