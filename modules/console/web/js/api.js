// Shared HTTP client for the Klina Console.
//
// Kept in its own file so pages never call fetch directly. The GET coalescer
// is deliberate: the polling ticker and a manual refresh can request the same
// path at the same time, and the second call must observe the first promise
// instead of racing its render.
(function () {
  "use strict";

  function requestFailure(message, data) {
    const error = new Error(message);
    if (data && data.error && data.error.code) error.code = data.error.code;
    return error;
  }

  const inflightGet = new Map();
  function api(path, timeout) {
    // Coalesce identical in-flight GETs. The polling ticker and a manual
    // refresh can otherwise issue the same query twice and race their renders.
    if (!inflightGet.has(path)) {
      const pending = apiOnce(path, timeout);
      inflightGet.set(path, pending);
      const clear = () => {
        if (inflightGet.get(path) === pending) inflightGet.delete(path);
      };
      pending.then(clear, clear);
    }
    return inflightGet.get(path);
  }

  async function apiOnce(path, timeout) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeout || 10000);
    try {
      const response = await fetch(path, { cache: "no-store", signal: controller.signal });
      let data = null;
      try { data = await response.json(); } catch (_) { data = null; }
      if (!response.ok) {
        const message = data && data.error && data.error.message
          ? data.error.message
          : "HTTP " + response.status;
        throw requestFailure(message, data);
      }
      return data;
    } catch (error) {
      if (error && error.name === "AbortError") throw new Error("请求超时");
      if (error instanceof TypeError) throw new Error("无法连接控制台服务");
      throw error;
    } finally {
      clearTimeout(timer);
    }
  }

  async function postControl(path, payload, timeout) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeout || 12000);
    try {
      const response = await fetch(path, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
        signal: controller.signal,
      });
      let data = null;
      try { data = await response.json(); } catch (_) { data = null; }
      if (!response.ok) {
        const message = data && data.error && data.error.message
          ? data.error.message
          : "HTTP " + response.status;
        throw requestFailure(message, data);
      }
      return data || {};
    } catch (error) {
      if (error && error.name === "AbortError") throw new Error("请求超时");
      if (error instanceof TypeError) throw new Error("无法连接控制台服务");
      throw error;
    } finally {
      clearTimeout(timer);
    }
  }


  window.KlinaConsoleApi = Object.freeze({
    requestFailure: requestFailure,
    api: api,
    apiOnce: apiOnce,
    postControl: postControl,
  });
})();
